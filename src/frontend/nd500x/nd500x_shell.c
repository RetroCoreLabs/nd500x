/*
 * nd500x_shell.c - SINTRAN-flavoured interactive shell (--monitor mode).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 *
 * Phase 1: local terminal. Command surface sourced from the ND manuals; see
 * docs/SINTRAN-SHELL-SPEC.md for every citation.
 *
 * Faithful bits reproduced here:
 *  - "@" command prompt (ND-60.128.5 line 158).
 *  - Run a program by typing its name / RECOVER-DOMAIN <name>, resolving in the
 *    current user's directory then user SYSTEM's (ND-60.050.06 lines 1720-1724,
 *    already how src/libmon/mon_path.c resolves names).
 *  - Command abbreviation to a unique prefix per hyphen-word: LIST-FILES may be
 *    L-FIL or LI-FI, LI-F is AMBIGUOUS COMMAND (ND-60.132.03 lines 1044-1052).
 *  - Plain-text error messages (NO SUCH FILE NAME, AMBIGUOUS COMMAND,
 *    NO SUCH COMMAND OR DOMAIN) - ND-60.132.03 lines 1204-1258.
 *  - SET-/GET-TERMINAL-TYPE with the sourced 16-bit type numbers
 *    (ND-60.128.5 lines 9309-9334, 17632-17689). 6 = DEC-VT100,
 *    53 = TANDBERG TDV-2200/9-ND NOTIS, 93 = TDV-2200/9S.
 *
 * nd500x conveniences, explicitly NOT authentic (flagged in the spec):
 *  - "login <user>" is a simplified stand-in for the real ESC-driven "User Name"
 *    + hidden-password flow (the byte-proven password fold is deferred).
 */

#include "nd500x_shell.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#include <dirent.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <fcntl.h>
/* Cooked/raw terminal handling, portable: termios does not exist on Windows. */
#include "nd_tty.h"
#include <ndmon/mon_login.h>
#include <ndmon/mon_clock.h>

#ifdef _WIN32
#  include <direct.h>      /* _mkdir */
/* Win32 mkdir() takes ONE argument - there are no Unix permission bits to pass.
 * Directories inherit their ACL from the parent, which is the closest thing to
 * the 0755 the POSIX call asks for. */
#  define sh_mkdir(path, mode) _mkdir(path)
#else
#  define sh_mkdir(path, mode) mkdir((path), (mode))
#endif

#ifdef HAVE_READLINE
#include <readline/readline.h>
#include <readline/history.h>
#endif

#include <ndmon/mon_dump.h>
#include <ndmon/mon.h>
#include <ndmon/mon_log.h>
#include <ndmon/mon_file_table.h>
#include <ndmon/mon_config.h>
#include <ndmon/mon_session.h>   /* mon_session_logout */
#include <ndmon/mon_terminal_state.h>
#include <ndmon/mon_terminal_types.h>
#include <ndmon/mon_command.h>
#include <ndmon/mon_parity.h>
#include <ndmon/mon_xat.h>
#include "../../ndlib/ndlib.h"
#include "nd500_dom.h"
#include "nd500x_telnet.h"
#include "nd500_run.h"         /* run one program (src/mon) */
#ifdef DAP_ENABLED
#include "../../debugger/debugger.h"   /* nd500_dap_is_active */
#endif

/* Segment-allocator C-side state snapshot (nd500_segment_alloc.c) - used to make
 * a nested 317B UECOM program run transparent to its caller. */
void* nd500_segment_alloc_state_save(void* machine_ptr);
void  nd500_segment_alloc_state_restore(void* blob);

/* ND500X_STODBG helper (nd500_mmu.h is not pulled in by cpu_protos.h). */
uint32_t nd500_mmu_peek(Nd500Cpu* cpu, uint32_t virtual_addr);

/* ND500X_LOADDBG=1: forward DOM-loader log lines to stderr, so a silent
 * "DOM configuration failed" can be diagnosed (the loader reports its
 * specific failure only through this callback). */
static void loaddbg_cb(void* ctx, const char* fmt, ...) {
    (void)ctx;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* Post-run cleanup helper (nd500_domain.c - same reason). */
void nd500_domain_free(Nd500Cpu* cpu, uint8_t domain);

/* MMU-table snapshot (nd500_mmu.c) - the nested UECOM DOM load overwrites
 * PST entries / capabilities the caller's domain still references; without
 * restoring these the caller resumes on a WRONG virtual-to-physical mapping
 * (its heap vars, THA vector and stack limits all read from another domain's
 * pages -> the NC exit "No trap handler at THA[27]" stack-overflow crash).
 * See docs/HANDOFF-NC-HEAP-CRASH-2026-07-27.md section 2c. */
void* nd500_mmu_state_save(Nd500Cpu* cpu);
void  nd500_mmu_state_restore(Nd500Cpu* cpu, void* blob);

/* Transport: shell output/input goes to the local console or a telnet client.
 * All shell text below uses printf, which is routed via shell_printf(). */
static int g_use_telnet = 0;

static void sh_puts(const char* s) {
    if (g_use_telnet) nd500x_telnet_write(s);
    else { fputs(s, stdout); fflush(stdout); }
}
static void shell_printf(const char* fmt, ...) {
    char buf[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sh_puts(buf);
}
#define printf shell_printf

/* ------------------------------------------------------------------ state */

static Nd500Machine* g_machine = NULL;
static Nd500Cpu*     g_cpu     = NULL;
static int           g_logged_in = 0;
static volatile int  g_running = 1;          /* shell REPL keeps going */
/* ndmonlib's mon_console_stop_flag: the console is gone (SIGHUP, the telnet line), or Ctrl-C: the
 * program's run ends, then the shell. Set in signal handlers and by the telnet thread. */
static volatile int* g_hangup = NULL;

/* Any thread; a signal handler. The shell has started (nd500x_shell_run set g_hangup). */
void nd500x_shell_hangup(void) {
    if (g_hangup) __atomic_store_n(g_hangup, 1, __ATOMIC_RELAXED);
}

/* The shell reads its next line. */
static int shell_goes_on(void) {
    return g_running && !(g_hangup && __atomic_load_n(g_hangup, __ATOMIC_RELAXED));
}

#ifndef _WIN32
static void on_hangup(int sig) {
    (void)sig;
    nd500x_shell_hangup();
}
#endif

/* A closed terminal ends the program and the shell, and the session with them (ndmonlib's release
 * at exit): not SA_RESTART, so that a read of the next line ends too. Set once:
 * mon_install_stdio_console leaves a handler that is there. */
static void catch_hangup(void) {
#ifndef _WIN32
    struct sigaction hup;
    memset(&hup, 0, sizeof hup);
    hup.sa_handler = on_hangup;
    (void)sigaction(SIGHUP, &hup, NULL);
#endif
}

/* Logical device for "your own terminal" (SINTRAN convention: device 1). The
 * terminal type is kept in the emulator's per-terminal state, not a shell-local
 * variable, so MON 16B/17B and a running DOM share the exact same value. */
#define SHELL_TERM_DEVICE 1
static nd_tty_mode   g_cooked_termios;       /* saved on start for restore */
static int           g_have_cooked = 0;

/* Generous safety cap so a runaway DOM cannot hang the shell forever. */
#define SHELL_MAX_STEPS 2000000000ULL

static int g_fault_limit;   /* Nd500RunRequest.fault_limit: 0 the default, -1 off */

void nd500x_shell_set_fault_limit(int n) {
    g_fault_limit = n > 0 ? n : -1;
}

/* ---- MODE (script) execution -------------------------------------------
 * A MODE file is a script of shell command lines, optionally INTERLEAVED with
 * input consumed by programs the script starts (e.g. NC-A06 then its own
 * CHECK / GENERATE-CODE / EXIT lines) - exactly like piping the lines to stdin.
 * We feed the whole (parameter-substituted) file through ONE console so that
 * the mode line-reader AND any program started mid-script draw from the SAME
 * stream, matching real SINTRAN @MODE semantics (ND-60.128.5 p200, ND-60.050.06
 * section 3.3.8). Command echo + program output go to the terminal (this is why
 * we cannot reuse the capture-to-buffer queued console). g_mode_active tells
 * run_domain to keep this console instead of reinstalling the stdio one. */
static char*  g_mode_buf    = NULL;   /* parameter-substituted script text */
static size_t g_mode_len    = 0;
static size_t g_mode_pos    = 0;
static int    g_mode_active = 0;      /* >0 while a MODE script is running */
static int    g_mode_depth  = 0;      /* nesting depth (SINTRAN max 10) */

static int mode_read_char(void* ctx) {
    (void)ctx;
    if (g_mode_pos >= g_mode_len) return -1;              /* EOF ends the mode */
    char c = g_mode_buf[g_mode_pos++];
    return (c == '\n') ? '\r' : (int)(unsigned char)c;    /* SINTRAN line break = CR */
}
static int mode_peek_char(void* ctx) {
    (void)ctx;
    if (g_mode_pos >= g_mode_len) return -1;
    char c = g_mode_buf[g_mode_pos];
    return (c == '\n') ? '\r' : (int)(unsigned char)c;
}
static bool mode_char_available(void* ctx) { (void)ctx; return g_mode_pos < g_mode_len; }
static int  mode_wait_for_input(void* ctx) { (void)ctx; return g_mode_pos < g_mode_len ? 1 : 0; }
static void mode_write_char(void* ctx, int ch) {
    (void)ctx;
    if (g_use_telnet) { char s[2] = { (char)ch, 0 }; nd500x_telnet_write(s); }
    else { putchar(ch); fflush(stdout); }
}
/* No discard_typeahead: the bytes waiting are the MODE file's next lines, not keys
 * typed ahead, so 13B ClearInBuffer leaves them (ndmonlib mon_file_table.h). */
static ConsoleIO g_mode_console = {
    .read_char      = mode_read_char,
    .write_char     = mode_write_char,
    .char_available = mode_char_available,
    .peek_char      = mode_peek_char,
    .wait_for_input = mode_wait_for_input,
    .context        = NULL,
};

/* Read one line (up to CR) from the mode stream into out; -1 at end of stream. */
static int mode_getline(char* out, size_t n) {
    size_t i = 0;
    for (;;) {
        int c = mode_read_char(NULL);
        if (c < 0) { if (i == 0) return -1; break; }     /* EOF */
        if (c == '\r' || c == '\n') break;               /* end of line */
        if (i < n - 1) out[i++] = (char)c;
    }
    out[i] = '\0';
    return (int)i;
}

/* Terminal types: the list is read from the real VTM terminal-definition file under the
 * SINTRAN root (current user's dir, then SYSTEM), never hardcoded. The reader and the
 * SET-/GET-TERMINAL-TYPE commands live in ndmonlib (src/support/mon_terminal_types.c), shared
 * with nd100x's shell; the list is read again after login/logout (mon_vtm_invalidate). */

/* ------------------------------------------------------------- tokenising */

/* Split a line into up to max tokens on whitespace and commas (SINTRAN uses
 * comma-separated parameters). Returns the token count. Tokens point into buf,
 * which is modified in place. */
static int tokenise(char* buf, char** tok, int max) {
    int n = 0;
    char* p = buf;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        tok[n++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',') p++;
        if (*p) *p++ = '\0';
    }
    return n;
}

static void str_upper(char* s) {
    for (; *s; s++) *s = (char)toupper((unsigned char)*s);
}

/* True if abbrev matches command name under the hyphen-word prefix rule. */
static int cmd_matches(const char* abbrev, const char* name) {
    /* Walk both as sequences of '-'-separated words; every abbrev word must be a
     * (non-empty) prefix of the corresponding name word; abbrev may have fewer
     * words than the name but not more. */
    const char* a = abbrev;
    const char* c = name;
    for (;;) {
        /* match one word */
        if (!*a) return 0;                 /* empty abbrev word -> no match */
        while (*a && *a != '-' && *c && *c != '-') {
            if (toupper((unsigned char)*a) != toupper((unsigned char)*c)) return 0;
            a++; c++;
        }
        if (*a && *a != '-') return 0;     /* abbrev word longer than name word */
        /* advance c to end of its word */
        while (*c && *c != '-') c++;
        /* end of abbrev? then it matched a prefix of the words so far */
        if (!*a) return 1;
        /* both must have a following '-' word */
        if (*a == '-' && *c == '-') { a++; c++; continue; }
        return 0;
    }
}

/* -------------------------------------------------------------- DOM runner */

/* Resolve NAME to <root>/<user>/<NAME>.DOM. Returns:
 *   1  unique hit (out[] filled),
 *   0  no such domain in this directory,
 *  -1  ambiguous - more than one abbreviation match (never guesses). */
static int dom_host_path(const char* user, const char* name, char* out, size_t n) {
    const char* root = mon_config_get_sintran_root();
    char upname[64];
    snprintf(upname, sizeof(upname), "%s", name);
    str_upper(upname);
    /* strip an explicit :type if the user typed NAME:DOM */
    char* colon = strchr(upname, ':');
    if (colon) *colon = '\0';
    snprintf(out, n, "%s/%s/%s.DOM", root && *root ? root : ".", user, upname);
    if (access(out, F_OK) == 0) return 1;
    /* Literal NAME.DOM absent: apply the SINTRAN abbreviated-name rules
     * (carved COMPS/GOBJI) so "LIN" resolves to LINKER.DOM, exactly as
     * RECOVER-DOMAIN / OPEN would. A unique prefix hit rewrites out[];
     * an ambiguous prefix is reported, NOT resolved to an arbitrary pick. */
    char resolved[1024];
    int rc = mon_resolve_abbrev(out, resolved, sizeof(resolved));
    if (rc == 0) { snprintf(out, n, "%s", resolved); return 1; }
    if (rc == -47) return -1;   /* 057 ambiguous file name */
    return 0;                    /* -46 no such file name */
}

/* Resolve a domain name to a host path: current user's directory first, then
 * SYSTEM (ND-60.050.06 1720-1724). Returns 1 (out[] filled), 0 (not found),
 * or -1 (ambiguous in a searched directory - refuse to guess). */
static int resolve_domain(const char* name, char* out, size_t n) {
    const char* user = mon_config_get_current_user();
    if (user && *user) {
        int rc = dom_host_path(user, name, out, n);
        if (rc != 0) return rc;   /* unique hit or ambiguous - stop here */
    }
    return dom_host_path("SYSTEM", name, out, n);
}

/* Old-format domains: a <NAME>:PSEG / <NAME>:DSEG pair is runnable only through
 * the entry that names it in the owning user's DESCRIPTION-FILE:DESC (start
 * address, THA, trap enable, segment number all live there - see
 * ndlib_load_old_domain). Returns 1 with out[] = that user's DESC path when the
 * file exists, else 0. */
static int desc_host_path(const char* user, char* out, size_t n) {
    const char* root = mon_config_get_sintran_root();
    snprintf(out, n, "%s/%s/DESCRIPTION-FILE.DESC", root && *root ? root : ".", user);
    return access(out, F_OK) == 0;
}

/* Stage NAME for placement by ndlib_dom_load_to_machine(): first as a :DOM
 * (current user's directory, then SYSTEM - resolve_domain), else as an
 * old-format :PSEG/:DSEG domain looked up by exact name in the current
 * user's DESCRIPTION-FILE:DESC, then SYSTEM's. Returns:
 *   1  staged; path[] names the :DOM, or the DESC file for an old-format one
 *   0  no such domain anywhere
 *  -1  ambiguous abbreviation (never guessed)
 *  -2  found but could not be staged; why[] says what was wrong */
/* The domain stage_domain() staged last, as ndmonlib's 421B GetActiveSegment names its
 * segments: the user whose directory held the file, the file's name, the used segments and
 * whether it is an old-format domain. The run paths hand it to ndmonlib when they place it. */
static MonDomainInfo g_staged_domain;

static void staged_domain_set(const char* owner, const char* fname, int old_format) {
    nd500_run_domain_info(owner, fname, old_format, &g_staged_domain);
}

/* Stage the :DOM file at host path `path` (nd500_run_stage_dom). Returns 1, or -2 with why[] set. */
static int stage_domain_file(const char* path, char* why, size_t whyn) {
    return nd500_run_stage_dom(path, &g_staged_domain, why, whyn);
}

static int stage_domain(const char* name, char* path, size_t n, char* why, size_t whyn) {
    why[0] = '\0';
    memset(&g_staged_domain, 0, sizeof g_staged_domain);
    int rc = resolve_domain(name, path, n);
    if (rc == -1) return -1;
    if (rc == 1) return stage_domain_file(path, why, whyn);
    /* No :DOM - try the old format. The name typed must match the DESC entry
     * exactly (up to case); a :type suffix is stripped. */
    char upname[64];
    snprintf(upname, sizeof upname, "%s", name);
    str_upper(upname);
    char* colon = strchr(upname, ':');
    if (colon) *colon = '\0';
    const char* user = mon_config_get_current_user();
    const char* dirs[2] = { (user && *user) ? user : NULL, "SYSTEM" };
    for (int i = 0; i < 2; i++) {
        if (!dirs[i]) continue;
        if (i == 1 && dirs[0] && strcmp(dirs[0], "SYSTEM") == 0) break;
        if (!desc_host_path(dirs[i], path, n)) continue;
        int orc = ndlib_load_old_domain(path, upname, why, whyn);
        if (orc == 0) { staged_domain_set(dirs[i], upname, 1); return 1; }
        if (orc < 0) return -2;
        /* orc == 1: not in this DESC, try the next directory */
    }
    return 0;
}

/* Restore cooked terminal mode after a DOM run left the stdio console raw. */
static void restore_cooked(void) {
    /* ndmonlib's stdio console made the terminal raw for the program (echo off: the typed
     * characters are echoed by the program's read calls, as SINTRAN's terminal driver does);
     * it puts back what it saved and forgets it, so the next program's
     * mon_install_stdio_console makes the terminal raw again. */
    mon_console_stdio_restore();
    if (g_have_cooked && nd_tty_stdin_is_terminal()) {
        /* Discard type-ahead first: anything typed during the DOM run was meant
         * for the DOM, not for the shell prompt about to come back. That is what
         * the original TCSAFLUSH restore did. */
        nd_tty_flush_input();
        nd_tty_restore(&g_cooked_termios);
    }
}

/* The program a MON 317B UECOM line started (ndmonlib mon_command_execute_317): SINTRAN III
 * starts it and does not go back to the caller (nd-lang docs/measurements/
 * moncall-317b-2026-11-30.md: NC-A06 and CAT-CAT5-B06 started from a PLANC program ran, read
 * the terminal and ended at "@"; the caller's next line never came). ndmonlib ends the
 * caller; run_domain starts this one when the caller's run loop has stopped. */
static char g_next_path[1024];
static char g_next_args[256];
static int g_next_pending = 0;
/* A program suspended on a DEVICE-0 read refills its command buffer with the next line from
 * the console, and a wait on any other device blocks for console input: both are done by the
 * run call now (src/mon/nd500_run.c, feed_command_line and wait_input_resume). */

/* A breakpoint or watchpoint stop is a PAUSE, not the end of the program.
 * cpu.c clears run_flag when one fires, which the run loops below would
 * otherwise read as "the program is finished" - so a DAP breakpoint killed
 * the domain outright and there was nothing left to continue.
 *
 * Park here instead: drop the CPU lock (a DAP read or step must be able to
 * run while the domain is stopped) and wait for run_flag to come back up.
 * A DAP continue does exactly that through nd500_dbg_run, which does not
 * spawn its own thread while this loop is registered as the CPU's driver.
 *
 * Returns 1 to resume stepping, 0 to end the run. With no debugger attached
 * there is nobody to continue, so keep the old behavior and end the run;
 * otherwise a stray breakpoint would hang the '@' prompt with no way out
 * except ESCAPE - which is also honored here. */
static int shell_park_for_debugger(void) {
#ifdef DAP_ENABLED
    if (!nd500_dap_is_active()) return 0;
    /* The run call (nd500_run_execute) has dropped the CPU lock around this callback, and
     * prints nothing: an ESCAPE here ends the run as ABORTED and run_staged prints the line. */
    int resume = 0;
    for (;;) {
        if (g_machine->run_flag) { resume = 1; break; }
        struct timespec ts = {0, 10000000}; /* 10ms */
        nanosleep(&ts, NULL);
        if (mon_console_poll_user_break()) {
            g_machine->stop_reason = STOP_USER_REQUESTED;
            break;
        }
    }
    if (resume) g_machine->stop_reason = STOP_NONE;
    return resume;
#else
    return 0;
#endif
}

/* The run call's debugger_stop: park until a DAP continue, or end. */
static int shell_debugger_stop(void* host) {
    (void)host;
    return shell_park_for_debugger();
}

/* Runner of MON 70B CallCommand (registered with mon_set_call_command). */
static int shell_call_command(void* cpu_v, void* machine_v, const char* command,
                              char* why, size_t why_max) {
    (void)cpu_v; (void)machine_v;
    return mon_command_run(command, why, why_max);
}

/* Program starter of MON 317B (registered with mon_set_execute_command): notes the program;
 * run_domain starts it after the caller has ended. */
static int shell_execute_command(void* cpu_v, void* machine_v, const char* dom_path,
                                 const char* args) {
    (void)cpu_v; (void)machine_v;
    if (!dom_path || !*dom_path) return -1;
    snprintf(g_next_path, sizeof g_next_path, "%s", dom_path);
    snprintf(g_next_args, sizeof g_next_args, "%s", args ? args : "");
    g_next_pending = 1;
    return 0;
}

/* Load and execute a DOM, bridging its terminal I/O to the host console. */
/* args = the text typed after the program name (e.g. "TEST" in "NC TEST").
 * SINTRAN passes this to the program via the command buffer (MON 12B SETCM);
 * NC and other tools read their arguments (e.g. the source file) from it. */
static void run_staged(const char* name, const char* args);
static void shell_give_back_ahead(void);

static void run_domain(const char* name, const char* args) {
    char path[1024], why[512];
    int rc0 = stage_domain(name, path, sizeof(path), why, sizeof why);
    if (rc0 == -1) {
        printf("AMBIGUOUS DOMAIN NAME\n");   /* SINTRAN 057 - refuse to guess */
        return;
    }
    if (rc0 == 0) {
        printf("NO SUCH COMMAND OR DOMAIN\n");
        return;
    }
    if (rc0 == -2) {
        printf("%s\n", why);
        return;
    }
    g_next_pending = 0;
    run_staged(name, args);
    /* A program the last one started through MON 317B runs in its place. */
    while (g_next_pending) {
        char next_path[1024], next_args[256];
        snprintf(next_path, sizeof next_path, "%s", g_next_path);
        snprintf(next_args, sizeof next_args, "%s", g_next_args);
        g_next_pending = 0;
        if (stage_domain_file(next_path, why, sizeof why) != 1) {
            printf("%s\n", why);
            break;
        }
        run_staged(g_staged_domain.name, next_args);
    }
}

/* Place and run the domain stage_domain/stage_domain_file staged last, with the run call
 * (src/mon/nd500_run.h); the lines around the run are printed here, from its result. */
static void run_staged(const char* name, const char* args) {
    /* NULL log callback: keep the shell clean (no MMU/segment dump per run).
     * Set ND500X_LOADDBG=1 for the loader's own diagnostics on stderr. */
    static int loaddbg = -1;
    if (loaddbg < 0) { const char* e = getenv("ND500X_LOADDBG"); loaddbg = (e && e[0] && e[0] != '0') ? 1 : 0; }

    Nd500RunRequest req;
    memset(&req, 0, sizeof req);
    req.machine = g_machine;
    req.cpu = g_cpu;
    req.args = args;
    req.domain = &g_staged_domain;
    req.session = NULL;                /* the console session */
    req.stop_flag = g_hangup;
    req.console = NULL;                /* chosen below, as before */
    req.max_steps = SHELL_MAX_STEPS;
    req.fault_limit = g_fault_limit;
    req.debugger_stop = shell_debugger_stop;
    req.load_log = loaddbg ? loaddbg_cb : NULL;

    Nd500Placed placed;
    if (nd500_run_place(&req, &placed) != 0) {
        printf("DOM configuration failed\n");
        return;
    }

    printf("-- %s placed (domain %d, start 0x%08X)%s%s --\n", name, placed.domain, g_cpu->PC,
           (args && *args) ? " args=" : "", (args && *args) ? args : "");

    /* Bridge terminal I/O to the active transport; run until the program exits.
     * Inside a MODE script keep the mode console so the program reads its input
     * (CHECK/GENERATE-CODE/EXIT...) from the same script stream, not the tty. */
    if (g_mode_active)     { /* keep g_mode_console */ }
    else if (g_use_telnet) mon_file_table_set_console(nd500x_telnet_console());
    else                   { mon_install_stdio_console(); shell_give_back_ahead(); }

    Nd500RunResult res;
    (void)nd500_run_execute(&req, &res);
    /* What the shell printed during the run, at the point the run ended. */
    if (res.text[0]) fputs(res.text, stdout);
    if (res.end == ND500_RUN_STEP_LIMIT) printf("\n-- step limit reached --\n");
    if (res.end == ND500_RUN_ABORTED)    printf("\n-- aborted (ESCAPE user break) --\n");

    if (res.dump.name[0])     printf("\n-- dump %s --\n", res.dump.name);
    else if (res.dump.why[0]) printf("\n-- no dump: %s --\n", res.dump.why);

    if (!g_use_telnet) restore_cooked();
    printf("\n-- program exited (%llu instructions) --\n", (unsigned long long)res.steps);
#ifdef DAP_ENABLED
    /* the debug client: 0 for the program's own end (MON 0 LEAVE), 1 for any other end (a
     * trap, an ESCAPE, the step limit) */
    nd500_dap_program_ended(res.stop_reason == STOP_MON_HALT ? 0 : 1);
#endif

    nd500_run_release(&req, &placed);
}

/* --------------------------------------------------------------- commands */

typedef void (*cmd_fn)(int argc, char** argv);

static void cmd_help(int argc, char** argv);
static void cmd_login(int argc, char** argv);
static void cmd_logout(int argc, char** argv);
static void cmd_exit(int argc, char** argv);
static void cmd_who_is_on(int argc, char** argv);
static void cmd_enter(int argc, char** argv);
static void cmd_change_password(int argc, char** argv);
static void cmd_clear_password(int argc, char** argv);
static void cmd_list_files(int argc, char** argv);
static void cmd_set_term(int argc, char** argv);
static void cmd_get_term(int argc, char** argv);
static void cmd_recover_domain(int argc, char** argv);
static void cmd_create_file(int argc, char** argv);
static void cmd_type(int argc, char** argv);
static void cmd_edit(int argc, char** argv);
static void cmd_mode(int argc, char** argv);
static void cmd_delete_file(int argc, char** argv);
static void cmd_rename_file(int argc, char** argv);
static void cmd_copy_file(int argc, char** argv);
static void cmd_list_users(int argc, char** argv);
static void cmd_create_user(int argc, char** argv);
static void cmd_shell_dump(int argc, char** argv);
static void cmd_shell_parity(int argc, char** argv);

static const struct {
    const char* name;
    cmd_fn fn;
    int needs_login;
    const char* help;
} COMMANDS[] = {
    { "HELP",             cmd_help,           0, "HELP [<command>] - list commands" },
    { "LOGIN",            cmd_login,          0, "LOGIN <user> - log in (nd500x convenience)" },
    { "LOGOUT",           cmd_logout,         1, "LOGOUT - end the session" },
    { "WHO-IS-ON",        cmd_who_is_on,      1, "WHO-IS-ON - the users logged in" },
    { "ENTER",            cmd_enter,          1, "ENTER - nothing while a user is logged in, as SINTRAN III" },
    { "CHANGE-PASSWORD",  cmd_change_password,1, "CHANGE-PASSWORD [<old>,<new>] - the own password" },
    { "CLEAR-PASSWORD",   cmd_clear_password, 1, "CLEAR-PASSWORD <user> - user SYSTEM only" },
    { "EXIT",             cmd_exit,           0, "EXIT - leave the emulator" },
    { "LIST-FILES",       cmd_list_files,     1, "LIST-FILES <file name>,TERMINAL - list files" },
    { "SET-TERMINAL-TYPE",cmd_set_term,       0, "SET-TERMINAL-TYPE [<term>],<type> - set type; with no type, lists types from the VTM" },
    { "GET-TERMINAL-TYPE",cmd_get_term,       0, "GET-TERMINAL-TYPE - show current terminal type" },
    { "RECOVER-DOMAIN",   cmd_recover_domain, 1, "RECOVER-DOMAIN <name> - load and run a domain (:DOM, or :PSEG/:DSEG listed in DESCRIPTION-FILE:DESC)" },
    { "CREATE-FILE",      cmd_create_file,    1, "CREATE-FILE <name> - create an empty file (default type :DATA)" },
    { "TYPE",             cmd_type,           1, "TYPE <name>:<type> - copy a file's contents to the terminal" },
    { "EDIT",             cmd_edit,           1, "EDIT <name>:<type> - open the file in VS Code on the host" },
    { "MODE",             cmd_mode,           1, "MODE <file> - run a script of commands from <file>:MODE (SINTRAN @MODE)" },
    { "DELETE-FILE",      cmd_delete_file,    1, "DELETE-FILE <name>:<type> - delete a file" },
    { "RENAME-FILE",      cmd_rename_file,    1, "RENAME-FILE <old>,<new> - rename a file" },
    { "COPY-FILE",        cmd_copy_file,      1, "COPY-FILE <destination>,<source> - copy a file" },
    { "LIST-USERS",       cmd_list_users,     0, "LIST-USERS - list users (directories under the SINTRAN root)" },
    { "CREATE-USER",      cmd_create_user,    0, "CREATE-USER <name> - create a user directory" },
    { "SHELL-DUMPS",      cmd_shell_dump,     0, "SHELL-DUMPS - the dumps of the user's ended programs (nd500x's own command, not SINTRAN)" },
    { "SHELL-DUMP",       cmd_shell_dump,     1, "SHELL-DUMP <name> - the report of a dump (nd500x's own command, not SINTRAN)" },
    { "SHELL-PARITY",     cmd_shell_parity,   0, "SHELL-PARITY ADD|STRIP|CHECK <name:type>... | COPY-IN <pc-file> <(user)name:type> | COPY-OUT <(user)name:type> <pc-file> - even parity in bit 7 (nd500x's own command, not SINTRAN)" },
};
#define NCOMMANDS ((int)(sizeof(COMMANDS)/sizeof(COMMANDS[0])))

static void cmd_help(int argc, char** argv) {
    if (argc >= 2) {
        /* HELP <command>: list matching entries (abbreviation allowed). */
        char up[64]; snprintf(up, sizeof(up), "%s", argv[1]); str_upper(up);
        int found = 0;
        for (int i = 0; i < NCOMMANDS; i++) {
            if (cmd_matches(up, COMMANDS[i].name)) { printf("  %s\n", COMMANDS[i].help); found = 1; }
        }
        if (!found) printf("NO SUCH COMMAND OR DOMAIN\n");
        return;
    }
    printf("SINTRAN-flavoured shell (nd500x). Commands:\n");
    for (int i = 0; i < NCOMMANDS; i++) printf("  %s\n", COMMANDS[i].help);
    printf("Type a domain name to run it (RECOVER-DOMAIN). Commands may be abbreviated.\n");
}

/* The text after the command name on the line being run (dispatch sets it). */
static const char* g_cmd_tail = "";
static ConsoleIO g_cmd_console;

static void cmd_login(int argc, char** argv) {
    const char* user = (argc >= 2) ? argv[1] : "SYSTEM";
    mon_config_set_current_user(user);          /* uppercases like SINTRAN */
    mon_vtm_invalidate();                           /* VTM lookup depends on user dir */
    g_logged_in = 1;
    printf("User %s logged in.\n", mon_config_get_current_user());
}

static void cmd_logout(int argc, char** argv) {
    (void)argc; (void)argv;
    g_logged_in = 0;
    /* The log-out as SINTRAN III does it to the terminal's scratch file: cleared when this
     * log-in wrote it (ndmonlib mon_session_logout, measured on lane 2). */
    {
        char why[64];
        ConsoleIO* prev = mon_file_table_get_console();
        mon_file_table_set_console(&g_cmd_console);
        (void)mon_command_logout(g_cmd_tail, why, sizeof why);
        mon_file_table_set_console(prev);
        fflush(stdout);
    }
    mon_vtm_invalidate();
}

static void cmd_exit(int argc, char** argv) {
    (void)argc; (void)argv;
    g_running = 0;
}

/* Convert a host basename NAME.TYPE to the SINTRAN spelling NAME:TYPE.
 * SINTRAN separates a file's name from its type with a colon; the host
 * filesystem uses a dot. Only the LAST dot is the type separator (SINTRAN
 * names themselves may contain '-' but not '.'). Names with no dot are
 * copied unchanged. */
static void host_to_sintran_name(const char* host, char* out, size_t n) {
    snprintf(out, n, "%s", host);
    char* dot = strrchr(out, '.');
    if (dot) *dot = ':';
}

/* The console of a command ndmonlib carries out from the shell: its bytes go to the shell's
 * own output (the telnet client's, or stdout) as they are (SINTRAN's CR LF line ends). */
static void sh_cmd_put(void* c, int ch) {
    (void)c;
    if (g_use_telnet) {
        ConsoleIO* t = nd500x_telnet_console();
        t->write_char(t->context, ch);
    } else {
        fputc(ch, stdout);
    }
}
static ConsoleIO g_cmd_console = { NULL, sh_cmd_put, NULL, NULL, NULL, NULL, NULL };

#ifdef HAVE_READLINE
/* readline calls this ten times a second while it waits: a hang-up that comes just before the
 * wait, so interrupts no read, ends the line too. */
static int shell_rl_hangup(void) {
    if (!shell_goes_on()) rl_done = 1;
    return 0;
}
#endif

/* Runs one ndmonlib command (mon_command.h) with the text after its name. When SINTRAN III
 * asks for a parameter (MON_COMMAND_ASK) the shell prints the prompt, reads the answer and
 * calls again with "<parameters so far>,<answer>"; empty_answer is what an empty answer to the
 * second question stands for (LIST-FILES: TERMINAL, as on lane 2), or NULL. */
static char* shell_readline(const char* prompt);

/* The answer to a command's question: in a MODE file the file's next line, else typed. The
 * LF of a CR LF line end is not a line of its own here (the command reader skips blank lines,
 * but an empty answer means something). NULL: the file has ended, or the terminal is gone. */
static char* shell_answer(const char* prompt) {
    char line[1024];
    if (!g_mode_active) return shell_readline(prompt);
    if (g_mode_pos > 0 && g_mode_pos < g_mode_len && g_mode_buf[g_mode_pos] == '\n' &&
        g_mode_buf[g_mode_pos - 1] == '\r') {
        g_mode_pos++;
    }
    const int n = mode_getline(line, sizeof line);
    printf("%s%s\n", prompt, n < 0 ? "" : line);
    return n < 0 ? NULL : strdup(line);
}

static void run_mon_command(const char* name, int (*fn)(const char*, char*, size_t),
                            const char* empty_answer) {
    char params[512], why[300];
    int asked = 0;
    snprintf(params, sizeof params, "%s", g_cmd_tail ? g_cmd_tail : "");
    for (;;) {
        ConsoleIO* prev = mon_file_table_get_console();
        mon_file_table_set_console(&g_cmd_console);
        int r = fn(params, why, sizeof why);
        mon_file_table_set_console(prev);
        fflush(stdout);
        if (r != MON_COMMAND_ASK) {
            if (r != MON_COMMAND_DONE) printf("%s: not carried out (%s)\n", name, why);
            return;
        }
        if (++asked > 2) { printf("%s: asked more than twice\n", name); return; }
        char* ans = shell_answer(why);
        if (!ans) return;
        char* a = ans;
        while (*a == ' ') a++;
        size_t n = strlen(params);
        const char* p0 = params;
        while (*p0 == ' ') p0++;
        if (*p0 == '\0') {
            /* the first question: the answer is the first parameter */
            snprintf(params, sizeof params, "%s,", a);
        } else {
            while (n && (params[n - 1] == ' ' || params[n - 1] == ',')) params[--n] = '\0';
            snprintf(params + n, sizeof params - n, ",%s",
                     (*a == '\0' && empty_answer) ? empty_answer : a);
        }
        free(ans);
    }
}

static void cmd_who_is_on(int argc, char** argv) {
    (void)argc; (void)argv;
    run_mon_command("WHO-IS-ON", mon_command_who_is_on, NULL);
}

static void cmd_enter(int argc, char** argv) {
    (void)argc; (void)argv;
    run_mon_command("ENTER", mon_command_enter, NULL);
}

static void cmd_clear_password(int argc, char** argv) {
    (void)argc; (void)argv;
    char why[300], params[256];
    snprintf(params, sizeof params, "%s", g_cmd_tail);
    for (int asked = 0; asked < 2; asked++) {
        ConsoleIO* prev = mon_file_table_get_console();
        mon_file_table_set_console(&g_cmd_console);
        const int r = mon_command_clear_password(params, why, sizeof why);
        mon_file_table_set_console(prev);
        fflush(stdout);
        if (r == MON_COMMAND_DONE) return;
        if (r != MON_COMMAND_ASK || asked) { printf("CLEAR-PASSWORD: not carried out (%s)\n", why); return; }
        char* ans = shell_answer(why);
        if (!ans) return;
        snprintf(params, sizeof params, "%s", ans);
        free(ans);
    }
}

/* The answer to a password question: not echoed. NULL: the line is gone. */
static char* shell_secret(const char* prompt) {
    if (g_mode_active) return shell_answer(prompt);
    if (g_use_telnet) {
        nd500x_telnet_echo(0);
        char* s = shell_readline(prompt);
        nd500x_telnet_echo(1);
        return s;
    }
    if (!g_have_cooked || !nd_tty_stdin_is_terminal()) return shell_readline(prompt);
    char line[256];
    size_t n = 0;
    sh_puts(prompt);
    if (nd_tty_set_raw(&g_cooked_termios, 1) != 0) return NULL;
    for (;;) {
        char c;
        if (!shell_goes_on() || nd_tty_read(&c, 1) != 1) { n = sizeof line; break; }
        if (c == '\r' || c == '\n') break;
        if (n < sizeof line - 1) line[n++] = c;
    }
    nd_tty_restore(&g_cooked_termios);
    sh_puts("\n");
    if (n >= sizeof line) return NULL;
    line[n] = '\0';
    char* s = strdup(line);
    mon_password_wipe(line, sizeof line);
    return s;
}

static void cmd_change_password(int argc, char** argv) {
    (void)argc; (void)argv;
    MonPasswordJob job;
    char why[300] = "";
    char* answer[2] = { NULL, NULL };
    int asked = 0, r;
    for (;;) {
        r = mon_command_change_password(g_cmd_tail, answer[0], answer[1], &job, why, sizeof why);
        if (r != MON_COMMAND_ASK || asked >= 2) break;
        asked++;
        const int k = strncmp(why, "OLD", 3) == 0 ? 0 : 1;
        answer[k] = shell_secret(why);
        if (!answer[k]) break;
    }
    if (r == MON_COMMAND_CHECK) {
        ConsoleIO* prev = mon_file_table_get_console();
        mon_command_password_work(&job);
        mon_file_table_set_console(&g_cmd_console);
        r = mon_command_password_done(&job, why, sizeof why);
        mon_file_table_set_console(prev);
        fflush(stdout);
    }
    if (r == MON_COMMAND_NOT_SUPPORTED) printf("CHANGE-PASSWORD: not carried out (%s)\n", why);
    for (int k = 0; k < 2; k++) {
        if (answer[k]) mon_password_wipe(answer[k], strlen(answer[k]));
        free(answer[k]);
    }
}

/* The log-in of the telnet line after a LOGOUT (ndmonlib mon_login.h). 0: the line is gone. */
static int telnet_log_in(void) {
    MonLogIn l;
    MonPasswordValues v;
    ConsoleIO* prev = mon_file_table_get_console();
    int at = MON_LOGIN_ABORTED, left = 15000, after_cr = 0;
    mon_file_table_set_console(&g_cmd_console);
    while (at != MON_LOGIN_IN && shell_goes_on()) {
        const int step = 100;
        int c = nd500x_telnet_read_byte(step);
        if (c == -1) break;
        if (c == -2) {
            if (at != MON_LOGIN_ABORTED && (left -= step) <= 0) {
                left = 15000;
                at = mon_login_tick(&l);
            }
            continue;
        }
        if (after_cr && (c == '\n' || c == 0)) { after_cr = 0; continue; }
        after_cr = (c == '\r');
        if (at == MON_LOGIN_ABORTED) {            /* a free line: ESCAPE only */
            if (c != 27) continue;
            mon_login_begin(&l, mon_session());
            left = 15000;
            at = MON_LOGIN_MORE;
            continue;
        }
        at = mon_login_byte(&l, (uint8_t)c);
        if (at != MON_LOGIN_CHECK) continue;
        const int known = mon_password_read(l.user, &v, NULL, 0) == MON_PASSWORD_OK;
        const int rc = known ? mon_password_check(l.password, &v) : MON_PASSWORD_WRONG;
        const bool right = rc == MON_PASSWORD_OK || rc == MON_PASSWORD_WORD_ONLY ||
                           rc == MON_PASSWORD_WORD_DIFFERS;
        mon_password_wipe(&v, sizeof v);
        if (!right) mon_clock_hold((int64_t)mon_login_delay_ms(&l));
        at = mon_login_done(&l, right);
    }
    mon_file_table_set_console(prev);
    if (at != MON_LOGIN_IN) return 0;
    mon_vtm_invalidate();
    g_logged_in = 1;
    return 1;
}

/* LIST-FILES <file name>,<output file>, as SINTRAN III does it (ndmonlib
 * mon_command_list_files, measured on lane 2). */
static void cmd_list_files(int argc, char** argv) {
    (void)argc; (void)argv;
    run_mon_command("LIST-FILES", mon_command_list_files, "TERMINAL");
}

static void cmd_set_term(int argc, char** argv) {
    /* SET-TERMINAL-TYPE <terminal number>,<terminal type>; stored where MON 17B writes and
     * MON 16B reads (ndmonlib mon_shell_set_terminal_type). */
    mon_shell_set_terminal_type(stdout, argc, argv, SHELL_TERM_DEVICE);
}

static void cmd_get_term(int argc, char** argv) {
    (void)argc; (void)argv;
    mon_shell_get_terminal_type(stdout, SHELL_TERM_DEVICE);
}

static void cmd_recover_domain(int argc, char** argv) {
    if (argc < 2) { printf("DOMAIN NAME MISSING\n"); return; }
    char args[512] = "";
    for (int i = 2; i < argc; i++) {
        if (args[0]) strncat(args, " ", sizeof args - strlen(args) - 1);
        strncat(args, argv[i], sizeof args - strlen(args) - 1);
    }
    run_domain(argv[1], args);
}

/* Map a SINTRAN file reference to a host path in the current user's directory.
 * Uppercases the name and turns NAME:TYPE into host NAME.TYPE; if no type is
 * given and deftype is set, appends it (SINTRAN's per-command default type). */
static void sh_basename(const char* name, const char* deftype, char* out, size_t n) {
    char up[160];
    snprintf(up, sizeof up, "%s", name);
    str_upper(up);
    char* colon = strchr(up, ':');
    if (colon) *colon = '.';
    if (!strchr(up, '.') && deftype && *deftype) snprintf(out, n, "%s.%s", up, deftype);
    else                                         snprintf(out, n, "%s", up);
}

static void sh_user_path(const char* name, const char* deftype, char* out, size_t n) {
    const char* root = mon_config_get_sintran_root();
    const char* user = mon_config_get_current_user();
    if (!root || !*root) root = ".";
    if (!user || !*user) user = "SYSTEM";
    char base[192];
    sh_basename(name, deftype, base, sizeof base);
    snprintf(out, n, "%s/%s/%s", root, user, base);
}

static void cmd_create_file(int argc, char** argv) {
    if (argc < 2) { printf("FILE NAME MISSING\n"); return; }
    char path[1024];
    sh_user_path(argv[1], "DATA", path, sizeof path);
    if (access(path, F_OK) == 0) { printf("FILE ALREADY EXISTS\n"); return; }
    FILE* f = fopen(path, "wb");
    if (!f) { printf("CANNOT CREATE FILE\n"); return; }
    fclose(f);
    printf("Created %s\n", path);
}

static void cmd_delete_file(int argc, char** argv) {
    if (argc < 2) { printf("FILE NAME MISSING\n"); return; }
    char path[1024];
    sh_user_path(argv[1], NULL, path, sizeof path);
    if (unlink(path) != 0) { printf("NO SUCH FILE NAME\n"); return; }
    printf("Deleted %s\n", argv[1]);
}

/* Resolve a SINTRAN file name to a host path, current user's directory first
 * then SYSTEM (so TYPE/EDIT reach shared files too). Returns 1 if the file
 * exists (out = the existing path); 0 if not (out = the current-user candidate,
 * so EDIT can still open it as a new file). */
static int sh_resolve_file(const char* name, char* out, size_t n) {
    sh_user_path(name, NULL, out, n);
    if (access(out, F_OK) == 0) return 1;
    const char* root = mon_config_get_sintran_root();
    if (!root || !*root) root = ".";
    char base[192];
    sh_basename(name, NULL, base, sizeof base);
    char sys[1024];
    snprintf(sys, sizeof sys, "%s/SYSTEM/%s", root, base);
    if (access(sys, F_OK) == 0) { snprintf(out, n, "%s", sys); return 1; }
    return 0;
}

/* TYPE <name>:<type> - copy a file's contents to the terminal (SINTRAN
 * COPY-TERMINAL, shortened). SINTRAN text files terminate lines with CR (0x0D);
 * translate CR / CRLF to LF so the host terminal renders them correctly. */
static void cmd_type(int argc, char** argv) {
    if (argc < 2) { printf("FILE NAME MISSING\n"); return; }
    char path[1024];
    if (!sh_resolve_file(argv[1], path, sizeof path)) { printf("NO SUCH FILE NAME\n"); return; }
    FILE* f = fopen(path, "rb");
    if (!f) { printf("NO SUCH FILE NAME\n"); return; }
    unsigned char buf[4096];
    char out[8193];
    size_t k;
    while ((k = fread(buf, 1, sizeof buf, f)) > 0) {
        size_t o = 0;
        for (size_t i = 0; i < k; i++) {
            unsigned char c = buf[i];
            if (c == '\r') {
                out[o++] = '\n';
                if (i + 1 < k && buf[i + 1] == '\n') i++;  /* collapse CRLF */
            } else if (c == '\0') {
                continue;                                  /* skip NUL padding */
            } else {
                out[o++] = (char)c;
            }
        }
        out[o] = '\0';
        sh_puts(out);
    }
    fclose(f);
    sh_puts("\n");   /* leave the next @ prompt on its own line */
}

/* EDIT <name>:<type> - open the file in VS Code on the host. `code` hands the
 * path to the running VS Code instance and returns immediately; a non-existent
 * file opens as a new buffer that is created on first save. */
static void cmd_edit(int argc, char** argv) {
    if (argc < 2) { printf("FILE NAME MISSING\n"); return; }
    char path[1024];
    sh_resolve_file(argv[1], path, sizeof path);  /* out is set even when absent */

#ifdef _WIN32
    /* Windows has no fork(). It also has no `command -v`, and VS Code is a
     * BATCH file (code.cmd) rather than an .exe - so there is nothing here to
     * exec directly and cmd.exe has to be involved either way.
     *
     * "where" is the cmd equivalent of "command -v". */
    if (system("where code >nul 2>nul") != 0) {
        printf("'code' not found on PATH - install VS Code and enable 'Add to PATH'.\n");
        return;
    }
    {
        /* start returns immediately, which is the point of the fork on POSIX.
         * The empty "" is the window TITLE argument: start treats a leading
         * quoted token as the title, so without it the quoted path would be
         * swallowed as one and nothing would open.
         *
         * Quoting the path is safe against the injection the POSIX branch
         * avoids by not using a shell: Windows forbids " in a file name, so the
         * quoted string cannot be broken out of. */
        char cmd[1200];
        snprintf(cmd, sizeof cmd, "start \"\" code \"%s\"", path);
        if (system(cmd) != 0) { printf("Could not launch editor\n"); return; }
        printf("Opening %s in VS Code...\n", path);
    }
#else
    /* Need `code` on PATH (VS Code + Remote-WSL). Check first so we can tell the
     * user instead of silently doing nothing. */
    if (system("command -v code >/dev/null 2>&1") != 0) {
        printf("'code' not found on PATH - install VS Code / the Remote-WSL 'code' shim.\n");
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        /* Child: detach from the terminal and exec VS Code (no shell, so the
         * host path is passed verbatim - no injection from the file name). */
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) { dup2(devnull, 0); dup2(devnull, 1); dup2(devnull, 2); }
        execlp("code", "code", path, (char*)NULL);
        _exit(127);
    } else if (pid > 0) {
        printf("Opening %s in VS Code...\n", path);
    } else {
        printf("Could not launch editor (fork failed)\n");
    }
#endif
}

static void cmd_rename_file(int argc, char** argv) {
    if (argc < 3) { printf("USAGE: RENAME-FILE <old>,<new>\n"); return; }
    char op[1024], np[1024];
    sh_user_path(argv[1], NULL, op, sizeof op);
    sh_user_path(argv[2], NULL, np, sizeof np);
    if (rename(op, np) != 0) { printf("NO SUCH FILE NAME\n"); return; }
    printf("Renamed %s -> %s\n", argv[1], argv[2]);
}

static void cmd_copy_file(int argc, char** argv) {
    /* COPY-FILE <destination>,<source>, as SINTRAN III does it (ndmonlib
     * mon_command_copy_file, measured on lane 2) */
    (void)argc; (void)argv;
    run_mon_command("COPY-FILE", mon_command_copy_file, NULL);
}

static void cmd_list_users(int argc, char** argv) {
    (void)argc; (void)argv;
    const char* root = mon_config_get_sintran_root();
    if (!root || !*root) root = ".";
    DIR* d = opendir(root);
    if (!d) { printf("NO SUCH DIRECTORY\n"); return; }
    printf("Users (directories under %s):\n", root);
    struct dirent* e;
    int n = 0;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", root, e->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) printf("    %s\n", e->d_name);
        n++;
    }
    closedir(d);
    if (n == 0) printf("    (none)\n");
}

static void cmd_create_user(int argc, char** argv) {
    if (argc < 2) { printf("USER NAME MISSING\n"); return; }
    const char* root = mon_config_get_sintran_root();
    if (!root || !*root) root = ".";
    char up[128];
    snprintf(up, sizeof up, "%s", argv[1]);
    str_upper(up);
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, up);
    if (sh_mkdir(p, 0755) != 0) { printf("USER ALREADY EXISTS OR CANNOT CREATE\n"); return; }
    printf("Created user %s\n", up);
}

/* ------------------------------------------------------------------- REPL */

/* SHELL-DUMPS and SHELL-DUMP <name>: the shell's own commands, not SINTRAN's (ndmonlib
 * docs/dump-files.md). */
static void cmd_shell_dump(int argc, char** argv) {
    (void)mon_dump_command(stdout, argc, argv);
}

/* SHELL-PARITY: the shell's own command, not SINTRAN's. Adds or strips SINTRAN's even parity in
 * bit 7, checks a file, or copies a file between the PC and a SINTRAN user folder with the
 * parity added (COPY-IN) or stripped (COPY-OUT). ndmonlib does the work (mon_parity.c, the same
 * code as the ndparity program and the nd100x shell); ADD, STRIP and CHECK take SINTRAN names
 * here, as the other file commands of this shell do. ndmonlib docs/parity.md. */
static void cmd_shell_parity(int argc, char** argv) {
    mon_parity_command(stdout, "SHELL-PARITY", argc - 1, argv + 1, 1);
}

static void dispatch(char* line) {
    char work[1024];
    snprintf(work, sizeof(work), "%s", line);
    char* tok[16];
    int argc = tokenise(work, tok, 16);
    if (argc == 0) return;

    char verb[64];
    snprintf(verb, sizeof(verb), "%s", tok[0]);
    str_upper(verb);

    /* Match against the command table under the abbreviation rule. */
    int match = -1, matches = 0;
    for (int i = 0; i < NCOMMANDS; i++) {
        /* a name typed whole is that command, also when a longer one begins with it
         * (SHELL-DUMP and SHELL-DUMPS) */
        if (strcmp(verb, COMMANDS[i].name) == 0) { match = i; matches = 1; break; }
        if (cmd_matches(verb, COMMANDS[i].name)) { match = i; matches++; }
    }
    if (matches > 1) { printf("AMBIGUOUS COMMAND\n"); return; }
    if (matches == 1) {
        if (COMMANDS[match].needs_login && !g_logged_in) {
            printf("NOT LOGGED IN - use LOGIN <user>\n");
            return;
        }
        {
            const char* t = line;
            while (*t == ' ' || *t == '\t') t++;
            while (*t && *t != ' ' && *t != '\t' && *t != ',') t++; /* the command name */
            g_cmd_tail = t;
        }
        COMMANDS[match].fn(argc, tok);
        g_cmd_tail = "";
        return;
    }
    /* No command matched: treat the verb as a domain name (RECOVER default).
     * Pass the original line's tail (after the program name) as the program's
     * arguments, preserving commas/spacing SINTRAN-style. */
    if (!g_logged_in) { printf("NOT LOGGED IN - use LOGIN <user>\n"); return; }
    const char* tail = line;
    while (*tail && *tail != ' ' && *tail != '\t' && *tail != ',') tail++;  /* skip name */
    while (*tail == ' ' || *tail == '\t' || *tail == ',') tail++;           /* skip seps */
    run_domain(tok[0], tail);
}

/* MODE <file> - run a script of shell commands from a mode file (SINTRAN @MODE).
 * The file may interleave shell commands with input consumed by programs it
 * starts; both read from the one script stream (see g_mode_console). Faithful to
 * real SINTRAN @MODE: NO parameters (one literal file per task, e.g.
 * COMPILE-HELLO:MODE), @CC comment lines, a leading @ herald is tolerated, EOF
 * ends the mode, nesting to depth 10. Default file type :MODE, then :SYMB (the
 * real SINTRAN default). */
static void cmd_mode(int argc, char** argv) {
    if (argc < 2) { printf("FILE NAME MISSING\n"); return; }
    if (g_mode_depth >= 10) { printf("MODE NESTING TOO DEEP (max 10)\n"); return; }

    /* Resolve the script to a host path: an explicit :type wins, else try
     * :MODE then :SYMB; current user's directory first, then SYSTEM. */
    char path[1024];
    int found = 0;
    if (strchr(argv[1], ':')) {
        found = sh_resolve_file(argv[1], path, sizeof path);
    } else {
        char nm[192];
        snprintf(nm, sizeof nm, "%s:MODE", argv[1]);
        found = sh_resolve_file(nm, path, sizeof path);
        if (!found) { snprintf(nm, sizeof nm, "%s:SYMB", argv[1]); found = sh_resolve_file(nm, path, sizeof path); }
    }
    if (!found) { printf("NO SUCH FILE NAME\n"); return; }

    FILE* f = fopen(path, "rb");
    if (!f) { printf("NO SUCH FILE NAME\n"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 4 * 1024 * 1024) { fclose(f); printf("CANNOT READ FILE\n"); return; }
    char* raw = (char*)malloc((size_t)sz + 1);
    if (!raw) { fclose(f); printf("OUT OF MEMORY\n"); return; }
    size_t got = fread(raw, 1, (size_t)sz, f);
    fclose(f);
    raw[got] = '\0';

    /* Save the outer input state (supports nesting), install this script
     * VERBATIM - real SINTRAN mode files take no parameters. */
    ConsoleIO* prev_console = mon_file_table_get_console();
    char*  save_buf = g_mode_buf;
    size_t save_len = g_mode_len, save_pos = g_mode_pos;
    g_mode_buf = raw; g_mode_len = got; g_mode_pos = 0;
    mon_file_table_set_console(&g_mode_console);
    g_mode_active++; g_mode_depth++;

    /* Read shell command lines from the script and dispatch them; a line that
     * starts a program lets that program consume the following lines from the
     * same stream. */
    char line[2048];
    while (shell_goes_on()) {
        int n = mode_getline(line, sizeof line);
        if (n < 0) break;                                /* end of script */
        char* s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '\0') continue;                        /* blank line */
        if (*s == '@') s++;                              /* tolerate the @ herald */
        /* Comments: @CC <text> (SINTRAN), or a leading % / ; (convenience). */
        if (s[0] == '%' || s[0] == ';') continue;
        if ((s[0] == 'C' || s[0] == 'c') && (s[1] == 'C' || s[1] == 'c') &&
            (s[2] == ' ' || s[2] == '\t' || s[2] == '\0')) continue;
        printf("@%s\n", s);                              /* echo like SINTRAN does */
        char work[2048];
        snprintf(work, sizeof work, "%s", s);
        dispatch(work);
    }

    /* Restore the outer input state. */
    g_mode_active--; g_mode_depth--;
    mon_file_table_set_console(prev_console);
    free(raw);
    g_mode_buf = save_buf; g_mode_len = save_len; g_mode_pos = save_pos;
}

/* Bytes ndmonlib's stdio console read from standard input and no program took: the
 * ESCAPE poll reads one byte to look at it, and 313B InBufferState and 66B
 * InBufferSpace read every byte waiting to count them (ndmonlib
 * mon_console_take_readahead). They are the start of what the shell reads next.
 * Without this the first character of the command after any program that does no
 * input call disappeared: @CPU-STAT then FILES ran "ILES" and answered NO SUCH
 * COMMAND OR DOMAIN. */
static char   g_shell_ahead[8192];
static size_t g_shell_ahead_len = 0;

/* The bytes after the command line that started a program: on SINTRAN III they stay in the
 * terminal's input buffer and the program reads them. They go back to ndmonlib's stdio console
 * before the program runs. Without this, after a program that had read every byte waiting
 * (the ND Linker asks how many wait), the next program found the input at its end and its
 * first terminal read gave 316B, TERMINAL LINE IS NOT CONNECTED, while the shell still held
 * the line typed for it (a FORTRAN program run after LINKER-B01, nd-lang
 * docs/measurements/fortran500-2026-12-02.md). */
static void shell_give_back_ahead(void) {
    if (g_shell_ahead_len == 0) return;
    size_t n = mon_console_give_back_readahead(g_shell_ahead, g_shell_ahead_len);
    memmove(g_shell_ahead, g_shell_ahead + n, g_shell_ahead_len - n);
    g_shell_ahead_len -= n;
}

static void shell_take_readahead(void) {
    g_shell_ahead_len += mon_console_take_readahead(g_shell_ahead + g_shell_ahead_len,
                                                    sizeof g_shell_ahead - g_shell_ahead_len);
}

/* A whole line among the bytes taken back: copy it (without its CR or LF) to a new
 * string and remove it. NULL when there is no whole line. A CR or LF at the very start
 * is dropped first, as one byte taken back before always was: it only ended a line a
 * program had read, and keeping it would give an empty command. */
static char* shell_ahead_line(void) {
    size_t skip = 0;
    while (skip < g_shell_ahead_len && (g_shell_ahead[skip] == '\r' || g_shell_ahead[skip] == '\n')) skip++;
    for (size_t i = skip; i < g_shell_ahead_len; i++) {
        if (g_shell_ahead[i] == '\r' || g_shell_ahead[i] == '\n') {
            char* line = (char*)malloc(i - skip + 1);
            if (!line) return NULL;
            memcpy(line, g_shell_ahead + skip, i - skip);
            line[i - skip] = '\0';
            memmove(g_shell_ahead, g_shell_ahead + i + 1, g_shell_ahead_len - i - 1);
            g_shell_ahead_len -= i + 1;
            return line;
        }
    }
    return NULL;
}

/* The bytes taken back with no line end among them, without the CR or LF a program's
 * last line left in front: they are the start of the next command line. Copied to out
 * (NUL-ended) and removed; returns how many. */
static size_t shell_take_ahead_start(char* out, size_t n) {
    size_t skip = 0;
    while (skip < g_shell_ahead_len && (g_shell_ahead[skip] == '\r' || g_shell_ahead[skip] == '\n')) skip++;
    size_t k = g_shell_ahead_len - skip;
    if (k > n - 1) k = n - 1;
    memcpy(out, g_shell_ahead + skip, k);
    out[k] = '\0';
    g_shell_ahead_len = 0;
    return k;
}

#ifdef HAVE_READLINE
/* readline starts its line with these bytes (rl_startup_hook), so they are echoed after
 * the prompt and can be edited like keys typed there. Without it the shell ran the whole
 * line but echoed only what readline read itself: EXIT typed while a program ran showed
 * as "@XIT", CPU-STAT then FILES as "@ILES". */
static char g_rl_start[8192];
static int shell_rl_insert_start(void) {
    if (g_rl_start[0]) rl_insert_text(g_rl_start);
    g_rl_start[0] = '\0';
    rl_startup_hook = NULL;
    return 0;
}
#endif

static char* shell_readline(const char* prompt) {
    if (g_use_telnet) {
        static char tbuf[1024];
        nd500x_telnet_write(prompt);
        int n = nd500x_telnet_readline(tbuf, sizeof tbuf);
        if (n < 0) return NULL;            /* client disconnected */
        return strdup(tbuf);
    }
    shell_take_readahead();
    {
        char* whole = shell_ahead_line();
        if (whole) {
            fputs(prompt, stdout);
            fputs(whole, stdout);
            fputs("\n", stdout);
            fflush(stdout);
            return whole;
        }
    }
#ifdef HAVE_READLINE
    /* On a terminal only: with the hook readline never sees the end of a pipe or a file (it asks
     * how many bytes wait, gets 0, and asks again). */
    rl_event_hook = nd_tty_stdin_is_terminal() ? shell_rl_hangup : NULL;
    if (shell_take_ahead_start(g_rl_start, sizeof g_rl_start) > 0)
        rl_startup_hook = shell_rl_insert_start;
    char* line = readline(prompt);
    if (line && *line) add_history(line);
    return line;
#else
    static char buf[1024];
    size_t k = shell_take_ahead_start(buf, sizeof buf);
    fputs(prompt, stdout);
    fputs(buf, stdout);                 /* the start of the line, echoed as typed */
    fflush(stdout);
    if (!fgets(buf + k, (int)(sizeof(buf) - k), stdin)) {
        if (k == 0) return NULL;
        fputs("\n", stdout);
    }
    size_t n = strlen(buf);
    if (n && buf[n-1] == '\n') buf[n-1] = '\0';
    return strdup(buf);
#endif
}

int nd500x_shell_run(Nd500Machine* machine, Nd500Cpu* cpu, const char* script_path,
                     int telnet_port) {
    g_machine = machine;
    g_cpu = cpu;
    g_logged_in = 0;
    g_running = 1;
    g_hangup = mon_console_stop_flag();

    catch_hangup();

    /* Let MON 317B UECOM actually run nested programs (NC's CAT-500 back-end,
     * other passes) re-entrantly via this shell's DOM load+run path. */
    mon_set_execute_command(shell_execute_command);

    /* MON 70B CallCommand: the SINTRAN commands ndmonlib carries out as SINTRAN III does
     * (CREATE-FILE, measured with nd-lang probes MC41 to MC44); any other command stops
     * the program by name (ndmonlib mon_command.h). */
    mon_set_call_command(shell_call_command);

    /* ND500X_MONLOG=1 enables MON-call tracing to stderr (debugging the shell)
     * and keeps the emulator's informational output; otherwise the shell runs
     * quiet (no DOM-load / MMU-enable / MON-halt notices cluttering the prompt). */
    if (getenv("ND500X_MONLOG")) {
        mon_log_enable(1); mon_log_set_level(MON_LOG_DEBUG);
    } else {
        nd500_quiet = 1;
        nd500_log_quiet = 1;
    }

    /* Telnet transport: start the server and wait for a client before the REPL.
     * Once connected, all shell I/O flows over the socket. */
    if (telnet_port > 0) {
        if (nd500x_telnet_start(telnet_port) != 0) return 1;
        fprintf(stderr, "Waiting for a telnet client on port %d...\n", telnet_port);
        if (!nd500x_telnet_wait_client()) { nd500x_telnet_stop(); return 1; }
        g_use_telnet = 1;
    }

    if (!g_use_telnet && nd_tty_save(&g_cooked_termios) == 0) {
        g_have_cooked = 1;
    }

    /* Auto-log-in as the configured current user (from ini / --user, else the
     * SYSTEM default set by main). LOGIN <other> switches; LOGOUT drops out. */
    g_logged_in = 1;
    mon_vtm_invalidate();
    printf("\nSINTRAN III (nd500x) - user %s. Type HELP for commands.\n",
           mon_config_get_current_user());
    printf("SINTRAN root: %s\n\n", mon_config_get_sintran_root());

    /* Optional scripted commands first (batch). */
    if (script_path) {
        FILE* f = fopen(script_path, "r");
        if (!f) {
            printf("Cannot open script: %s\n", script_path);
        } else {
            char line[1024];
            while (shell_goes_on() && fgets(line, sizeof(line), f)) {
                size_t n = strlen(line);
                if (n && line[n-1] == '\n') line[n-1] = '\0';
                if (line[0] == '\0' || line[0] == '@') {
                    /* allow a leading '@' like the real prompt echo */
                    dispatch(line[0] == '@' ? line + 1 : line);
                } else {
                    dispatch(line);
                }
            }
            fclose(f);
        }
    }

    while (shell_goes_on()) {
        char any[64];
        /* With no users named in USERS.JSON nobody could log in: LOGIN, as before. */
        if (!g_logged_in && g_use_telnet && mon_config_get_user_at(0, any, sizeof any) && !telnet_log_in()) break;
        char* line = shell_readline("@");
        if (!line) break;                 /* EOF */
        dispatch(line);
        free(line);
    }

    /* Each SINTRAN command the programs of this run asked for through MON 70B, with a
     * count and what was done (carried out, 174B, stopped); nothing when there was none. */
    mon_command_summary();

    restore_cooked();
    if (g_use_telnet) nd500x_telnet_stop();
    return 0;
}

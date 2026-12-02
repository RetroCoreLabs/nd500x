/*
 * debugger.h - native debugger REPL and DAP server entry points
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 Ronny Hansen
 *
 * See LICENSE in the repository root for the full text.
 */

#ifndef DEBUGGER_H
#define DEBUGGER_H
#include <stdint.h>
#include "../machine/machine_types.h"

int nd500_debugger_repl(Nd500Machine* m);

/* When the guest console also lives somewhere other than stdin (a telnet
 * terminal), EOF on stdin is just "nobody is typing here any more" - it must
 * NOT be turned into an EOT for the guest, which would close a shell the
 * remote user is still holding. Call with 1 to suppress that EOT. */
void nd500_debugger_set_stdin_eof_quiet(int quiet);
/* Suppress the debugger's banner/readline chrome (used by --ndix). */
void nd500_debugger_set_quiet_banner(int quiet);

/* A hot key that belongs to the EMULATOR rather than to the guest.
 *
 * While the guest owns the terminal every keystroke is forwarded to it, so
 * without a hook like this there is no way to reach the emulator except by
 * killing it. The handler is offered each raw read before the guest sees it and
 * answers with what it did:
 *
 *    0    not my key - give the bytes to the guest
 *   >0    consumed that many leading bytes; the rest still goes to the guest
 *   -1    consumed everything and the session should END (the user chose to
 *         shut the machine down)
 *   -2    these bytes are the START of my key but incomplete - hold them and
 *         read more. A terminal is free to split an escape sequence across two
 *         read()s, and guessing wrong would leak a stray ESC to the guest.
 *
 * Registered by the frontend (nd500x installs the F12 menu); the debugger keeps
 * working with no handler at all, which is what the other frontends do. */
typedef int (*Nd500GuestKeyFn)(Nd500Machine* m, const char* buf, int len);
void nd500_debugger_set_guest_key_handler(Nd500GuestKeyFn fn);
#ifdef DAP_ENABLED
struct DAPServer;
int nd500_dap_start(Nd500Machine* m, int port);
int nd500_dap_stop(void);
int nd500_dap_is_active(void);
/* Block until a DAP client has sent configurationDone; 0, or -1 when the server ended first */
int nd500_dap_wait_configured(void);
/* The program the debugger follows has ended (the SINTRAN shell's run loop): the client gets
 * "exited" with exit_code, then "terminated". Nothing when no DAP server runs. */
void nd500_dap_program_ended(int exit_code);
/* The programs a client can attach to. A host that runs several (one Nd500Machine each) adds
 * each one at its start, after nd500_dap_start(NULL, port) or before it, and removes it at its
 * end; the client names one by its number in the attach argument "programContext". An attach
 * without a number takes the program it is on already, or the only one there is. The machine
 * chosen is the only one the debugger touches: the others run on and have none of its
 * breakpoints. Call these without the machine's CPU lock, from any thread.
 *
 * add: 0; -1 when the number or the machine is there already, or the table (64) is full. name is
 * copied. */
int nd500_dap_add_machine(Nd500Machine* m, int number, const char* name);
/* The program of m has ended: a client on it gets "exited" with exit_code, then "terminated". */
void nd500_dap_remove_machine(Nd500Machine* m, int exit_code);
/* The same for the dump of a program that has ended (nd500_dump_load): the client can look and
 * nothing else. stop_text is the text of the stop it is told after its attach; has_page says
 * whether the dump holds a physical page. Both must stay until nd500_dap_remove_machine. */
int nd500_dap_add_dump(Nd500Machine* m, int number, const char* name, const char* stop_text,
                       int (*has_page)(const void* ctx, uint32_t physical_page), const void* ctx);
/* Register callbacks on a server without starting transport/thread
 * (unit tests drive callbacks directly through the server struct) */
int nd500_dap_bind(Nd500Machine* m, struct DAPServer* server);
#endif

/* Domain tracking for the debugger: the table and ndlib_register_domain are in
 * src/ndlib/ndlib_domains.h, filled by the DOM loader. */



#endif /* DEBUGGER_H */

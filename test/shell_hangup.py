#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# The console of the shell goes away (its terminal is closed, SIGHUP): at the prompt, and while a program computes without end. The
# shell ends by itself, so the session's end is made (ndmonlib mon_session_end at exit), not cut off.
#   shell_hangup.py <nd500x>
import os, pty, select, shutil, signal, socket, struct, subprocess, sys, tempfile, time

def make_loop(d):
    """LOOP: an old-format domain that goes to itself (C0 00)."""
    code = bytes([0xC0, 0x00]).ljust(0x200, b"\0")
    open(os.path.join(d, "LOOP.PSEG"), "wb").write(code)
    open(os.path.join(d, "LOOP.DSEG"), "wb").write(bytes(0x1000))
    desc = bytearray(0x5000)
    def p16(at, v): struct.pack_into(">H", desc, at, v)
    def p32(at, v): struct.pack_into(">I", desc, at, v)
    def name(at): desc[at:at + 5] = b"LOOP'"
    name(0x4000 + 4); p16(0x4000 + 58, 0xD804); p16(0x4000 + 86, (1 << 11) | (1 << 6))
    p32(0x4000 + 92, 0x1FF); p32(0x4000 + 100, 0xFFF)
    p32(256, 0x4000); name(260); p16(256 + 28, 1 << 14); p32(256 + 30, 0x08000000)
    p32(256 + 48, 2); p32(256 + 52, 2)
    open(os.path.join(d, "DESCRIPTION-FILE.DESC"), "wb").write(desc)

def run(nd500x, root, lines, wait_for):
    """The shell on a terminal of its own; the terminal is closed as a window is: the kernel sends SIGHUP."""
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(root)
        os.execv(nd500x, [nd500x, "--monitor", "--config", os.path.join(root, "nd500x.ini")])
    out = b""
    sent = False
    end = time.time() + 20
    while time.time() < end and wait_for not in out:
        if not sent and b"SINTRAN root" in out:
            os.write(fd, lines)
            sent = True
        if select.select([fd], [], [], 0.1)[0]:
            out += os.read(fd, 4096)
    time.sleep(0.5)
    os.close(fd)
    for _ in range(200):
        got, status = os.waitpid(pid, os.WNOHANG)
        if got:
            return (-os.WTERMSIG(status) if os.WIFSIGNALED(status) else os.WEXITSTATUS(status)), out
        time.sleep(0.1)
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    return "still running", out

def run_telnet(nd500x, root, lines, wait_for):
    """The shell on a telnet line; the client closes the line."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    p = subprocess.Popen([nd500x, "--monitor", "--telnet=%d" % port, "--config", os.path.join(root, "nd500x.ini")],
                         cwd=root, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    out = b""
    line = None
    sent = False
    end = time.time() + 20
    while time.time() < end and wait_for not in out:
        if line is None:
            try:
                line = socket.create_connection(("127.0.0.1", port), 1)
            except OSError:
                time.sleep(0.05)
            continue
        if not sent and b"SINTRAN root" in out:
            line.sendall(lines.replace(b"\n", b"\r"))
            sent = True
        if select.select([line], [], [], 0.1)[0]:
            out += line.recv(4096)
    time.sleep(0.5)
    line.close()
    try:
        return p.wait(20), out
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
        return "still running", out

def main():
    root = tempfile.mkdtemp(prefix="nd500x-hangup-")
    bad = 0
    try:
        for d in ("SYSTEM", "GUEST", "SCRATCH"): os.mkdir(os.path.join(root, d))
        open(os.path.join(root, "nd500x.ini"), "w").write("sintran-root = %s\nuser = GUEST\n" % root)
        open(os.path.join(root, "USERS.JSON"), "w").write('{"users": [{"name": "SYSTEM", "directory_index": 0, "user_index": 0}, {"name": "GUEST", "directory_index": 0, "user_index": 9}]}')
        make_loop(os.path.join(root, "GUEST"))
        for what, lines, wait_for in (("at the prompt", b"LIST-USERS ,TERMINAL\n", b"PACK-ONE:GUEST"),
                                      ("a program computes", b"LOOP\n", b"-- LOOP placed")):
            for line, fn in (("terminal", run), ("telnet line", run_telnet)):
                rc, out = fn(sys.argv[1], root, lines, wait_for)
                ok = rc == 0 and wait_for in out
                print("%s: %s closed %s: exit status %s" % ("PASS" if ok else "FAIL", line, what, rc))
                if not ok:
                    bad = 1
                    print(out[-600:].decode("latin-1"))
        # Input that is no terminal and ends (a pipe, a file): the shell ends after the last line.
        for what, lines in (("a command", b"LIST-USERS ,TERMINAL\n"), ("nothing", b"")):
            try:
                rc = subprocess.run([sys.argv[1], "--monitor", "--config", os.path.join(root, "nd500x.ini")], cwd=root,
                                    input=lines, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20).returncode
            except subprocess.TimeoutExpired:
                rc = "still running"
            print("%s: piped input ends after %s: exit status %s" % ("PASS" if rc == 0 else "FAIL", what, rc))
            if rc != 0:
                bad = 1
    finally:
        shutil.rmtree(root)
    return bad

sys.exit(main())

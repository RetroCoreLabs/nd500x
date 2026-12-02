#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# The shell on a telnet line: WHO-IS-ON, ENTER, CHANGE-PASSWORD, LOGOUT, and the log-in of the line
# after it, with the texts of SINTRAN III VSX/500 L (nd-lang docs/measurements/log-in-out-2026-12-02.md
# and sessions-2026-12-02.md, lane 2).
#   shell_login.py <nd500x> [seconds one answer may take, 20]
import os, re, shutil, socket, subprocess, sys, tempfile, time

failed = 0
# A password check takes 10 to 20 s in a ThreadSanitizer build, which gives a longer limit.
limit = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0

def check(ok, what, got=b""):
    global failed
    print("%s: %s%s" % ("PASS" if ok else "FAIL", what, "" if ok else "\n    got %r" % got))
    failed += not ok

class Line:
    def __init__(self, port):
        end = time.time() + limit
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", port), 1)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.1)
        self.s.settimeout(0.1)

    def do(self, text, until):
        """Types text and gives what comes, up to `until` at its end."""
        self.s.sendall(text)
        got = b""
        end = time.time() + limit
        while time.time() < end and not got.endswith(until):
            try:
                b = self.s.recv(4096)
            except socket.timeout:
                continue
            if not b:
                break
            got += b
        return got

def main():
    nd500x = os.path.abspath(sys.argv[1])
    root = tempfile.mkdtemp(prefix="nd500x_login_")
    p = None
    try:
        os.mkdir(os.path.join(root, "SYSTEM"))
        os.mkdir(os.path.join(root, "LANE2"))
        with open(os.path.join(root, "USERS.JSON"), "w") as f:
            f.write('{"users":[{"name":"SYSTEM"},{"name":"LANE2"}]}')
        with open(os.path.join(root, "nd500x.ini"), "w") as f:
            f.write("sintran-root = %s\nuser = SYSTEM\n" % root)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        p = subprocess.Popen([nd500x, "--monitor", "--telnet=%d" % port, "--config", os.path.join(root, "nd500x.ini")],
                             cwd=root, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        t = Line(port)
        got = t.do(b"", b"@")
        check(b"user SYSTEM" in got, "the start is logged in as before", got)
        got = t.do(b"WHO-IS-ON\r", b"@")
        check(got == b"WHO-IS-ON\r\n\r\n===>      1  SYSTEM\r\n@", "WHO-IS-ON", got)
        got = t.do(b"ENTER LANE2\r", b"@")
        check(got == b"ENTER LANE2\r\n\r\n@", "ENTER at @", got)
        t.do(b"CLEAR-PASSWORD\r", b"USER NAME: ")
        got = t.do(b"LANE2\r", b"@")
        check(got == b"LANE2\r\n@", "CLEAR-PASSWORD asks for the user", got)
        got = t.do(b"LOGIN LANE2\r", b"@")
        got = t.do(b"CHANGE-PASSWORD\r", b"OLD PASSWORD: ")
        got = t.do(b"\r", b"NEW PASSWORD: ")
        got = t.do(b"orange\r", b"@")
        check(got == b"\r\n@", "CHANGE-PASSWORD: the new one is not echoed", got)
        got = t.do(b"CHANGE-PASSWORD NOPE,XX\r", b"@")
        check(got == b"CHANGE-PASSWORD NOPE,XX\r\n\r\nWRONG PASSWORD\r\n@", "WRONG PASSWORD", got)
        got = t.do(b"CLEAR-PASSWORD SYSTEM\r", b"@")
        check(got.endswith(b"\r\n\r\nYOU ARE NOT AUTHORIZED TO DO THIS\r\n@"), "CLEAR-PASSWORD by LANE2", got)
        got = t.do(b"LOGOUT\r", b"--EXIT--\r\n")
        check(re.fullmatch(rb"LOGOUT\r\n \d\d\.\d\d\.\d\d     [ \d]\d [A-Z]+   \d{4}\r\n--EXIT--\r\n", got) is not None,
              "LOGOUT: the date line, --EXIT--", got)
        # what is typed before the ESCAPE on a free line is not answered: the header is all that comes
        got = t.do(b"WHO-IS-ON\r\x1b", b"ENTER ")
        check(re.fullmatch(rb"\r\n \d\d\.\d\d\.\d\d     [ \d]\d [A-Z]+   \d{4}\r\n SINTRAN III - VSX/500 L\r\n\r\nENTER ", got)
              is not None, "nothing but ESCAPE is answered on a free line: the header", got)
        got = t.do(b"lane2\r", b"PASSWORD: ")
        check(got == b"lane2\r\nPASSWORD: ", "the name, PASSWORD", got)
        got = t.do(b"apple\r", b"ENTER ")
        check(got == b"\r\n\r\nENTER ", "a wrong password", got)
        t.do(b"lane2\r", b"PASSWORD: ")
        t0 = time.time()
        got = t.do(b"apple\r", b"ENTER ")
        check(got == b"\r\n\r\nENTER " and time.time() - t0 >= 1.0, "the second waits a second more", got)
        t.do(b"lane2\r", b"PASSWORD: ")
        got = t.do(b"orange\r", b"@")
        check(got == b"\r\nOK\r\n@", "the right one", got)
        got = t.do(b"WHO-IS-ON\r", b"@")
        check(got == b"WHO-IS-ON\r\n\r\n===>      1  LANE2\r\n@", "WHO-IS-ON: the user logged in", got)
        t.do(b"EXIT\r", b"the line is closed")    # ends with the connection
        try:
            check(p.wait(limit) == 0, "EXIT")
        except subprocess.TimeoutExpired:
            check(False, "EXIT")
            p.kill()
            p.wait()
    finally:
        if p is not None and p.poll() is None:
            p.kill()
            p.wait()
        shutil.rmtree(root, ignore_errors=True)
    return 1 if failed else 0

sys.exit(main())

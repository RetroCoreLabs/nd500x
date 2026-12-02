#!/usr/bin/env python3
# LIST-FILES and COPY-FILE print at the telnet client that typed them, not on the screen nd500x
# was started from. Usage: shell_telnet_output.py <nd500x> <work dir>
import os, shutil, socket, struct, subprocess, sys, time

nd500x, work = sys.argv[1], sys.argv[2]
shutil.rmtree(work, ignore_errors=True)
for d in ("SYSTEM", "GUEST", "SCRATCH"):
    os.makedirs(os.path.join(work, d))
with open(os.path.join(work, "nd500x.ini"), "w") as f:
    f.write("sintran-root = %s\nuser = GUEST\n" % work)
with open(os.path.join(work, "USERS.JSON"), "w") as f:
    f.write('{"users": [{"name": "SYSTEM", "directory_index": 0, "user_index": 0},'
            ' {"name": "GUEST", "directory_index": 0, "user_index": 9}]}')
with open(os.path.join(work, "GUEST", "ABCDEF.DATA"), "w") as f:
    f.write("HELLO")
def make_terms(d):
    """TERMS: 122B of 61B, output part; 2B of 61B (*) and of 1 (k); 52B of 1, mode 1; 0B."""
    def call(no, *at):
        c = bytes([0xC3, 0xF8, 0, 0, no, len(at)])
        for a in at:
            c += bytes([0xC4, 8, 0, 0, a])
        return c
    code = call(0o122, 0, 4, 4, 12) + call(2, 0, 16) + call(2, 4, 20) + call(0o52, 4, 4) + call(0)
    open(os.path.join(d, "TERMS.PSEG"), "wb").write(code.ljust(0x200, b"\0"))
    open(os.path.join(d, "TERMS.DSEG"), "wb").write(
        struct.pack(">6I", 0o61, 1, 0, 99, ord("*"), ord("k")).ljust(0x1000, b"\0"))
    desc = bytearray(0x5000)
    def p16(at, v): struct.pack_into(">H", desc, at, v)
    def p32(at, v): struct.pack_into(">I", desc, at, v)
    def name(at): desc[at:at + 6] = b"TERMS'"
    name(0x4000 + 4); p16(0x4000 + 58, 0xD804); p16(0x4000 + 86, (1 << 11) | (1 << 6))
    p32(0x4000 + 92, 0x1FF); p32(0x4000 + 100, 0xFFF)
    p32(256, 0x4000); name(260); p16(256 + 28, 1 << 14); p32(256 + 30, 0x08000000)
    p32(256 + 48, 2); p32(256 + 52, 2)
    open(os.path.join(d, "DESCRIPTION-FILE.DESC"), "wb").write(desc)

make_terms(os.path.join(work, "GUEST"))
s = socket.socket()
s.bind(("127.0.0.1", 0))
port = s.getsockname()[1]
s.close()
out = open(os.path.join(work, "stdout"), "wb")
p = subprocess.Popen([nd500x, "--monitor", "--config", os.path.join(work, "nd500x.ini"),
                      "--telnet", str(port)], cwd=work, stdin=subprocess.DEVNULL,
                     stdout=out, stderr=subprocess.STDOUT)
got = b""
fails = []
try:
    c = None
    end = time.time() + 20
    while c is None and time.time() < end:
        try:
            c = socket.create_connection(("127.0.0.1", port), 2)
        except OSError:
            time.sleep(0.05)
    if c is None:
        sys.exit("no connection")
    c.settimeout(0.2)

    def until(text, seconds=10):
        global got
        end = time.time() + seconds
        while text not in got and time.time() < end:
            try:
                d = c.recv(4096)
                if not d:
                    break
                got += d
            except socket.timeout:
                pass
        ok = text in got
        got = got.split(text, 1)[1] if ok else got
        return ok

    def want(text, what):
        if not until(text, 5):
            fails.append(what)

    want(b"\r\n@", "the first prompt")
    c.sendall(b"LIST-FILES ABC,TERMINAL\r")
    want(b"ABCDEF:DATA", "the line of LIST-FILES at the client")
    c.sendall(b"COPY-FILE ABCDEF:DATA,NOFILE:DATA\r")
    want(b"NO SUCH FILE NAME", "the message of COPY-FILE at the client")
    c.sendall(b"TERMS\r")
    want(b"TERMS placed", "TERMS starts")
    want(b"k", "a byte of a reserved terminal with no window goes nowhere, the own one comes out")
    want(b"@", "the prompt after it")
    c.sendall(b"zq\r")
    want(b"ZQ\r\n", "capital letters (52B) at the prompt")
    c.sendall(b"LOGOUT\r")
    want(b"--EXIT--", "the log-out")
    c.sendall(b"\x1b")
    want(b"ENTER ", "the log-in")
    c.sendall(b"zq")
    want(b"ZQ", "capital letters at the log-in")
    time.sleep(0.5)
    c.close()
finally:
    try:
        p.wait(10)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
out.close()
with open(os.path.join(work, "stdout"), "rb") as f:
    local = f.read()
if b"ABCDEF:DATA" in local:
    fails.append("LIST-FILES printed on the local screen")
if fails:
    print("FAIL:", "; ".join(fails))
    print("local:", local.decode("latin-1"))
    print("client, not matched:", got.decode("latin-1"))
    sys.exit(1)
print("shell_telnet_output: passed")
shutil.rmtree(work, ignore_errors=True)

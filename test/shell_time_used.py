#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# TIME-USED after an ND-500 program: the instructions the CPU executed reach ndmonlib (mon_cpu_executed) and,
# with cpu-instructions-per-second = 1 in the config, count as seconds of ND-500 CPU; the ND-100 line says 0
# (nothing ran there). The lines as SINTRAN III VSX/500 L printed them (nd-lang probes GTPC, MONPF, lane 2).
#   shell_time_used.py <nd500x> <work dir>
import os, pty, select, shutil, signal, struct, sys, time

nd500x, work = sys.argv[1], sys.argv[2]
shutil.rmtree(work, ignore_errors=True)
for d in ("SYSTEM", "GUEST", "SCRATCH"):
    os.makedirs(os.path.join(work, d))
with open(os.path.join(work, "nd500x.ini"), "w") as f:
    f.write("sintran-root = %s\nuser = GUEST\ncpu-instructions-per-second = 1\n" % work)
with open(os.path.join(work, "USERS.JSON"), "w") as f:
    f.write('{"users": [{"name": "SYSTEM", "directory_index": 0, "user_index": 0},'
            ' {"name": "GUEST", "directory_index": 0, "user_index": 9}]}')

def make_caps(d):
    """CAPS: 52B of 1, mode 1; 0B (the call bytes as in shell_telnet_output.py)."""
    def call(no, *at):
        c = bytes([0xC3, 0xF8, 0, 0, no, len(at)])
        for a in at:
            c += bytes([0xC4, 8, 0, 0, a])
        return c
    code = call(0o52, 0, 0) + call(0)
    open(os.path.join(d, "CAPS.PSEG"), "wb").write(code.ljust(0x200, b"\0"))
    open(os.path.join(d, "CAPS.DSEG"), "wb").write(struct.pack(">I", 1).ljust(0x1000, b"\0"))
    desc = bytearray(0x5000)
    def p16(at, v): struct.pack_into(">H", desc, at, v)
    def p32(at, v): struct.pack_into(">I", desc, at, v)
    def name(at): desc[at:at + 5] = b"CAPS'"
    name(0x4000 + 4); p16(0x4000 + 58, 0xD804); p16(0x4000 + 86, (1 << 11) | (1 << 6))
    p32(0x4000 + 92, 0x1FF); p32(0x4000 + 100, 0xFFF)
    p32(256, 0x4000); name(260); p16(256 + 28, 1 << 14); p32(256 + 30, 0x08000000)
    p32(256 + 48, 2); p32(256 + 52, 2)
    open(os.path.join(d, "DESCRIPTION-FILE.DESC"), "wb").write(desc)

make_caps(os.path.join(work, "GUEST"))
pid, fd = pty.fork()
if pid == 0:
    os.chdir(work)
    os.execv(nd500x, [nd500x, "--monitor", "--config", os.path.join(work, "nd500x.ini")])
got = b""
fails = []

def until(text, seconds=10):
    global got
    end = time.time() + seconds
    while text not in got and time.time() < end:
        if select.select([fd], [], [], 0.1)[0]:
            try:
                d = os.read(fd, 4096)
            except OSError:
                break
            if not d:
                break
            got += d
    ok = text in got
    got = got.split(text, 1)[1] if ok else got
    return ok

try:
    if not until(b"@", 20):
        fails.append("the first prompt")
    os.write(fd, b"CAPS\n")
    if not until(b"CAPS placed", 10) or not until(b"@", 10):
        fails.append("CAPS runs")
    os.write(fd, b"TIME-USED\n")
    if not until(b" ND-100 CPU TIME USED IS    0 SECS", 5):
        fails.append("the ND-100 line: 0 SECS")
    if not until(b" ND-500 CPU TIME USED IS", 5):
        fails.append("the ND-500 line after an ND-500 program")
    elif not until(b" SECS", 5) or not until(b" TIME LOGGED ON IS", 5):
        fails.append("the ND-500 time in seconds, then the time logged on")
    os.write(fd, b"EXIT\n")
    time.sleep(0.5)
finally:
    os.close(fd)
    for _ in range(100):
        if os.waitpid(pid, os.WNOHANG)[0]:
            break
        time.sleep(0.1)
    else:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
if fails:
    print("FAIL:", "; ".join(fails))
    print("not matched:", got.decode("latin-1"))
    sys.exit(1)
print("shell_time_used: passed")
shutil.rmtree(work, ignore_errors=True)

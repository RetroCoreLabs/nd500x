#!/usr/bin/env bash
# speed-compare.sh - is a build of the emulator slower than another one?
#
# Usage: speed-compare.sh <speed_run before> <speed_run after> [rounds]   (default 20 rounds)
#
# Runs each program on one core, one round of every program at a time: before, after, before again.
# The second "before" gives the noise: what two runs of the same build differ by. Reports the median
# user time per instruction (ns). The instruction counts must be the same in every run.
#
# Programs: a loop of 6 million instructions and, when PLANC-500 and a source are there,
# a PLANC-500 compile. SINTRAN_ROOT (default ~/ND500USERS) holds SYSTEM/PLANC-500-G00.DOM;
# SPEED_SOURCE is a PLANC source (CR LF line ends). SPEED_CORE (default 2) is the core.
set -u -o pipefail
[ $# -ge 2 ] || { sed -n '2,12p' "$0"; exit 2; }
BEFORE="$1" AFTER="$2" ROUNDS="${3:-20}"
ROOT="${SINTRAN_ROOT:-$HOME/ND500USERS}" CORE="${SPEED_CORE:-2}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nd500x-speed.XXXXXX")" || exit 2
trap 'rm -rf "$WORK"' EXIT
export ND500X_PIN_CLOCK=1

PROGRAMS="loop"
if [ -n "${SPEED_SOURCE:-}" ] && [ -f "$ROOT/SYSTEM/PLANC-500-G00.DOM" ]; then
    PROGRAMS="loop compile"
    mkdir -p "$WORK/root/GUEST" "$WORK/root/SCRATCH"
    ln -s "$ROOT/SYSTEM" "$WORK/root/SYSTEM"
    echo '{ "users": [ { "name": "GUEST", "directory_index": 0, "user_index": 9 } ] }' > "$WORK/root/USERS.JSON"
    cp "$SPEED_SOURCE" "$WORK/root/GUEST/SPEED.PLNC"
    : > "$WORK/root/GUEST/SPEED.LIST"
    : > "$WORK/root/GUEST/SPEED.NRF"
fi

one() { # binary, program
    if [ "$2" = loop ]; then
        taskset -c "$CORE" "$1" loop | tail -n 1
    else
        taskset -c "$CORE" "$1" "$WORK/root" GUEST "$ROOT/SYSTEM/PLANC-500-G00.DOM" \
            'COMPILE SPEED,SPEED:LIST,SPEED:NRF\rEXIT\r' | tail -n 1
    fi
}

for ((i = 0; i < ROUNDS; i++)); do
    for p in $PROGRAMS; do
        for w in before after again; do
            if [ "$w" = after ]; then bin="$AFTER"; else bin="$BEFORE"; fi
            one "$bin" "$p" >> "$WORK/$p.$w" 2>> "$WORK/log" || { echo "$p ($w) failed"; exit 1; }
        done
    done
done

STATUS=0
for p in $PROGRAMS; do
    python3 - "$WORK" "$p" <<'EOF' || STATUS=1
import statistics, sys
work, p = sys.argv[1:]
def read(w):
    rows = [l.split() for l in open(f"{work}/{p}.{w}")]
    return [int(r[0]) for r in rows], [float(r[1]) * 1e9 / int(r[0]) for r in rows]
steps = set()
m = {}
for w in ("before", "after", "again"):
    s, t = read(w)
    steps |= set(s)
    m[w] = statistics.median(t)
    print(f"{p:8} {w:7} median {m[w]:.3f} ns an instruction, lowest {min(t):.3f}, highest {max(t):.3f}")
noise = abs(m["again"] - m["before"])
diff = m["after"] - (m["before"] + m["again"]) / 2
print(f"{p:8} noise {100 * noise / m['before']:.2f} %, after against before {100 * diff / m['before']:+.2f} %,"
      f" instructions {'equal: %d' % steps.pop() if len(steps) == 1 else 'DIFFER: %s' % sorted(steps)}")
EOF
done
exit $STATUS

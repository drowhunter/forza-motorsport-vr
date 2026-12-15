#!/bin/bash
# probes.sh FIRST LAST -- in a race with dev_keys = 1: step the HUD draw probe
# (Ctrl+F12, 16 states) to FIRST..LAST, taking build/camfind/shots/probeK.png
# at each, then back to 0.
S="$(cd "$(dirname "$0")" && pwd)"
V="python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py"; K="python $S/key.py"
$V game focus >/dev/null || { echo "game not in front"; exit 1; }
a=${1:-1}; b=${2:-11}
for i in $(seq 1 $b); do $K ctrl+f12 || exit 1; [ $i -ge $a ] && { sleep 2; $V game shot probe$i >/dev/null; }; done
for i in $(seq $b 15); do $K ctrl+f12 || exit 1; done

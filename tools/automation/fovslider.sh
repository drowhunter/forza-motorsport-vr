#!/bin/bash
# fovslider.sh left|right N : pause, settings, Gameplay & HUD, Cockpit FOV, move N, save, resume
S="$(cd "$(dirname "$0")" && pwd)"
K="python $S/key.py"; W() { python -c "import time;time.sleep($1)"; }
python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py game focus >/dev/null
$K esc; W 3; $K down,down,down,enter; W 4; $K "]"; W 1.5; $K "]"; W 2
for i in $(seq 1 36); do $K down; W 0.22; done
for i in $(seq 1 $2); do $K $1; W 0.3; done
python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py game shot slider >/dev/null
$K esc; W 3; $K enter; W 3; $K enter; W 4
grep "game renders" "/z/SteamLibrary/steamapps/common/Forza Motorsport/forzavr.log" | tail -1

#!/bin/bash
# Launch (via trial.sh) and drive to a standing start in cockpit.
S="$(cd "$(dirname "$0")" && pwd)"
K="python $S/key.py"; W() { python -c "import time;time.sleep($1)"; }
V="python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py"
$S/trial.sh "${1:-dev_keys = 1\n}" 45 2>/dev/null | head -1
$V game focus >/dev/null; $K enter; W 10
$K down,enter; W 3; $K down,down,down,enter; W 5; $K enter; W 5; $K down,enter; W 5
python $S/event.py; $K enter; W 3; $K enter; W 80; $K enter; W 25
$V game shot route_end

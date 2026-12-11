#!/bin/bash
# hunt.sh "<command>"  -> runs one dev hunt command and prints its output
G="/z/SteamLibrary/steamapps/common/Forza Motorsport"
O="$G/fmvr_hunt.out"; n=$( [ -f "$O" ] && wc -l < "$O" || echo 0 )
printf "%s\n" "$1" > "$G/fmvr_hunt.cmd"
for i in $(seq 1 600); do [ -f "$O" ] && tail -n +$((n+1)) "$O" 2>/dev/null | grep -q "^done" && break; python -c "import time;time.sleep(0.5)"; done
tail -n +$((n+1)) "$O"

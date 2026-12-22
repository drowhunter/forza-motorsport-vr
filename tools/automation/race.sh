#!/bin/bash
# race.sh ["<ini lines>"] -- launch with the current build and drive to a standing
# start; waits for the title screen instead of a fixed time.
S="$(cd "$(dirname "$0")" && pwd)"; K="python $S/key.py"
if [ "$FMVR_EDITION" = gamepass ]; then
  G="/d/XboxGames/Forza Motorsport/Content"; P=vrmod_gamepass.json
else
  G="/z/SteamLibrary/steamapps/common/Forza Motorsport"; P=vrmod.json
fi
export FMVR_PROFILE=$P
V="python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py --profile $P"
tasklist | grep -qiE "forza_steamworks|forza_gaming" && { echo "game already running"; exit 1; }
$S/trial.sh "${1:-dev_keys = 1\n}" 10 2>/dev/null | head -1
for i in $(seq 1 60); do grep -q "GetDisplayModeList" "$G/forzavr.log" && break; sleep 5; done
# Some launches take 10+ minutes to start the headset session; keys sent
# before it land in the wrong menus (2026-12-14: Private Multiplayer). Wait
# for the first Present, and for the OpenXR session when one is starting.
for i in $(seq 1 240); do grep -q "Present #0" "$G/forzavr.log" && break; sleep 5; done
grep -q "Present #0" "$G/forzavr.log" || { echo "no Present after 20 min"; exit 1; }
# Then the title screen: 30 s after Present was too early once (2026-12-22),
# the keys went to Buy Car. Nine 5-second timing lines is late enough.
for i in $(seq 1 60); do [ "$(grep -c "timing:" "$G/forzavr.log")" -ge 9 ] && break; sleep 2; done
set -e; $K enter; sleep 10; $K down,enter; sleep 3; $K down,down,down,enter; sleep 5; $K enter; sleep 5
$K down,enter; sleep 5; python $S/event.py; $K enter; sleep 3; $K enter; sleep 80; $K enter; sleep 30
$V game shot route_end

#!/bin/bash
# usage: trial.sh "<ini lines>" [seconds]
# FMVR_EDITION=gamepass runs the Game Pass copy (profile vrmod_gamepass.json).
if [ "$FMVR_EDITION" = gamepass ]; then
  G="/d/XboxGames/Forza Motorsport/Content"; P=vrmod_gamepass.json; X=forza_gaming
else
  G="/z/SteamLibrary/steamapps/common/Forza Motorsport"; P=vrmod.json; X=forza_steamworks
fi
export FMVR_PROFILE=$P
V="python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py --profile $P"
cd /d/Modding/ForzaMotorSportVR
for i in $(seq 1 20); do tasklist | grep -qi $X || break; sleep 1; done
cp build/Release/forza/dxgi.dll "$G/dxgi.dll"
printf "log = 1\n%b" "$1" > "$G/forzavr.ini"
timeout 200 $V game launch >/dev/null 2>&1
secs=${2:-60}; alive=1
for i in $(seq 1 $secs); do tasklist | grep -qi $X || { echo "EXITED after ${i}s"; alive=0; break; }; sleep 1; done
[ $alive = 1 ] && echo "ALIVE after ${secs}s"
grep -E "ERROR|WARN|exception|detach|frame [0-9]+:" "$G/forzavr.log" | grep -v census | head -40
tail -2 "$G/forzavr.log"

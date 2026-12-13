#!/bin/bash
# usage: trial.sh "<ini lines>" [seconds]
G="/z/SteamLibrary/steamapps/common/Forza Motorsport"
V="python /c/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py"
cd /d/Modding/ForzaMotorSportVR
for i in $(seq 1 20); do tasklist | grep -qi forza_steamworks || break; sleep 1; done
cp build/Release/forza/dxgi.dll "$G/dxgi.dll"
printf "log = 1\n%b" "$1" > "$G/forzavr.ini"
timeout 200 $V game launch >/dev/null 2>&1
secs=${2:-60}; alive=1
for i in $(seq 1 $secs); do tasklist | grep -qi forza_steamworks || { echo "EXITED after ${i}s"; alive=0; break; }; sleep 1; done
[ $alive = 1 ] && echo "ALIVE after ${secs}s"
grep -E "ERROR|WARN|exception|detach|frame [0-9]+:" "$G/forzavr.log" | grep -v census | head -40
tail -2 "$G/forzavr.log"

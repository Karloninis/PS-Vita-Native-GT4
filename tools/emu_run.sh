#!/bin/bash
D=/opt/gt4gxm/gt4vita/out/emu; VPK=$1; ID=$2; T=${3:-20}; KEYS=${4:-}; EVERY=${5:-5}
rm -f $D/*.png $D/*.log /home/vitauser/vita/ux0/data/gt4vita/log.txt
A=/home/vitauser/vita/ux0/app/$ID; mkdir -p $A; unzip -qo $VPK -d $A; chown -R vitauser:vitauser $A
Xvfb :77 -screen 0 1280x800x24 >/dev/null 2>&1 & XP=$!
sleep 1
su - vitauser -c "cd /home/vitauser && DISPLAY=:77 SDL_AUDIODRIVER=dummy LP_NUM_THREADS=2 timeout -k 3 $((T+15)) setarch -R /opt/gt4gxm/vita3k/vita3k/build/rel/bin/Vita3K -r $ID" > $D/vita3k.log 2>&1 & VP=$!
for ((s=1; s<=T; s++)); do
  sleep 1
  for k in $KEYS; do [ "${k#*@}" = "$s" ] && DISPLAY=:77 xdotool keydown ${k%@*} && sleep 0.3 && DISPLAY=:77 xdotool keyup ${k%@*}; done
  ((s % EVERY == 0)) && DISPLAY=:77 import -window root $D/$(printf %03d $s).png
  kill -0 $VP 2>/dev/null || { echo "emulator ended at ${s}s"; break; }
done
pkill -KILL -u vitauser Vita3K; kill $XP 2>/dev/null; wait 2>/dev/null
ls $D | tr '\n' ' '

#!/bin/bash
# Runs one measurement inside a container or on a test machine.
#
#   run.sh <build dir> <mode> <seconds> [server options] -- [viewer options]
#
# NETEM="rate 20mbit delay 20ms" shapes the loopback interface (needs root).
# LOGS=<dir> keeps the logs and a screenshot of both sides.
set -u
build=$1 mode=$2 secs=$3
shift 3
server=() viewer=() side=server
for a in "$@"; do
  if [ "$a" = -- ]; then side=viewer
  elif [ $side = server ]; then server+=("$a"); else viewer+=("$a"); fi
done
here=$(cd "$(dirname "$0")" && pwd)
logs=${LOGS:-$(mktemp -d)}
mkdir -p "$logs"
size=${SIZE:-1920x1080}
xvnc=${XVNC:-$build/unix/xserver/hw/vnc/Xvnc}
client=${VIEWER:-$build/vncviewer/vncviewer}
port=5917

[ -x "$logs/glass" ] || gcc -O2 "$here/glass.c" -o "$logs/glass" -lX11 -lXext -lm -lpthread
mkdir -p /tmp/.X11-unix 2>/dev/null

"$xvnc" :17 -geometry $size -depth 24 -rfbport $port -SecurityTypes None \
  -Log '*:stderr:30' "${server[@]}" > "$logs/server.log" 2>&1 &
sp=$!
Xvfb :18 -screen 0 ${SCREEN:-2200x1300}x24 > "$logs/xvfb.log" 2>&1 &
xp=$!
sleep 1.5
[ -n "${NETEM:-}" ] && tc qdisc add dev lo root netem $NETEM limit 20000
DISPLAY=:18 "$client" -geometry $size+0+0 -ReconnectOnError=0 -AlertOnFatalError=0 \
  -Log '*:stderr:30' "${viewer[@]}" 127.0.0.1::$port > "$logs/viewer.log" 2>&1 &
vp=$!
sleep 2

cpu() { awk '{print $14+$15}' /proc/$1/stat; }
net() { awk '/lo:/{print $10}' /proc/net/dev; }
sleep 1
s0=$(cpu $sp) v0=$(cpu $vp) n0=$(net) t0=$(date +%s.%N)
# The viewer leaves room for a title bar that isn't there
export OFFX=1 OFFY=20
HOLD=1 "$logs/glass" :17 :18 "$mode" "$secs" ${FPS:-60} > "$logs/glass.json" &
gp=$!
if [ -n "${LOGS:-}" ]; then
  sleep $((secs / 2 + 2))
  xwd -display :18 -root -silent > "$logs/moving.xwd"
fi
while [ ! -s "$logs/glass.json" ]; do sleep 0.2; done
out=$(cat "$logs/glass.json")
s1=$(cpu $sp) v1=$(cpu $vp) n1=$(net) t1=$(date +%s.%N)
if [ -n "${LOGS:-}" ]; then
  sleep "${SETTLE:-2}"
  convert "xwd:$logs/moving.xwd" "$logs/moving.png"
  import -display :17 -window root "$logs/server.png"
  xwd -display :18 -root -silent | convert xwd:- -crop ${size}+$OFFX+$OFFY +repage "$logs/viewer.png"
  compare -metric PSNR "$logs/server.png" "$logs/viewer.png" null: > "$logs/psnr.log" 2>&1
fi
python3 - "$out" $s0 $s1 $v0 $v1 $n0 $n1 $t0 $t1 "$secs" <<'EOF'
import json, sys
o = json.loads(sys.argv[1] or "{}")
s0, s1, v0, v1, n0, n1, t0, t1, secs = map(float, sys.argv[2:])
o["server_cpu"] = round((s1 - s0) / secs, 1)
o["viewer_cpu"] = round((v1 - v0) / secs, 1)
o["mbit"] = round((n1 - n0) * 8 / 1e6 / secs, 2)
print(json.dumps(o))
EOF
# The server goes first, so that both sides log their statistics
kill $sp 2>/dev/null
sleep 0.7
kill $gp $vp $xp 2>/dev/null
wait 2>/dev/null
[ -n "${NETEM:-}" ] && tc qdisc del dev lo root
true

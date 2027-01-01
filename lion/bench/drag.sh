#!/bin/bash
# Measures how evenly a window moves when it is dragged in the viewer.
#
#   drag.sh <build dir> <seconds> <mouse Hz> [server options] -- [viewer options]
#
# Needs xfwm4 and dbus-run-session.
set -u
build=$1 secs=$2 hz=$3
shift 3
server=() viewer=() side=server
for a in "$@"; do
  if [ "$a" = -- ]; then side=viewer
  elif [ $side = server ]; then server+=("$a"); else viewer+=("$a"); fi
done
here=$(cd "$(dirname "$0")" && pwd)
logs=${LOGS:-$(mktemp -d)}
mkdir -p "$logs/home"
xvnc=${XVNC:-$build/unix/xserver/hw/vnc/Xvnc}
client=${VIEWER:-$build/vncviewer/vncviewer}
drag=${DRAG:-$logs/drag}
[ -x "$drag" ] || gcc -O2 "$here/drag.c" -o "$drag" -lX11 -lXext -lXtst -lm -lpthread
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_STATE_HOME
export HOME=$logs/home

"$xvnc" :17 -geometry 1920x1080 -depth 24 -rfbport 5917 -localhost -SecurityTypes None \
  -Log '*:stderr:30' "${server[@]}" > "$logs/server.log" 2>&1 &
sp=$!
"$xvnc" :18 -geometry 2200x1300 -depth 24 -rfbport 5918 -localhost -SecurityTypes None \
  > /dev/null 2>&1 &
xp=$!
sleep 1.5
DISPLAY=:17 dbus-run-session xfwm4 --compositor=${COMPOSITOR:-off} > "$logs/wm.log" 2>&1 &
wp=$!
DISPLAY=:18 "$client" -geometry 1920x1080+0+0 -ReconnectOnError=0 -AlertOnFatalError=0 \
  -RemoteResize=0 -Log '*:stderr:30' "${viewer[@]}" 127.0.0.1::5917 > "$logs/viewer.log" 2>&1 &
vp=$!
sleep 2.5
# Other programs on the desktop
[ -n "${APPS:-}" ] && DISPLAY=:17 "$APPS"
"$drag" :17 :18 "$secs" "$hz" ${OFFX:-1} ${OFFY:-20}
kill $vp $sp $wp $xp 2>/dev/null
wait 2>/dev/null
true

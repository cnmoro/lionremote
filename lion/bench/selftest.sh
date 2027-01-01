#!/bin/bash
# Shares the desktop of this computer with a viewer on the same desktop, and
# checks that video went from one to the other. The viewer sees itself, so
# there is always something that moves. It doesn't play sound, as the server
# would hear that again. For macOS and Windows.
#
#   lion/bench/selftest.sh <server> <viewer> [server options]
#
# Leaves the logs and a picture in selftest/.
set -u
server=$1 viewer=$2
shift 2
port=5917
case "$(uname -s)" in
  Darwin) portopt=-rfbport ;;
  *) portopt=-PortNumber ;;
esac
mkdir -p selftest

"$server" -SecurityTypes None -localhost $portopt $port "$@" \
  -Log '*:stderr:30' > selftest/server.log 2>&1 &
sp=$!
sleep 5
"$viewer" -SecurityTypes None -Log '*:stderr:30' -geometry 900x600+50+50 \
  -ReconnectOnError=0 -AlertOnFatalError=0 -Audio=0 127.0.0.1::$port \
  > selftest/viewer.log 2>&1 &
vp=$!
sleep 15
case "$(uname -s)" in
  Darwin) screencapture -x selftest/screen.png ;;
  *) powershell -NoProfile -Command 'Add-Type -A System.Windows.Forms,System.Drawing
       $s = [Windows.Forms.SystemInformation]::VirtualScreen
       $b = New-Object Drawing.Bitmap $s.Width, $s.Height
       [Drawing.Graphics]::FromImage($b).CopyFromScreen($s.Location, [Drawing.Point]::Empty, $s.Size)
       $b.Save("selftest\screen.png")' ;;
esac
# Not every computer that runs this has a sound device
if [ "$(uname -s)" = Darwin ]; then
  here=$(dirname "$0")
  python3 "$here/sound.py" tone selftest/tone.wav 4
  (sleep 2; afplay selftest/tone.wav) &
  python3 "$here/sound.py" hear $port 8 > selftest/sound.log 2>&1 ||
    echo "The sound isn't right"
  cat selftest/sound.log
fi
kill $sp 2>/dev/null
sleep 2
kill $vp 2>/dev/null
sleep 1
head -100 selftest/server.log selftest/viewer.log
grep -q "Receiving .* video" selftest/viewer.log

#!/bin/bash
# Collects the programs and every DLL they need, in MSYS2.
#
#   lion/package/windows.sh <build dir> <engine dir> x64|arm64 <output dir>
set -euo pipefail

src=$(cd "$(dirname "$0")/../.." && pwd)
build=$1 engine=$2 arch=$3 out=$4
version=$(sed -n 's/^set(VERSION \(.*\))/\1/p' "$src/CMakeLists.txt")
name=LionRemote-$version-windows-$arch
stage=$out/$name

mkdir -p "$stage"
install -s "$build/vncviewer/vncviewer.exe" "$build/win/winvnc/winvnc4.exe" \
  "$build/win/vncconfig/vncconfig.exe" "$build/win/wm_hooks/wm_hooks.dll" \
  "$stage/"
cp "$engine/lioncore.dll" "$stage/"
[ ! -f "$engine/lioncore_avx2.dll" ] || cp "$engine/lioncore_avx2.dll" "$stage/"

# The virtual display, with its driver as it was signed
case $arch in
  x64) driver=x64
       sum=9238068c6288e05445381e7bfb111d71e1a554d44f5f9293d5156d181c83c066 ;;
  arm64) driver=ARM64
         sum=7cab01391c58219fd37d04d01114a1f9b55241c321b3b0b074ffbaa3868c2274 ;;
esac
driver=VirtualDisplayDriver-$driver.Driver.Only.zip
curl -fsSL --retry 5 -o "$out/$driver" "https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/26.12.3/$driver"
echo "$sum  $out/$driver" | sha256sum -c
install -s "$build/win/display/virtual-display-setup.exe" "$stage/"
unzip -qj "$out/$driver" '*MttVDD.*' -d "$stage/display"
rm "$out/$driver"
cp "$src/win/display/LICENCE-driver.txt" "$stage/display/LICENCE.txt"

# DLLs of DLLs are in the output of ldd as well
for file in "$stage"/*.exe; do
  ldd "$file" | awk -v p="$MSYSTEM_PREFIX/" 'index($3, p) == 1 { print $3 }'
done | sort -u | while read -r dll; do cp "$dll" "$stage/"; done

for mo in "$build"/po/*.mo; do
  lang=$(basename "$mo" .mo)
  mkdir -p "$stage/locale/$lang/LC_MESSAGES"
  cp "$mo" "$stage/locale/$lang/LC_MESSAGES/tigervnc.mo"
done
cp "$src/LICENCE.TXT" "$stage/"
(cd "$out" && zip -qr "$name.zip" "$name")
ls -l "$stage" | head -60
rm -rf "$stage"

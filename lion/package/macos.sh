#!/bin/bash
# Makes LionRemote.app, LionRemote Server.app and a disk image.
#
#   lion/package/macos.sh <build dir> <output dir>
set -euo pipefail

src=$(cd "$(dirname "$0")/../.." && pwd)
build=$1
out=$2
version=$(sed -n 's/^set(VERSION \(.*\))/\1/p' "$src/CMakeLists.txt")
stage=$out/dmg
mkdir -p "$stage"

app() { # <name> <bundle id> <program> <extra keys>
  local root="$stage/$1.app/Contents"
  mkdir -p "$root/MacOS" "$root/Resources" "$root/Frameworks"
  install -m 755 "$3" "$root/MacOS/"
  cp "$src/media/icons/lionremote.icns" "$root/Resources/lionremote.icns"
  cat > "$root/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>$1</string>
  <key>CFBundleDisplayName</key><string>$1</string>
  <key>CFBundleIdentifier</key><string>$2</string>
  <key>CFBundleExecutable</key><string>$(basename "$3")</string>
  <key>CFBundleIconFile</key><string>lionremote.icns</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  $4
</dict>
</plist>
EOF
}

app LionRemote io.github.cnmoro.lionremote "$build/vncviewer/vncviewer" \
  "<key>NSHighResolutionCapable</key><false/>"
app "LionRemote Server" io.github.cnmoro.lionremote.server \
  "$build/macos/macvncserver" "<key>LSUIElement</key><true/>"
install -m 755 "$build/macos/vncpasswd" \
  "$stage/LionRemote Server.app/Contents/MacOS/"

for mo in "$build"/po/*.mo; do
  [ -e "$mo" ] || continue
  lang=$(basename "$mo" .mo)
  dir="$stage/LionRemote.app/Contents/Resources/locale/$lang/LC_MESSAGES"
  mkdir -p "$dir"
  cp "$mo" "$dir/tigervnc.mo"
done

for bundle in "$stage"/*.app; do
  args=()
  for program in "$bundle"/Contents/MacOS/*; do args+=(-x "$program"); done
  dylibbundler -of -cd -b "${args[@]}" -d "$bundle/Contents/Frameworks" \
    -p @executable_path/../Frameworks >/dev/null
  # Without a certificate this at least gives macOS a stable identity
  codesign --force --deep -s - "$bundle"
done

cp "$src/LICENCE.TXT" "$stage/"
ln -s /Applications "$stage/Applications"

# Something else on the computer, like the indexer, can be in the way
for try in 1 2 3 4 5; do
  hdiutil create -ov -fs HFS+ -volname "LionRemote $version" \
    -srcfolder "$stage" "$out/LionRemote-$version-macos-arm64.dmg" && break
  [ $try -lt 5 ] || exit 1
  sleep 5
done
rm -rf "$stage"
ls -l "$out"

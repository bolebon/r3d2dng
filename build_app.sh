#!/bin/bash
# Builds "R3D to DNG.app" next to this script: the SwiftUI front end plus the r3d2dng tool inside it.
set -euo pipefail
cd "$(dirname "$0")"

APP="R3D to DNG.app"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

make r3d2dng

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"

swiftc -O -parse-as-library -swift-version 5 \
    -target "$(uname -m)-apple-macos13.0" \
    -o "$APP/Contents/MacOS/R3DtoDNG" app/R3DtoDNG.swift

cp r3d2dng "$APP/Contents/MacOS/r3d2dng"
cp app/Info.plist "$APP/Contents/Info.plist"

# App icon: draw once at 1024 px, then scale into an .icns.
swift app/make_icon.swift "$WORK/icon.png"
mkdir "$WORK/AppIcon.iconset"
for size in 16 32 128 256 512; do
    sips -z $size $size "$WORK/icon.png" --out "$WORK/AppIcon.iconset/icon_${size}x${size}.png" >/dev/null
    sips -z $((size * 2)) $((size * 2)) "$WORK/icon.png" --out "$WORK/AppIcon.iconset/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$WORK/AppIcon.iconset" -o "$APP/Contents/Resources/AppIcon.icns"

# Ad-hoc signature so macOS will run the bundle locally.
codesign --force --sign - "$APP/Contents/MacOS/r3d2dng"
codesign --force --sign - "$APP"

echo "Built $APP"

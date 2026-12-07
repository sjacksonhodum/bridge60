#!/bin/bash
# Builds the universal OBS plugin + Bridge60.app (menu bar app with the plugin embedded).
# Output: dist/Bridge60.app and dist/Bridge60-macOS.zip
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION=$(grep -E '^project\(bridge60 VERSION' CMakeLists.txt | sed -E 's/.*VERSION ([0-9.]+).*/\1/')

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -Wno-dev ${CMAKE_EXTRA:-} >/dev/null
cmake --build build -j"$(sysctl -n hw.ncpu)"

APP=dist/bridge60.app
rm -rf dist && mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
for arch in arm64 x86_64; do
  swiftc -O -parse-as-library -target "$arch-apple-macos13.0" -o "build/Bridge60-$arch" menubar/Bridge60App.swift
done
lipo -create build/Bridge60-arm64 build/Bridge60-x86_64 -output "$APP/Contents/MacOS/Bridge60"
cp -R build/bridge60.plugin "$APP/Contents/Resources/"
cp menubar/AppIcon.icns menubar/Resources/* "$APP/Contents/Resources/"
sed "s/@VERSION@/$VERSION/g" menubar/Info.plist > "$APP/Contents/Info.plist"
codesign --force --deep --sign - "$APP"
(cd dist && ditto -c -k --keepParent bridge60.app "bridge60-$VERSION-macOS.zip")
echo "Built $APP (v$VERSION)"

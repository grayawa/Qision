#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: builds "Pision Test" for visionOS (guest/vision/test-app) as an app from outside comes: for arm64, without a signature,
# packed. build/test-app/PisionTest-VERSION.ipa, and PisionTest-next.ipa, the same with the next version, to try an update.
# The Android app does not carry it. Needs the visionOS SDK and Xcode's Metal toolchain.
#   scripts/build-test-app.sh          the app
#   scripts/build-test-app.sh test     only the test of what the page for hand tracking works out, on this Mac
set -eu
cd "$(dirname "$0")/.."
S=guest/vision/test-app
O=build/test-app
A=$O/Payload/PisionTest.app
if [ "${1:-}" = test ]; then
  mkdir -p build/host
  swiftc -swift-version 5 -O "$S/Hands.swift" tests/host/testapphands/main.swift -o build/host/testapphands
  exec build/host/testapphands
fi
rm -rf "$O"
mkdir -p "$A" "$O/Assets.xcassets/AppIcon.solidimagestack"
# The icon, as in build-vision-apps.sh, from smaller pictures: for each layer actool adds a map of the distances to its edges,
# which hardly packs. With 1024 pixels they alone are 2 MB.
icon=$O/Assets.xcassets/AppIcon.solidimagestack
info='"info":{"author":"xcode","version":1}'
echo "{$info}" > "$O/Assets.xcassets/Contents.json"
echo "{$info,\"layers\":[{\"filename\":\"Front.solidimagestacklayer\"},{\"filename\":\"Back.solidimagestacklayer\"}]}" > "$icon/Contents.json"
for layer in Front Back; do
  image=$icon/$layer.solidimagestacklayer/Content.imageset
  mkdir -p "$image"
  echo "{$info}" > "$icon/$layer.solidimagestacklayer/Contents.json"
  echo "{$info,\"images\":[{\"idiom\":\"vision\",\"scale\":\"2x\",\"filename\":\"$layer.png\"}]}" > "$image/Contents.json"
  sips -s format png "$S/icon/$layer.svg" --out "$image/$layer.png" > /dev/null
done
xcrun actool "$O/Assets.xcassets" --compile "$A" --platform xros --minimum-deployment-target 2.0 --target-device vision \
  --optimization space --app-icon AppIcon --output-partial-info-plist "$O/icon.plist" > "$O/actool.log" || { cat "$O/actool.log" >&2; exit 1; }
[ -s "$A/Assets.car" ] || { cat "$O/actool.log" >&2; exit 1; }
xcrun --sdk xros metal -mtargetos=xros2.0 -o "$A/default.metallib" "$S/Shaders.metal"
xcrun --sdk xros swiftc -target arm64-apple-xros2.0 -swift-version 5 -parse-as-library -Osize -wmo -module-name PisionTest \
  "$S"/*.swift -o "$A/PisionTest"
xcrun strip -x "$A/PisionTest"
codesign --remove-signature "$A/PisionTest"  # the installer signs it, as any app without one
for l in en zh-Hans; do
  mkdir "$A/$l.lproj"
  for f in Localizable InfoPlist; do plutil -convert binary1 -o "$A/$l.lproj/$f.strings" "$S/$l.lproj/$f.strings"; done
done
cp "$S/Info.plist" "$A/Info.plist"
/usr/libexec/PlistBuddy -c "Merge $O/icon.plist" "$A/Info.plist"
plutil -convert binary1 "$A/Info.plist"
version=$(plutil -extract CFBundleShortVersionString raw "$A/Info.plist")
(cd "$O" && zip -qrX "PisionTest-$version.ipa" Payload)
next=$(($(plutil -extract CFBundleVersion raw "$A/Info.plist") + 1))
plutil -replace CFBundleShortVersionString -string "${version%.*}.$((${version##*.} + 1))" "$A/Info.plist"
plutil -replace CFBundleVersion -string "$next" "$A/Info.plist"
(cd "$O" && zip -qrX PisionTest-next.ipa Payload)
ls -l "$O"/*.ipa "$A" | cat

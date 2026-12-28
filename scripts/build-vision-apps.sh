#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: builds "Pision Apps", the entry on visionOS's Home View (guest/vision/apps), packed as an app from outside is:
# build/guest-apps-xros/PisionApps.ipa. build-apk.sh packs it, and Pision has its installer in visionOS add it once
# (VisionApps.java). `version` beside it names the sources: only a change of them is an update. Needs the visionOS SDK.
set -eu
cd "$(dirname "$0")/.."
S=guest/vision/apps
O=build/guest-apps-xros
A=$O/Payload/PisionApps.app
rm -rf "$O"
mkdir -p "$A" "$O/Assets.xcassets/AppIcon.solidimagestack"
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
  --app-icon AppIcon --output-partial-info-plist "$O/icon.plist" > "$O/actool.log" || { cat "$O/actool.log" >&2; exit 1; }
[ -s "$A/Assets.car" ] || { cat "$O/actool.log" >&2; exit 1; }
xcrun --sdk xros swiftc -target arm64-apple-xros2.0 -swift-version 5 -parse-as-library -O -module-name PisionApps \
  "$S/PisionApps.swift" -o "$A/PisionApps"
codesign --remove-signature "$A/PisionApps"  # the installer signs it, as any app without one
cp "$S/Info.plist" "$A/Info.plist"
/usr/libexec/PlistBuddy -c "Merge $O/icon.plist" "$A/Info.plist"
plutil -convert binary1 "$A/Info.plist"
for l in en zh-Hans; do
  mkdir "$A/$l.lproj"
  for f in Localizable InfoPlist; do plutil -convert binary1 -o "$A/$l.lproj/$f.strings" "$S/$l.lproj/$f.strings"; done
done
(cd "$O" && zip -qrX PisionApps.ipa Payload)
find "$S" scripts/build-vision-apps.sh -type f ! -name '.*' | LC_ALL=C sort | xargs cat | shasum -a 256 | cut -c1-16 > "$O/version"
ls -l "$O/PisionApps.ipa" "$A" | cat
cat "$O/version"

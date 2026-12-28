#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: builds the ARKit test app for visionOS (guest/vision/tracking-test) into build/tracking-test/TrackingTest.app.
# It is for tests: the Android app does not carry it. docs/vision/tracking.md says how to install it.
#   scripts/build-tracking-test.sh          the app (needs the visionOS SDK)
#   scripts/build-tracking-test.sh test     only the tests of what it measures with, on this computer
set -e
cd "$(dirname "$0")/.."
S=guest/vision/tracking-test
O=build/tracking-test
mkdir -p "$O" build/host
FLAGS="-Wall -Wextra -Wno-format-security"
if [ "$1" = test ]; then
  ${CC:-cc} -O1 $FLAGS -fsanitize=address,undefined -o build/host/trackingtest tests/host/trackingtest.c -lm
  build/host/trackingtest
  if command -v swiftc >/dev/null; then
    swiftc -swift-version 5 -O -import-objc-header "$S/Bridge.h" "$S/Meter.swift" tests/host/trackingmeter/main.swift -o build/host/trackingmeter
    build/host/trackingmeter
  fi
  ${CC:-cc} -O2 $FLAGS -o build/host/made-up-tracking tools/made-up-tracking.c -lm
  exit
fi
rm -rf "$O/TrackingTest.app"
mkdir -p "$O/TrackingTest.app"
xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 -O1 $FLAGS -c "$S/refusals.c" -o "$O/refusals.o"
xcrun --sdk xros swiftc -target arm64e-apple-xros27.0 -swift-version 5 -O -module-name TrackingTest \
  -import-objc-header "$S/Bridge.h" "$S/main.swift" "$S/TrackingTest.swift" "$S/Meter.swift" "$O/refusals.o" \
  -framework IOKit -o "$O/TrackingTest.app/TrackingTest"
plutil -convert binary1 -o "$O/TrackingTest.app/Info.plist" "$S/Info.plist"
codesign -f -s - --entitlements "$S/app.entitlements" "$O/TrackingTest.app" 2>/dev/null
# The same program without any entitlement, to be tried where no app is.
cp "$O/TrackingTest.app/TrackingTest" "$O/tracking-refusals"
codesign -f -s - "$O/tracking-refusals" 2>/dev/null
# What puts the app into the root.
xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 -O1 -fobjc-arc $FLAGS -framework Foundation "$S/install.m" -o "$O/vision-install"
codesign -f -s - --entitlements "$S/install.entitlements" "$O/vision-install" 2>/dev/null
# Programs that ask for the head as visionOS's compositor does, and for the world as an app does, where no app can run.
for p in predictor world; do
  xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 -O2 -fobjc-arc $FLAGS -Wno-unused-parameter -framework Foundation \
    -framework ARKit "$S/$p.m" -o "$O/$p"
  codesign -f -s - --entitlements "$S/$p.entitlements" "$O/$p" 2>/dev/null
done
# A missed prediction in RealitySimulation. No entitlements or services needed.
xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 -O2 -fobjc-arc $FLAGS -framework Foundation "$S/pose-miss.m" -o "$O/pose-miss"
codesign -f -s - "$O/pose-miss"
# And one that makes and lets go of natural input's readers, and asks for the hands as those do.
xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 -O2 -fobjc-arc $FLAGS -framework Foundation "$S/readers.m" -o "$O/readers"
codesign -f -s - --entitlements guest/arkit/probe-hands.entitlements "$O/readers" 2>/dev/null
# ARKit wants to know which bundle an anchor belongs to.
rm -rf "$O/World.app"
mkdir "$O/World.app"
mv "$O/world" "$O/World.app/world"
plutil -create binary1 "$O/World.app/Info.plist"
for pair in CFBundleExecutable=world CFBundleIdentifier=dev.pision.world-test CFBundleName=World CFBundlePackageType=APPL; do
  plutil -insert "${pair%%=*}" -string "${pair#*=}" "$O/World.app/Info.plist"
done
codesign -f -s - --entitlements "$S/world.entitlements" "$O/World.app" 2>/dev/null
ls -l "$O"

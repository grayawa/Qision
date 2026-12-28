#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The probe for arkitd (guest/arkit/probe.m): build-arkit-probe.sh [seconds of each part, 10]
# and beside it worn-watch, gaze-watch and hands-watch (guest/arkit/probe-worn.m, probe-gaze.m, probe-hands.m), clients of
# the gaze and the hands service, and hands-raw (probe-hands-raw.m), one that goes past ARKit's own "no", without
# entitlements and with the same as hands-watch (hands-raw-claims). And gaze-judge (probe-judge.m), which asks visionOS whether
# the eyes of our samples rest.
# Tests' tools: no build and no app takes them along.

set -eu
cd "$(dirname "$0")/.."
O=build/guest-arkit
mkdir -p "$O"
T=$(mktemp -d "$O/.build.XXXXXX")
trap 'rm -rf "$T"' EXIT
B=$T/PisionProbe.bundle
mkdir "$B"
# arkitd has ARKitDaemon and Polaris loaded; the SDK has neither, so their names are looked up when it is loaded.
xcrun -sdk xros clang -target arm64e-apple-xros27.0 -O1 -Wall -Wno-unused-parameter -fobjc-arc -bundle -framework Foundation -framework IOKit \
  -undefined dynamic_lookup guest/arkit/probe.m guest/arkit/algorithm.m guest/arkit/tracking.m -o "$B/PisionProbe"
cp guest/arkit/probe-Info.plist "$B/Info.plist"
plutil -replace PisionProbeSeconds -integer "${1:-10}" "$B/Info.plist"
codesign -f -s - "$B/PisionProbe"
rm -rf "$O/PisionProbe.bundle"
mv "$B" "$O/"
for each in worn gaze hands; do
  xcrun -sdk xros clang -target arm64e-apple-xros27.0 -O1 -Wall -fobjc-arc -framework Foundation -framework ARKit \
    "guest/arkit/probe-$each.m" -o "$O/$each-watch"
  claims=$each
  [ $each = gaze ] && claims=worn  # the same service
  codesign -f -s - --entitlements "guest/arkit/probe-$claims.entitlements" "$O/$each-watch"
done
# Needs no arkitd and no headset: scripts/run.sh /usr/local/bin/gaze-judge
xcrun -sdk xros clang -target arm64e-apple-xros27.0 -O1 -Wall -fobjc-arc -framework Foundation -framework ARKit \
  -undefined dynamic_lookup guest/arkit/probe-judge.m -o "$O/gaze-judge"
codesign -f -s - "$O/gaze-judge"
for each in "" -claims; do
  xcrun -sdk xros clang -target arm64e-apple-xros27.0 -O1 -Wall -fobjc-arc -framework Foundation guest/arkit/probe-hands-raw.m \
    -o "$O/hands-raw$each"
done
codesign -f -s - -i dev.pision.hands-raw "$O/hands-raw"
codesign -f -s - -i dev.pision.hands-raw-claims --entitlements guest/arkit/probe-hands.entitlements "$O/hands-raw-claims"

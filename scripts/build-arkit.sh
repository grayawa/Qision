#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the bundle of our own algorithms for visionOS's arkitd (guest/arkit) into build/guest-arkit/PisionARKit.bundle,
# as it goes into the root's /System/Library/ARKit/Bundles. scripts/build-apk.sh packs it when it is there.
set -eu
cd "$(dirname "$0")/.."
O=build/guest-arkit
mkdir -p "$O"
T=$(mktemp -d "$O/.build.XXXXXX")
trap 'rm -rf "$T"' EXIT
B=$T/PisionARKit.bundle
mkdir "$B"
# arkitd has ARKitDaemon and Polaris loaded; the SDK has neither, so their names are looked up when it is loaded.
xcrun -sdk xros clang -target arm64e-apple-xros27.0 -O1 -Wall -Wno-unused-parameter -fobjc-arc -bundle \
  -framework Foundation -framework IOKit -undefined dynamic_lookup \
  $(ls guest/arkit/*.m | grep -v /probe) -o "$B/PisionARKit"
cp guest/arkit/PisionARKit-Info.plist "$B/Info.plist"
codesign -f -s - "$B/PisionARKit"
rm -rf "$O/PisionARKit.bundle"
mv "$B" "$O/"

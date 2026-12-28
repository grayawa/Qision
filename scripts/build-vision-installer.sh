#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Pision: builds the app installer for visionOS (guest/vision/installer) into build/guest-installer-xros/pision-installd.
#
#   scripts/build-vision-installer.sh          the daemon (needs the visionOS SDK); build-apk.sh packs it
#   scripts/build-vision-installer.sh stop     one for tests, pision-installd-stop: it ends itself at the point whose number is
#                                              in /private/var/idroid/install-stop. Never packed
#   scripts/build-vision-installer.sh test     only the tests of its checks and of its unpacking, on this Mac
set -eu
cd "$(dirname "$0")/.."
S=guest/vision/installer
O=build/guest-installer-xros
mkdir -p "$O"
if [ "${1:-}" = test ]; then
  xcrun --sdk macosx clang -g -O1 -fsanitize=address,undefined -fobjc-arc -Wall -Wextra -Wno-unused-function \
    -framework Foundation -larchive tests/host/VisionInstallTest.m -o "$O/test"
  exec "$O/test"
fi
name=pision-installd
stop=
[ "${1:-}" != stop ] || { name=pision-installd-stop; stop=-DSTOP_FOR_TESTS; }
xcrun --sdk xros clang -target arm64e-apple-xros27.0 -O1 -fobjc-arc -Wall -Wextra -Wno-unused-function $stop \
  -framework Foundation -larchive "$S/pision-installd.m" -o "$O/$name.new"
codesign -f -s - --entitlements "$S/entitlements.plist" "$O/$name.new"
mv -f "$O/$name.new" "$O/$name"

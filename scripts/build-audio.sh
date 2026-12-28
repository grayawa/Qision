#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the guest audio driver (guest/audio: a CoreAudio server plug-in, arm64e) into
# build/guest-audio/iDroidAudio.driver (iOS SDK) and build/guest-audio-mac/iDroidAudio.driver
# (macOS SDK, Contents/MacOS bundle layout), and build/guest-audio-xros/iDroidAudio.driver
# (xros SDK, for Pision's visionOS root), as they go into the root's /Library/Audio/Plug-Ins/HAL.
set -e
cd "$(dirname "$0")/.."
O=build/guest-audio/iDroidAudio.driver
rm -rf "$O" && mkdir -p "$O"
# The four-to-two downmix's test, on this machine, before anything is built with it.
cc -O1 -Wall -o build/guest-audio/downmix_test guest/audio/downmix_test.c -lm
build/guest-audio/downmix_test >/dev/null || { build/guest-audio/downmix_test; exit 1; }
# visionOS's limiter's (Pision), the same way.
cc -O1 -Wall -o build/guest-audio/limiter_test guest/audio/limiter_test.c -lm
build/guest-audio/limiter_test >/dev/null || { build/guest-audio/limiter_test; exit 1; }
# Xcode 26 ships the HAL declarations only in the Mac SDK. Make just the
# missing CoreAudio headers available after the iOS headers. All frameworks,
# target macros and the linker still use the iPhoneOS SDK.
IOS_HEADERS=$(xcrun --sdk iphoneos --show-sdk-path)/System/Library/Frameworks/CoreAudio.framework/Headers
set --
if [ ! -f "$IOS_HEADERS/AudioServerPlugIn.h" ]; then
  MAC_HEADERS=$(xcrun --sdk macosx --show-sdk-path)/System/Library/Frameworks/CoreAudio.framework/Headers
  EXTRA=build/guest-audio/hal-headers
  mkdir -p "$EXTRA/CoreAudio"
  for h in AudioServerPlugIn.h AudioHardwareBase.h; do
    ln -sf "$MAC_HEADERS/$h" "$EXTRA/CoreAudio/$h"
  done
  set -- -idirafter "$EXTRA"
fi
xcrun -sdk iphoneos clang "$@" -arch arm64e -miphoneos-version-min=27.0 -O1 -g -Wall -Wno-unused-parameter -bundle \
  -framework CoreFoundation -framework CoreAudio -lobjc guest/audio/idroid_audio.c -o "$O/iDroidAudio"
rm -rf "$O/iDroidAudio.dSYM"
# dyld loads nothing unsigned; any signature does (ad hoc, in the binary).
codesign -f -s - "$O/iDroidAudio" 2>/dev/null
cp guest/audio/Info.plist "$O/Info.plist"
ls -l "$O"

# visionOS's (Pision): the same source, built against the xros SDK, so the binary says
# platform VISIONOS as the firmware's own HAL plug-ins do (VirtualAudio.plugin), and its plist
# names the XROS platform. Flat, like the iPhone's; the xros SDK has the HAL headers itself.
X=build/guest-audio-xros/iDroidAudio.driver
rm -rf "$X" && mkdir -p "$X"
xcrun -sdk xros clang -target arm64e-apple-xros27.0 -O1 -g -Wall -Wno-unused-parameter -bundle \
  -framework CoreFoundation -framework CoreAudio -lobjc guest/audio/idroid_audio.c -o "$X/iDroidAudio"
rm -rf "$X/iDroidAudio.dSYM"
codesign -f -s - "$X/iDroidAudio" 2>/dev/null
sed -e 's/<string>iPhoneOS<\/string>/<string>XROS<\/string>/' guest/audio/Info.plist > "$X/Info.plist"
ls -l "$X"

M=build/guest-audio-mac/iDroidAudio.driver
rm -rf "$M" && mkdir -p "$M/Contents/MacOS"
xcrun -sdk macosx clang -arch arm64e -mmacosx-version-min=15.0 -O1 -g -Wall -Wno-unused-parameter -bundle \
  -framework CoreFoundation -framework CoreAudio guest/audio/idroid_audio.c -o "$M/Contents/MacOS/iDroidAudio"
rm -rf "$M/Contents/MacOS/iDroidAudio.dSYM"
codesign -f -s - "$M/Contents/MacOS/iDroidAudio" 2>/dev/null
cp guest/audio/Info-mac.plist "$M/Contents/Info.plist"
ls -l "$M/Contents/MacOS"

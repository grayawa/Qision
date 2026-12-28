#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: tests guest/vision/hand_rig.h (from PICO's hands to ARKit's) and guest/arkit/gaze_ray.h (the gaze) with made-up
# tracking.
#   scripts/test-hand-rig.sh         here, on a computer, against a made-up rig
#   scripts/test-hand-rig.sh guest   only builds build/guest/handrigtest, which asks Apple's own rig, and
#                                    build/guest/handstatetest, which asks Apple's predictor of guest/arkit/hands_state.h:
#                                    run them in a visionOS root under ikernel (needs the visionOS SDK)
set -e
cd "$(dirname "$0")/.."
FLAGS="-O1 -Wall -Wextra -Wno-format-security"
if [ "$1" = guest ]; then
  mkdir -p build/guest
  for test in handrigtest handstatetest; do
    xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 $FLAGS -o build/guest/$test tests/host/$test.c
    codesign -f -s - build/guest/$test
  done
  exit
fi
mkdir -p build/host
for test in gazeraytest handrigtest; do
  ${CC:-cc} $FLAGS -fsanitize=address,undefined -o build/host/$test tests/host/$test.c -lm
  build/host/$test
done

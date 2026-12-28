#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: no sample of the hands may be read twice in arkitd (tests/host/HandTimesTest.m). Runs on a Mac, needs no firmware.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/host
# What hands.m wants of ARKit is not called here: bound when it is called, so never.
xcrun --sdk macosx clang -O1 -Wall -Wno-unused-parameter -Wno-incomplete-implementation -fobjc-arc -framework Foundation \
  -Wl,-undefined,dynamic_lookup -Wl,-no_fixup_chains \
  -o build/host/HandTimesTest tests/host/HandTimesTest.m guest/arkit/algorithm.m guest/arkit/hands.m
build/host/HandTimesTest

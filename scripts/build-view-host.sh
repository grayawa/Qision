#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: builds the view service test (guest/vision/view-host) into build/view-host/vision-install: a program that asks a
# view service (the document picker's by default) for its view controller as an app's UIKit does. It is for tests: the
# Android app does not carry it. Needs the visionOS SDK. scripts/vision-view-service.sh and scripts/test-view-service.sh
# run it.
set -e
cd "$(dirname "$0")/.."
S=guest/vision/view-host
O=build/view-host
mkdir -p "$O"
xcrun --sdk xros clang -arch arm64e -mtargetos=xros27.0 -O1 -fobjc-arc -Wall -Wextra -framework Foundation -framework UIKit \
  "$S/viewhost.m" -o "$O/vision-install"
codesign -f -s - --entitlements "$S/viewhost.entitlements" "$O/vision-install" 2>/dev/null
ls -l "$O/vision-install"

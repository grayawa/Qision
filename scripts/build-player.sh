#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the player of looks and pinches (tools/panel-play.c) for Android arm64: build/android/panel-play. tools/panel.py does it by itself.
set -e
cd "$(dirname "$0")/.."
SDK="${ANDROID_HOME:-$HOME/dev/env/android-sdk}"
[ -d "$SDK" ] || SDK="$HOME/Library/Android/sdk"
NDK="${ANDROID_NDK:-$SDK/ndk/29.0.14206865}"
[ -d "$NDK" ] || { echo "no NDK: set ANDROID_NDK" >&2; exit 1; }
mkdir -p build/android
"$NDK/toolchains/llvm/prebuilt/$(ls "$NDK/toolchains/llvm/prebuilt" | head -1)/bin/aarch64-linux-android29-clang" \
  -O2 -Wall -Wextra -fPIE -pie -s -o build/android/panel-play tools/panel-play.c

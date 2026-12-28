#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the memory probe (memprobe.cpp) into build/memprobe/memprobe.apk: a package of its
# own, dev.pision.memprobe, with no window, so that the probe runs as an app's own process
# does (run-as and adb shell have other rights) and the installed Pision is not touched.
#
#   spikes/memprobe/build.sh            the APK
#   spikes/memprobe/build.sh run [WHAT] install, run once, print the result, uninstall
#   spikes/memprobe/build.sh dry        only the shaders' tables, for a build on Linux:
#     g++ -std=c++17 -O2 -Ibuild/memprobe -I$NDK_SYSROOT/usr/include spikes/memprobe/memprobe.cpp -lvulkan
#
# WHAT is "all" or some of cpu,stride,types,buffer,image,place,draw,alloc,thp (a section that ends the
# process can be left out of a second run; what was written up to there is kept in the
# package's files/memprobe.txt and in logcat under "memprobe").
set -e
cd "$(dirname "$0")/../.."
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
NDK="${ANDROID_NDK:-$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -1)}"
[ -d "$NDK" ] || { echo "memprobe: no Android NDK (ANDROID_NDK)" >&2; exit 1; }
O=build/memprobe
S=spikes/memprobe
PACKAGE=dev.pision.memprobe

if [ "$1" = run ]; then
  [ -f "$O/memprobe.apk" ] || { echo "memprobe: build it first" >&2; exit 1; }
  adb install -r "$O/memprobe.apk"
  # The uninstall also when the run is interrupted: nothing of the probe stays on the device.
  trap 'adb uninstall "$PACKAGE" >/dev/null 2>&1 || true' EXIT
  adb shell am instrument -w -r -e what "${2:-all}" "$PACKAGE/.Run" > "$O/instrument.txt" 2>&1 || true
  adb shell run-as "$PACKAGE" cat files/memprobe.txt > "$O/result.txt" 2>/dev/null || true
  cat "$O/result.txt"
  grep -E 'INSTRUMENTATION_(CODE|FAILED|ABORTED|RESULT: shortMsg)|crashed' "$O/instrument.txt" || true
  exit 0
fi

GLSLC="$(ls "$NDK"/shader-tools/*/glslc 2>/dev/null | head -1)"
[ -x "$GLSLC" ] || { echo "memprobe: no glslc in the NDK" >&2; exit 1; }
rm -rf "$O" && mkdir -p "$O/classes" "$O/dex" "$O/lib/arm64-v8a"
"$GLSLC" -mfmt=c -o "$O/full.vert.inc" "$S/full.vert"
"$GLSLC" -mfmt=c -o "$O/tex.frag.inc" "$S/tex.frag"
[ "$1" = dry ] && exit 0

JAR="$SDK/platforms/android-37.0/android.jar"
[ -f "$JAR" ] || JAR="$SDK/platforms/android-37/android.jar"
[ -f "$JAR" ] || { echo "memprobe: install Android SDK Platform 37" >&2; exit 1; }
BT="$SDK/build-tools/$(ls "$SDK/build-tools" | sort -V | tail -1)"
CXX="$(ls "$NDK"/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android29-clang++ | head -1)"
"$CXX" -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -fno-exceptions -fno-rtti -fvisibility=hidden -shared -static-libstdc++ \
  -I"$O" "$S/memprobe.cpp" -lvulkan -landroid -llog -o "$O/lib/arm64-v8a/libmemprobe.so"
javac --release 8 -Xlint:-options -cp "$JAR" -d "$O/classes" "$S/Run.java"
"$BT/d8" --lib "$JAR" --min-api 29 --output "$O/dex" $(find "$O/classes" -name '*.class')
"$BT/aapt2" link --debug-mode -o "$O/base.apk" -I "$JAR" --manifest "$S/AndroidManifest.xml" \
  --version-code 1 --version-name "$(git rev-parse --short HEAD 2>/dev/null || echo 0)"
(cd "$O/dex" && zip -q ../base.apk classes.dex)
(cd "$O" && zip -q base.apk lib/arm64-v8a/libmemprobe.so)
"$BT/zipalign" -f 4 "$O/base.apk" "$O/aligned.apk"
# Any key will do: the package is installed for one run and removed.
KEY="${MEMPROBE_KEYSTORE:-$O/probe.keystore}"
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass android -keypass android -alias probe \
  -keyalg RSA -keysize 2048 -validity 30 -dname CN=memprobe >/dev/null 2>&1
"$BT/apksigner" sign --ks "$KEY" --ks-pass pass:android --key-pass pass:android --out "$O/memprobe.apk" "$O/aligned.apk"
echo "memprobe: $O/memprobe.apk"

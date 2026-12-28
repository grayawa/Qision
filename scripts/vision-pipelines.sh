#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: writes the list of the GPU pipelines visionOS makes, by which a new install makes them
# before its first start (tools/fwprep/pipelines.go, PipelinesAhead.java). From a run on the
# headset, with the package installed and visionOS set up:
#   scripts/vision-pipelines.sh begin        ends visionOS and sets aside what gpu-host kept so far
#   (start visionOS in each mode to be covered, and open what should be quick the first time)
#   scripts/vision-pipelines.sh end [FILE]   ends visionOS, writes the list (gpu/pipelines/vision.txt)
#                                            and puts back what was set aside
# The list has names, formats, constant values and checksums. The shader libraries stay on the
# headset: fwprep looks for them there, in the root. It belongs to one firmware and one set of
# GPU sources: make it anew when either changes; an entry that no longer fits is skipped.
# ANDROID_SERIAL names the headset, IDROID_APP_ID the package.
set -eu
cd "$(dirname "$0")/.."
PKG=${IDROID_APP_ID:-dev.pision.panel}
app() { adb shell "run-as $PKG sh -c 'cd files/vision/gpu && $1'"; }
there() { [ "$(app "[ -d $1 ] && echo yes || echo no" | tr -d '\r')" = yes ]; }
case "${1:-}" in
begin)
  adb shell am force-stop "$PKG"
  if there precompile.aside; then
    echo "vision-pipelines.sh: a run has begun already: end it first" >&2
    exit 1
  fi
  app "mkdir -p precompile && mv precompile precompile.aside && mkdir precompile"
  echo "now start visionOS and use it, then: $0 end"
  ;;
end)
  list=${2:-gpu/pipelines/vision.txt}
  adb shell am force-stop "$PKG"
  if ! there precompile.aside; then
    echo "vision-pipelines.sh: no run has begun" >&2
    exit 1
  fi
  libs=$(adb shell pm path "$PKG" | tr -d '\r' | sed -n 's/^package:\(.*\)\/base.apk$/\1\/lib\/arm64/p')
  app "$libs/libfwprep.so pipelines -root ../root -export precompile -list pipelines.new"
  mkdir -p "$(dirname "$list")"
  adb exec-out "run-as $PKG cat files/vision/gpu/pipelines.new" > "$list.new"
  head -1 "$list.new" | grep -q '^pipelines 1$' || { echo "vision-pipelines.sh: no list came" >&2; exit 1; }
  mv "$list.new" "$list"
  app "rm -rf precompile pipelines.new && mv precompile.aside precompile"
  echo "$list: $(grep -c '^pipeline ' "$list") pipelines of $(grep -c '^library ' "$list") libraries"
  ;;
*) sed -n 's/^#   //p' "$0" >&2; exit 2 ;;
esac

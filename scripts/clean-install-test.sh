#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: a stranger's first start, on a headset that has Pision already (docs/vision/development.md). The package for
# others is installed as it will be published, but for its name; the wearer does the rest in the headset.
#   scripts/clean-install-test.sh build    the package and its parts; needs PISION_KEYSTORE and what goes with it (build-apk.sh)
#   scripts/clean-install-test.sh begin    looks at the headset, takes the child-process setting back, installs
#   scripts/clean-install-test.sh logs     Android's log into build/clean-install, until Ctrl-C
#   scripts/clean-install-test.sh look     the time, the free space and what runs, now
#   scripts/clean-install-test.sh end      removes the package with its visionOS, gives the setting its former value
# ANDROID_SERIAL says which headset. "begin" and "end" are for whoever has the headset to themselves.
# It reads of the other package and never writes: what is installed, since when, and whether it runs.
set -euo pipefail
cd "$(dirname "$0")/.."
ID=$(cat app/release-id)
OWNERS=dev.pision.panel
SETTING=settings_enable_monitor_phantom_procs
APK=build/apk-release/pision.apk
OUT=build/clean-install
NEED_GB=45  # the guide asks for 40

die() { echo "clean-install-test.sh: $*" >&2; exit 1; }
ash() { adb shell "$@" < /dev/null | tr -d '\r'; }
note() { echo "$(date '+%F %T') $*" | tee -a "$OUT/notes.txt"; }
installed() { ash pm list packages "$1" | grep -x "package:$1" > /dev/null; }
free_gb() { ash df -k /data | awk 'END { print int($4 / 1048576) }'; }
setting() { ash settings get global $SETTING; }
# Where the switch in Android's developer options puts it (Setup.phantom reads both).
switch() { ash getprop persist.sys.fflag.override.$SETTING; }
# What must be the same afterwards.
owners() { ash dumpsys package $OWNERS | grep -E 'versionCode=|firstInstallTime=|lastUpdateTime=' | sed 's/^ *//' || true; }
# The processes of a package's user, by name; visionOS's have names of their own.
running() {
  local uid
  uid=$(ash pm list packages -U "$1" | sed -n "s/^package:$1 uid:\([0-9]*\).*/\1/p")
  [ -n "$uid" ] || return 0
  ash ps -A -o UID=,NAME= | awk -v uid="$uid" '$1 == uid { print $2 }'
}
connected() {
  : "${ANDROID_SERIAL:?name the headset}"
  [ "$(adb get-state 2>/dev/null)" = device ] || die "no answer from the headset"
}

case "${1:-}" in
build)
  [ -n "${PISION_KEYSTORE:-}" ] || die "PISION_KEYSTORE is not set: Android installs no unsigned package"
  export PISION_RELEASE=1 PISION_LABEL="Pision Clean"
  scripts/check-release.sh before  # says what is missing: scripts/build.sh and build-gpu.sh, with PISION_RELEASE=1
  scripts/build-apk.sh
  ;;
begin)
  connected
  [ -s "$APK" ] || die "no $APK: first \"build\""
  [ ! -e "$OUT/setting" ] || die "a test has begun already: first \"end\""
  ! installed $ID || die "$ID is on the headset already: \"end\" would delete its visionOS"
  others=$(running $OWNERS | grep -vx "$OWNERS" || true)
  [ -z "$others" ] || die "visionOS of $OWNERS runs ($(echo "$others" | wc -l | tr -d ' ') processes): shut it down in visionOS first"
  free=$(free_gb)
  [ "$free" -ge $NEED_GB ] || die "$free GB free, $NEED_GB are needed"
  [ "$(switch)" != false ] || die "the developer options lift the limit: turn their switch on again, or the guide leaves its page out"
  mkdir -p "$OUT"
  owners > "$OUT/owners"
  was=$(setting)
  [ -n "$was" ] || die "the headset does not say what $SETTING is"
  echo "$was" > "$OUT/setting"  # from here on "end" puts it back
  note "begin: $(ash getprop ro.product.model), PICO OS $(ash getprop ro.build.display.id), $free GB free, $SETTING was $was"
  ash settings delete global $SETTING > /dev/null
  [ "$(setting)" = null ] || die "$SETTING is still $(setting); \"end\" puts it back"
  adb install "$APK" < /dev/null || die "not installed; \"end\" puts the setting back"
  note "installed: $(ash dumpsys package $ID | sed -n 's/^ *versionName=//p' | head -1)"
  echo "Until \"end\", nobody opens $OWNERS: Android would end its visionOS."
  ;;
logs)
  connected
  mkdir -p "$OUT"
  adb logcat -v threadtime -T 1 < /dev/null | tee -a "$OUT/logcat.txt" | grep --line-buffered -E "PisionXR|PhantomProcess|$ID"
  ;;
look)
  connected
  mkdir -p "$OUT"
  note "look: $(free_gb) GB free, $(running $ID | wc -l | tr -d ' ') processes of $ID, $SETTING is $(setting), the developer options' switch '$(switch)'"
  ;;
end)
  connected
  [ -s "$OUT/setting" ] || die "no test has begun here"
  was=$(cat "$OUT/setting")
  note "end: $(free_gb) GB free before the package goes"
  if installed $ID; then adb uninstall $ID < /dev/null; fi
  if [ "$was" = null ]; then ash settings delete global $SETTING > /dev/null; else ash settings put global $SETTING "$was"; fi
  [ "$(setting)" = "$was" ] || die "$SETTING is $(setting), not $was: put it back by hand"
  ! installed $ID || die "$ID is still there"
  note "ended: $(free_gb) GB free, $SETTING is $was again, the developer options' switch '$(switch)'"
  owners | cmp -s - "$OUT/owners" || die "$OWNERS is not as it was: compare with $OUT/owners"
  mv "$OUT" "$OUT-$(date +%Y%m%d-%H%M%S)"
  echo "$OWNERS is as it was. Open it once, and look at its data."
  ;;
*) sed -n 's/^#   //p' "$0" >&2; exit 2 ;;
esac

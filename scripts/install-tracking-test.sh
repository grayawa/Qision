#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: puts the ARKit test app (scripts/build-tracking-test.sh) into the headset's visionOS, or takes it out again.
# For test builds alone: it is the only way the app gets there, no package of ours carries it.
#   ANDROID_SERIAL=... scripts/install-tracking-test.sh           at visionOS's next start the app is installed
#   ANDROID_SERIAL=... scripts/install-tracking-test.sh install try   and its refusal test runs in that start
#   ANDROID_SERIAL=... scripts/install-tracking-test.sh remove    at the next start it is taken out, with its data
#   ANDROID_SERIAL=... scripts/install-tracking-test.sh done      after that start: takes the installer out again, and says what it did
#   ANDROID_SERIAL=... scripts/install-tracking-test.sh log       the app's log so far
# visionOS has to be stopped, but for `log`. The installer (guest/vision/tracking-test/install.m) has to run in visionOS, as
# a job of launchd's: fwprep, which the app runs before each start, adds the job while the installer is in the root
# (tools/fwprep/vision_testapp.go).
set -e
cd "$(dirname "$0")/.."
IDROID_TARGET=app
export IDROID_TARGET
. scripts/device.sh
R=$D/vision/root
O=build/tracking-test
W=${1:-install}
if [ "$W" = log ]; then
  dsh "cat $R/private/var/mobile/Containers/Data/Application/*/Documents/tracking.log"
  exit
fi
case "$W" in install|remove|done) ;; *) sed -n '4,13p' "$0" >&2; exit 1 ;; esac
[ -n "$(dsh "[ -e '$R/sbin/launchd' ] && echo there")" ] || { echo "no visionOS in the app on $ANDROID_SERIAL" >&2; exit 1; }
if dsystem; then echo "visionOS runs: stop it first" >&2; exit 1; fi
P=$R/private/var/pision
if [ "$W" = done ]; then
  dsh "cat $P/install.log; rm -rf $P $R/usr/local/bin/vision-install $R/usr/local/bin/tracking-refusals"
  exit
fi
dsh "mkdir -p $R/usr/local/bin $P && rm -rf $P/*"
if [ "$W" = install ]; then
  COPYFILE_DISABLE=1 tar cf - -C "$O" TrackingTest.app | adb exec-in $AS tar xf - -C "$P"
  dput $O/tracking-refusals $R/usr/local/bin/tracking-refusals
  if [ "${2:-}" = try ]; then dsh "touch $P/try"; fi
else
  dsh "echo dev.pision.trackingtest > $P/remove"
fi
dput $O/vision-install $R/usr/local/bin/vision-install  # last: with it the job is there
echo "now start visionOS once, then: scripts/install-tracking-test.sh done"

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: the view service test (scripts/build-view-host.sh) on a headset: whether visionOS there hands an asking
# program the view controller of the document picker's service, which is how every interface comes that another
# process draws inside an app (pickers, share sheets). The headset need not be worn, and nothing is to be pressed: the
# test program asks by itself, a minute after visionOS's start, waits 45 seconds for the answer, and writes what it saw.
# About three minutes with the start. For test builds, not for a visionOS that somebody uses: it adds a job to that start.
#   ANDROID_SERIAL=... scripts/vision-view-service.sh           puts the test program in; then start visionOS once
#   ANDROID_SERIAL=... scripts/vision-view-service.sh done      two minutes after that start, with visionOS stopped
#                                                               again: what the program saw, and takes it out
#   ANDROID_SERIAL=... scripts/vision-view-service.sh log       what it wrote so far (visionOS may run)
#   PISION_IDENT=...    another extension's identifier than the document picker's service
#   PISION_WAIT=...     seconds after the start before it asks (default 60)
# Nothing after "asking in N s": the program was ended before it asked, which the transaction it holds is to prevent.
# The last line it writes: "trial done: connected" (the view controller was handed over), "refused" (with the error
# in the line before), "no extension" (pkd does not find it), or "no answer in 45 s" (with the frames of each thread
# before it, for scripts/sym.sh). docs/vision/apps.md says what each means.
set -e
cd "$(dirname "$0")/.."
IDROID_TARGET=app
export IDROID_TARGET
. scripts/device.sh
R=$D/vision/root
P=$R/private/var/pision
W=${1:-install}
case "$W" in install|done|log) ;; *) sed -n '4,17p' "$0" >&2; exit 1 ;; esac
[ -n "$(dsh "[ -e '$R/sbin/launchd' ] && echo there")" ] || { echo "no visionOS in the app on $ANDROID_SERIAL" >&2; exit 1; }
if [ "$W" = log ]; then
  dsh "cat $P/install.log"
  exit
fi
if dsystem; then echo "visionOS runs: stop it first" >&2; exit 1; fi
if [ "$W" = done ]; then
  dsh "cat $P/install.log; rm -rf $P $R/usr/local/bin/vision-install"
  exit
fi
[ -f build/view-host/vision-install ] || { echo "no build/view-host/vision-install: scripts/build-view-host.sh" >&2; exit 1; }
dsh "mkdir -p $R/usr/local/bin $P && rm -rf $P/* && echo ${PISION_WAIT:-60} > $P/wait"
[ -z "$PISION_IDENT" ] || dsh "echo '$PISION_IDENT' > $P/ident"
dput build/view-host/vision-install $R/usr/local/bin/vision-install  # last: with it the job is there
echo "now start visionOS once, leave it two minutes, stop it, then: scripts/vision-view-service.sh done"

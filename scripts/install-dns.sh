#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Puts the DNS bridge daemon (guest/dns, built by scripts/build-dns.sh) into the root on the
# device, /usr/libexec/idroid-dns (IDROID_TARGET as for scripts/device.sh). Its launchd job
# is `fwprep job`'s / `fwprep data`'s, which scripts/prepare-data.sh runs.
set -e
cd "$(dirname "$0")/.."
. scripts/device.sh
B=build/guest-dns/idroid-dns
# A visionOS root (Pision) takes the daemon built for visionOS, as in scripts/install-audio.sh.
case $(dsh "cat '$D/root/System/Library/Caches/idroid/identity' 2>/dev/null" | sed -n 's/^machine=//p' | tr -d '\r') in
  RealityDevice*) B=build/guest-dns/idroid-dns-xros ;;
esac
if [ ! -f "$B" ]; then
  echo "no DNS bridge: scripts/build-dns.sh has not run" >&2
  exit 0
fi
dsh "mkdir -p $D/root/usr/libexec"
dput "$B" "$D/root/usr/libexec/idroid-dns"
dsh "chmod 755 $D/root/usr/libexec/idroid-dns"

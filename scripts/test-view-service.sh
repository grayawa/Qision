#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# Pision: the view service test (guest/vision/view-host) in a container, with the real visionOS and no GPU. It starts
# visionOS on a copy-on-write layer over a prepared root, with the test program as the test job, and tells
#   - whether the extension is found by its identifier (pkd reads LaunchServices' database for that; lsd kept it from
#     pkd while ikernel took a daemon's data container for the container of an app),
#   - whether lsd refused its database to pkd,
#   - whether the service was started for the request,
#   - whether the test program lived to ask: idle services are ended here with most of the memory still free (--idle-early
#     90), as on a headset where it is short. A program that holds no transaction is one of them.
# Further it cannot go: without a GPU backboardd does not stay, so the service, a UIKit program, never answers and
# the request ends refused. Whether the view controller is handed over is for a headset: scripts/vision-view-service.sh.
#   scripts/test-view-service.sh [SECONDS]      (default 150; it ends as soon as the test program is done)
# Needs Docker and, by these variables,
#   PISION_IMAGE         an arm64 Linux image with bash, util-linux and coreutils (default m6e-m2v:latest)
#   PISION_ROOT_VOLUME   the Docker volume that holds the prepared root as root/ (default pision-vision-root); it is
#                        mounted read-only
#   PISION_FWPREP        fwprep built for arm64 Linux (default build/linux/fwprep)
#   PISION_IDENT         another extension's identifier (default: the document picker's service)
#   PISION_PATIENCE      seconds the test program waits for the answer before it tells where its threads are (default 45)
# and build/android/ikernel (scripts/build.sh), build/view-host/vision-install (scripts/build-view-host.sh).
# The logs are left in build/view-host/out: boot.log (ikernel's, with pkd's and the test program's calls), install.log.
set -e
if [ "$1" != --inside ]; then
  cd "$(dirname "$0")/.."
  F=${PISION_FWPREP:-build/linux/fwprep}
  for f in build/android/ikernel build/view-host/vision-install "$F" gpu/record/adreno840.igdv; do
    [ -f "$f" ] || { echo "test-view-service.sh: no $f" >&2; exit 2; }
  done
  O=build/view-host
  mkdir -p $O/kit
  rm -rf $O/out $O/kit/*
  cp build/android/ikernel build/view-host/vision-install gpu/record/adreno840.igdv "$F" scripts/test-view-service.sh $O/kit/
  [ "$(basename "$F")" = fwprep ] || mv "$O/kit/$(basename "$F")" $O/kit/fwprep
  # The logs are copied out at the end: a directory shared for them was at times not there for the container.
  C=$(docker create --network none --privileged --security-opt seccomp=unconfined --memory 6g --shm-size 2g \
    --entrypoint bash -e PISION_IDENT -e PISION_PATIENCE -v /up -v "${PISION_ROOT_VOLUME:-pision-vision-root}":/low:ro \
    -v "$PWD/$O/kit":/kit:ro "${PISION_IMAGE:-m6e-m2v:latest}" /kit/test-view-service.sh --inside "${1:-150}")
  set +e
  docker start -a "$C"
  E=$?
  docker cp -q "$C":/out $O/out
  docker rm -f -v "$C" > /dev/null
  exit $E
fi

# In the container.
S=$2
mkdir -p /up/u /up/w /up/run /data /out
mount -t overlay overlay -o lowerdir=/low,upperdir=/up/u,workdir=/up/w /data
R=/data/root
P=$R/private/var/pision
mkdir -p $P $R/usr/local/bin
chmod 777 $P
echo 40 > $P/wait   # by then launchd's first jobs, pkd and lsd among them, are up, and the first idle services are ended
[ -z "$PISION_IDENT" ] || echo "$PISION_IDENT" > $P/ident
[ -z "$PISION_PATIENCE" ] || echo "$PISION_PATIENCE" > $P/patience
cp /kit/vision-install $R/usr/local/bin/vision-install
chmod 755 $R/usr/local/bin/vision-install
/kit/fwprep job -root $R > /out/fwprep.log 2>&1
/kit/fwprep registry -root $R >> /out/fwprep.log 2>&1
set +e
timeout -k 2 "$S" unshare -mp -f --kill-child sh -c "mount -t proc proc /proc; mount -t tmpfs tmpfs /dev/shm; \
  exec /kit/ikernel --root $R --scratch /up/run --panel-port 0 --log missing,load,trap --only pkd,vision-install \
  --guest-env OS_ACTIVITY_DT_MODE=1 --idle-early 90,64 --gpu-record /kit/adreno840.igdv /sbin/launchd" > /out/boot.log 2>&1 < /dev/null &
B=$!
disown $B
for i in $(seq "$S"); do
  sleep 1
  kill -0 $B 2>/dev/null || break
  if grep -aq "trial done" $P/install.log 2>/dev/null; then sleep 3; break; fi
done
pkill -9 -f /sbin/launchd
while kill -0 $B 2>/dev/null; do sleep 1; done
cp $P/install.log /out/install.log 2>/dev/null
grep -a "viewhost:" /out/install.log | cut -c1-400
found=no; started=no; lived=no
grep -aq "trial done" /out/install.log && lived=yes
grep -aq "viewhost: extension: " /out/install.log && found=yes
refused=$(grep -ac "process may not map database" /out/boot.log)
# Started for this request: an extension's program after the test program told pkd which one it is about to use.
awk '/strings: .*request\|ready\|paths/ { asked = 1 } asked && /^exec .*\.appex\// { found = 1 } END { exit !found }' /out/boot.log && started=yes
echo "extension found: $found; lines of lsd refusing its database: $refused; service started: $started; the test program lived to its end: $lived"
[ $found = yes ] && [ "$refused" = 0 ] && [ $started = yes ] && [ $lived = yes ] && { echo "PASS (as far as a container goes)"; exit 0; }
echo FAIL
exit 1

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Archives the current build (docs/dev-setup.md, "Retention"):
#   PISION_ARCHIVE_DIR=DIR scripts/pision-archive.sh [--image [NAME]]
#
# Copies build/apk/*.apk and a manifest.txt (commit, branch, date, the packages' checksums and
# the toolchain's versions) to $PISION_ARCHIVE_DIR/builds/<YYYYMMDD-HHMM>-<shortsha>/, then
# keeps only the newest ${PISION_KEEP_BUILDS:-5} build folders there. --image also saves the
# Docker image NAME (default pision:latest) as image.tar.gz. Nothing outside
# $PISION_ARCHIVE_DIR/builds/ is deleted, and there only folders named as this script names
# them.
set -eu
cd "$(dirname "$0")/.."

IMAGE=
while [ $# -gt 0 ]; do
  case $1 in
    --image)
      IMAGE=pision:latest
      case ${2:-} in ''|-*) ;; *) IMAGE=$2; shift ;; esac ;;
    -h|--help) sed -n '4,12p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "pision-archive.sh: unknown option $1 (--image [NAME])" >&2; exit 2 ;;
  esac
  shift
done

if [ -z "${PISION_ARCHIVE_DIR:-}" ]; then
  echo "pision-archive.sh: PISION_ARCHIVE_DIR is not set: point it at the archive's root (the builds go to its builds/)" >&2
  exit 1
fi
if [ ! -d "$PISION_ARCHIVE_DIR" ]; then
  echo "pision-archive.sh: $PISION_ARCHIVE_DIR is not a directory (is the share mounted?)" >&2
  exit 1
fi
KEEP=${PISION_KEEP_BUILDS:-5}
case $KEEP in ''|*[!0-9]*|0) echo "pision-archive.sh: PISION_KEEP_BUILDS=$KEEP: a number from 1 up" >&2; exit 2 ;; esac
set -- build/apk/*.apk
APKS=
for a in "$@"; do
  case $(basename "$a") in aligned.apk|base.apk) ;; *) [ -f "$a" ] && APKS="$APKS $a" ;; esac
done
[ -n "$APKS" ] || { echo "pision-archive.sh: no package in build/apk: run scripts/build-apk.sh first" >&2; exit 1; }

SHA=$(git rev-parse --short HEAD)
NAME=$(date +%Y%m%d-%H%M)-$SHA
BUILDS=$PISION_ARCHIVE_DIR/builds
DEST=$BUILDS/$NAME
PART=$BUILDS/.partial-$NAME
mkdir -p "$BUILDS"
rm -rf "$PART"
mkdir "$PART"
trap 'rm -rf "$PART"' EXIT

# first line of a command's answer, or "missing"
v() { out=$("$@" 2>&1 | head -1) && [ -n "$out" ] && echo "$out" || echo missing; }
SDK=${ANDROID_HOME:-$HOME/dev/env/android-sdk}
NDK=${ANDROID_NDK:-$SDK/ndk/29.0.14206865}
DOCKER=$(command -v docker || true)
[ -n "$DOCKER" ] || { [ -x "$HOME/.orbstack/bin/docker" ] && DOCKER=$HOME/.orbstack/bin/docker; }

for a in $APKS; do cp "$a" "$PART/"; done
{
  echo "build:       $NAME"
  echo "commit:      $(git rev-parse HEAD)$(git diff --quiet HEAD 2>/dev/null || echo ' (with uncommitted changes)')"
  echo "branch:      $(git rev-parse --abbrev-ref HEAD)"
  echo "describe:    $(git describe --tags --match 'v[0-9]*' --dirty 2>/dev/null || echo none)"
  echo "date:        $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "host:        $(uname -sm)"
  echo
  echo "packages:"
  for a in $APKS; do
    echo "  $(basename "$a")  $(wc -c < "$a" | tr -d ' ') bytes  sha256 $(shasum -a 256 "$a" | cut -d' ' -f1)"
  done
  echo
  echo "toolchain:"
  echo "  ndk:         $(sed -n 's/^Pkg.Revision *= *//p' "$NDK/source.properties" 2>/dev/null || echo missing)"
  echo "  build-tools: $(ls "$SDK/build-tools" 2>/dev/null | sort -V | tail -1)"
  echo "  platform:    $(ls "$SDK/platforms" 2>/dev/null | sort -V | tail -1)"
  echo "  java:        $(v java -version)"
  echo "  go:          $(v go version)"
  echo "  cmake:       $(v cmake --version)"
  echo "  ninja:       $(v ninja --version)"
  if [ -d work/src/reims-vgpu ]; then
    echo "  rustc:       $(cd work/src/reims-vgpu && v rustc --version)"
  fi
  if [ "$(uname -s)" = Darwin ]; then
    echo "  xcode:       $(xcodebuild -version 2>/dev/null | tr '\n' ' ')"
  fi
  [ -n "$DOCKER" ] && echo "  docker:      $(v "$DOCKER" version --format '{{.Server.Version}}')"
} > "$PART/manifest.txt"

if [ -n "$IMAGE" ]; then
  [ -n "$DOCKER" ] || { echo "pision-archive.sh: --image needs docker" >&2; exit 1; }
  echo "saving $IMAGE ..."
  "$DOCKER" save "$IMAGE" | gzip -6 > "$PART/image.tar.gz"
  {
    echo
    echo "image:       $IMAGE $("$DOCKER" image inspect -f '{{.Id}}' "$IMAGE") (image.tar.gz: docker load < image.tar.gz)"
  } >> "$PART/manifest.txt"
fi

rm -rf "$DEST"
mv "$PART" "$DEST"
trap - EXIT
echo "archived $DEST:"
ls -l "$DEST" | sed -n '2,$p'

# Keep the newest KEEP builds: the folders' names begin with their date, so they sort by it.
ls "$BUILDS" | grep -E '^[0-9]{8}-[0-9]{4}-[0-9a-f]+$' | sort -r | sed "1,${KEEP}d" | while read -r old; do
  echo "removing old build $old"
  rm -rf "${BUILDS:?}/$old"
done

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Frees this machine's disk after a successful build, keeping only the latest build
# (docs/dev-setup.md, "Retention"):
#   scripts/pision-clean.sh [--deep] [--dry-run]
#
# Removes
#   - stopped Docker containers, dangling image layers and the Docker build cache;
#   - Docker images of this project (PISION_IMAGE, default "pision", and the older name
#     "idroid") other than the newest PISION_IMAGE image, unless a container uses them;
#   - build outputs the current scripts no longer produce (unknown entries in build/ and
#     build/gpu/), and build/apk's intermediate files (every build-apk.sh run makes them anew).
# Keeps the incremental caches the next build needs: the GPU stack's Rust target directory,
# the Mesa and libadrenotools build trees, ikernel's CMake tree, the base images the Dockerfile
# builds from, and Go's module and build caches. --deep removes those too (the next build is a
# full one). Docker volumes are never touched: they hold data, not build outputs.
set -eu
cd "$(dirname "$0")/.."

DEEP=0 DRY=0
for a in "$@"; do
  case $a in
    --deep) DEEP=1 ;;
    --dry-run|-n) DRY=1 ;;
    -h|--help) sed -n '4,17p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "pision-clean.sh: unknown option $a (--deep, --dry-run)" >&2; exit 2 ;;
  esac
done
IMAGE=${PISION_IMAGE:-pision}

kib() { du -sk "$@" 2>/dev/null | awk '{ s += $1 } END { print s + 0 }'; }
human() { awk -v k="$1" 'BEGIN { split("KB MB GB TB", u); i = 1; while (k >= 1024 && i < 4) { k /= 1024; i++ } printf "%.1f %s", k, u[i] }'; }
FREED=0
# remove PATH...: deletes the paths that exist, and counts and prints what they held.
remove() {
  for p in "$@"; do
    [ -e "$p" ] || continue
    k=$(kib "$p")
    FREED=$((FREED + k))
    echo "  $(human "$k")	$p"
    [ "$DRY" = 1 ] || rm -rf "$p"
  done
}
avail() { df -k . | awk 'NR == 2 { print $4 }'; }
BEFORE=$(avail)

# Build outputs. The entries of build/ and build/gpu/ that the scripts make; anything else is
# left over from an older script.
KNOWN_BUILD="abi android apk camera debug.keystore gpu gpu-patches guest guest-audio
  guest-audio-mac guest-dns guest-gamepad guest-installer guest-location guest-shaders host site"
KNOWN_GPU="adrenotools bundle bundle-mac bundle-watch dist driver guest host mesa panvk-build"
echo "build outputs:"
if [ -d build ]; then
  for p in build/* build/.[!.]*; do
    [ -e "$p" ] || continue
    case " $(echo $KNOWN_BUILD) " in *" ${p#build/} "*) ;; *) remove "$p" ;; esac
  done
fi
if [ -d build/gpu ]; then
  for p in build/gpu/*; do
    [ -e "$p" ] || continue
    case $p in *.log) continue ;; esac
    case " $KNOWN_GPU " in *" ${p#build/gpu/} "*) ;; *) remove "$p" ;; esac
  done
fi
# build-apk.sh starts from an empty build/apk: all but the packages is scratch.
if [ -d build/apk ]; then
  for p in build/apk/* build/apk/.[!.]*; do
    [ -e "$p" ] || continue
    case $p in *.apk) [ "$(basename "$p")" = aligned.apk ] || [ "$(basename "$p")" = base.apk ] || continue ;; esac
    remove "$p"
  done
fi
if [ "$DEEP" = 1 ]; then
  echo "incremental caches (--deep):"
  remove work/src/*/target build/gpu/mesa build/gpu/panvk-build build/gpu/adrenotools build/android/CMakeFiles
  if command -v go >/dev/null 2>&1; then
    k=$(kib "$(go env GOCACHE)")
    FREED=$((FREED + k))
    echo "  $(human "$k")	Go build cache ($(go env GOCACHE))"
    [ "$DRY" = 1 ] || go clean -cache
  fi
fi

# Docker.
DOCKER=$(command -v docker || true)
[ -n "$DOCKER" ] || { [ -x "$HOME/.orbstack/bin/docker" ] && DOCKER=$HOME/.orbstack/bin/docker; }
if [ -n "$DOCKER" ] && "$DOCKER" info >/dev/null 2>&1; then
  echo "docker:"
  run() { if [ "$DRY" = 1 ]; then echo "  (would run) docker $*"; else "$DOCKER" "$@"; fi; }
  # Stopped containers.
  for c in $("$DOCKER" ps -aq -f status=exited -f status=created -f status=dead); do
    echo "  container $("$DOCKER" inspect -f '{{.Name}} ({{.Config.Image}})' "$c")"
  done
  run container prune -f | sed -n 's/^Total reclaimed space: /  containers: /p'
  # The images in use by a container (running ones, after the prune above).
  USED=$("$DOCKER" ps -a --format '{{.Image}}' | while read -r i; do "$DOCKER" image inspect -f '{{.Id}}' "$i" 2>/dev/null; done)
  NEWEST=$("$DOCKER" images "$IMAGE" --format '{{.CreatedAt}}	{{.ID}}' | sort -r | head -1 | cut -f2)
  BASES=$(sed -n 's/^FROM[ \t]\{1,\}\([^ \t]*\).*/\1/p' Dockerfile)
  # Older images of this project; with --deep also the base images.
  CAND=$("$DOCKER" images --format '{{.Repository}}:{{.Tag}} {{.ID}}' | awk -v img="$IMAGE" '
    { split($1, r, ":"); if (r[1] == img || r[1] == "idroid" || r[1] == "ghcr.io/tiann/idroid") print }')
  if [ "$DEEP" = 1 ]; then
    for b in $BASES; do
      CAND="$CAND
$("$DOCKER" images --format '{{.Repository}}:{{.Tag}} {{.ID}}' "$b")"
    done
  fi
  echo "$CAND" | while read -r ref id; do
    [ -n "$ref" ] || continue
    full=$("$DOCKER" image inspect -f '{{.Id}}' "$id" 2>/dev/null) || continue
    case $NEWEST in "") ;; *) case $full in *"$NEWEST"*) continue ;; esac ;; esac
    echo "$USED" | grep -qx "$full" && continue
    echo "  image $ref ($("$DOCKER" image inspect -f '{{.Size}}' "$id" | awk '{ printf "%.0f MB", $1 / 1048576 }'))"
    run rmi "$ref" >/dev/null
  done
  run image prune -f | sed -n 's/^Total reclaimed space: /  dangling layers: /p'
  run builder prune -af | sed -n 's/^Total:[ \t]*/  build cache: /p'
  "$DOCKER" volume ls -q | sed 's/^/  volume kept (not a build output): /'
else
  echo "docker: not running, skipped"
fi

AFTER=$(avail)
echo "build outputs and caches freed: $(human "$FREED")"
[ "$DRY" = 1 ] || echo "disk available: $(human "$BEFORE") -> $(human "$AFTER") (Docker's VM may give its space back later)"

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Check the builder's guest includes without Docker, a guest root or a device.
set -eu
cd "$(dirname "$0")/../.."
mkdir -p build
dir=$(mktemp -d build/docker-headers.XXXXXX)
trap 'rm -rf "$dir"' EXIT
cp -R kernel "$dir/"
awk '/^FROM / {stage=$4} stage=="ikernel-builder" && /^COPY guest\// {print $2, $3}' Dockerfile |
while read -r header dest; do
  mkdir -p "$dir/$dest"
  cp "$header" "$dir/$dest"
done
"${CXX:-c++}" -std=c++20 -E -include "$dir/kernel/vision_made_up.h" -x c++ /dev/null >/dev/null

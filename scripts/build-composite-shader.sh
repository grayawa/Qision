#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Pision: tools/fwprep/shaders/composite.metal -> composite.metallib beside it, which fwprep holds and
# which is committed. Run it on a Mac with Xcode's Metal toolchain after a change to the source.
set -euo pipefail
cd "$(dirname "$0")/../tools/fwprep/shaders"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
xcrun -sdk xros metal -Werror -c composite.metal -o "$out/composite.air"
xcrun -sdk xros metallib "$out/composite.air" -o composite.metallib
ls -l composite.metallib

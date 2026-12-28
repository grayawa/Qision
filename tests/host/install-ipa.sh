#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# No device tools on PATH. The default target must stop before trying them.
set -eu
cd "$(dirname "$0")/../.."
unset IDROID_APP_ID
if out=$(PATH=/nonexistent /bin/bash scripts/install-ipa.sh "$0" 2>&1); then exit 1; fi
[[ "$out" == *"Pision Apps"* ]] || { echo "$out"; exit 1; }

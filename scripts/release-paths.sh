# SPDX-License-Identifier: GPL-3.0-or-later

# Sourced by scripts/build.sh and scripts/build-gpu.sh for PISION_RELEASE=1: the compiler flags that keep this machine's
# paths, and with them its user's name, out of what is built. Each argument is FROM=TO, the more particular ones last:
# the last that fits counts. What none of them names and is in the home directory still loses that.
release_c_flags() {
  printf '%s' "-ffile-prefix-map=$HOME=/home"
  for map in "$@"; do printf ' %s' "-ffile-prefix-map=$map"; done
}

# The same for rustc, as the inside of a TOML array.
release_rust_flags() {
  printf '%s' "\"--remap-path-prefix=$HOME=/home\""
  for map in "$@"; do printf ', %s' "\"--remap-path-prefix=$map\""; done
}

# SPDX-License-Identifier: GPL-3.0-or-later
# visionOS (RealityDevice14,1) in the Docker image: sourced by entrypoint.sh.
#
# The image's downloader knows no visionOS IPSW, so a vision device's members (the System
# volume's AEA image and DeviceTree.n301ap.im4p, as they are in the IPSW) must already be in
# IDROID_FIRMWARE_DIR, which may be a read-only mount: install then keeps them (-keep).
#
#   docker run --rm -it --platform linux/arm64 --security-opt seccomp=unconfined \
#     -e IDROID_DEVICE=RealityDevice14,1 -e IDROID_FIRMWARE_DIR=/fw \
#     -v pision-vision-root:/data -v "$FW:/fw:ro" -p 127.0.0.1:8080:8080 pision:latest

is_vision_device() { case "$1" in RealityDevice*) return 0 ;; esac; return 1; }

# vision_install FW_DIR ROOT_DIR DEVICE: makes the root from members already in FW_DIR.
vision_install() {
  local fw="$1" root="$2" device="$3"
  if ! ls "$fw"/*.dmg.aea >/dev/null 2>&1 || ! ls "$fw"/DeviceTree.*.im4p >/dev/null 2>&1; then
    echo "[pision] $device: no firmware members in $fw (the image cannot download visionOS)." >&2
    echo "[pision] Mount the archived members there, e.g. -v FW:/fw:ro -e IDROID_FIRMWARE_DIR=/fw" >&2
    exit 1
  fi
  echo "[pision] preparing the visionOS root from $fw with fwprep install..."
  fwprep install -firmware "$fw" -root "$root" -ikernel /usr/local/bin/ikernel -device "$device" -keep
}

# vision_gpu ROOT_DIR: with the visionOS build of reims-vgpu's guest bundle mounted at
# /opt/idroid/guest/reims-graphics.bundle (scripts/build-gpu.sh bundle, build/gpu/bundle-xros),
# installs it in the root and prints ikernel's --gpu-record option: Metal gets a device object
# from the recorded Adreno 840 and nothing is drawn (no host executes its commands). visionOS's
# backboardd will not start without a Metal device (docs/vision/starting.md).
vision_gpu() {
  local root="$1" src=/opt/idroid/guest/reims-graphics.bundle
  [ -f "$src/reims-graphics" ] || return 0
  rm -rf "$root/System/Library/Extensions/reims-graphics.bundle"
  cp -R "$src" "$root/System/Library/Extensions/reims-graphics.bundle"
  echo "--gpu-record /opt/idroid/gpu/adreno840.igdv"
}

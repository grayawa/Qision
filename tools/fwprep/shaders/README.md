<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# visionOS's composite shader

`composite.metal` is Pision's own source. `composite.metallib` is that file compiled with
Apple's Metal compiler by [`scripts/build-composite-shader.sh`](../../../scripts/build-composite-shader.sh)
(a Mac with Xcode's Metal toolchain). It is kept here because `fwprep` embeds it and is also built
where there is no such compiler. Nothing in it is taken from a firmware. After a change to the source, run the
script and commit both.

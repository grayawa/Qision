<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# The colour chart

Colours whose bytes on visionOS's display are computed, to compare with what comes out
([docs/vision/picture.md](../../docs/vision/picture.md)). Nothing here is Apple's.

| File | What it is |
| --- | --- |
| `chart.py` | Computes everything from the primaries, D65 and sRGB's curve: `tsv`, `html`, and `wrong` (P3 taken for sRGB) |
| `chart.tsv` | 145 patches: a colour, a layer over it (linear Display P3, premultiplied), and the three bytes that must come out |
| `chart.html` | The same colours as a page for Safari in visionOS, the expected bytes under each |
| `chart.metal` | The way in shaders: fill a window, show it over a backdrop, composite, read the codes |
| `chart-metal.m` | Runs the chart through a Mac's own Metal |
| `colour_chart.rs` | Runs it through `metal2vulkan`, as one of its device tests. No build of ours compiles it. |

```sh
cd tools/colour-chart && mkdir -p ../../build/colour-chart
python3 chart.py tsv > chart.tsv; python3 chart.py html > chart.html     # after a change of chart.py
xcrun -sdk macosx metal chart.metal -o ../../build/colour-chart/chart.metallib
clang -fobjc-arc chart-metal.m -framework Metal -framework Foundation -o ../../build/colour-chart/chart-metal
../../build/colour-chart/chart-metal ../../build/colour-chart/chart.metallib chart.tsv
```

**Through `metal2vulkan`**, in a copy of its sources with our patches:

1. Put `colour_chart.rs` into `crates/metal2vulkan-runtime/src/tests/`, with `mod colour_chart;` in `mod.rs` (under the same
   `cfg` as its neighbours) and `ColourChart = "colour_chart",` in `labels.rs`.
2. Put `chart.tsv` as `colour_chart.tsv` into `crates/metal2vulkan-validation/fixtures/public/engine/`, and there as `colour_chart.ll`
   what LLVM 21's `llvm-dis` makes of `xcrun -sdk macosx metal -mmacosx-version-min=26.0 -c chart.metal -o chart.air`.
3. With lavapipe as the only driver (`VK_DRIVER_FILES`): `RUSTFLAGS='--cfg m2v_cpu_icd' cargo test -p metal2vulkan-runtime --lib --
   --exact --nocapture tests::colour_chart::every_device_shows_the_colour_chart`. Without the `cfg` cargo runs no test and still
   says "ok".

It is no patch of `gpu/patches/`: a fixture there needs companions and a record of its toolchain, to keep up with every update.

The page mixes its half-transparent greys in codes, as CSS does; the chart mixes in linear light, as RealityKit does. Their
bytes differ on purpose.

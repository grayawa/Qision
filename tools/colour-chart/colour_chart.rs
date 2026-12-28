// SPDX-License-Identifier: GPL-3.0-or-later
//! A colour chart along the way of visionOS's pictures: a 10-bit extended-range window, over a
//! backdrop into an eye's `BGRA8Unorm_sRGB` picture, through the composite into the display's, and
//! out by its codes as `R8G8B8A8_UNORM`. Every patch's bytes are the computed ones within 1 of 255
//! (greys, primaries of sRGB and Display P3, ramps, half-transparent layers); the same chart on an
//! Apple M6 is within 1 as well.
//!
//! An edge between two texels of a window is the transfer of the codes' mean, not Metal's mean of
//! the light (`lower::texture::extended_unorm`): held here so that a change of it shows.

use crate::tests::command::on_device::each_device;
use crate::tests::draw::on_device::{run as finish, Buffers};
use crate::tests::extended_range::on_device::library_at;
use crate::tests::labels::Label;
use crate::{
    ClearColor, ColorAttachmentDescriptor, Device, Error, FunctionDescriptor, IndexClass, Library,
    LoadAction, PixelFormat, PrimitiveType, Region, RenderPassDescriptor, RenderPipelineDescriptor,
    StageSource, StorageMode, Texture, TextureDescriptor, TextureType, TextureUsage,
};
use metal2vulkan::metal::BlendFactor;
use metal2vulkan_devtools::engine_dir;

/// `chart.py`'s backdrop.
const BACKDROP: [f64; 4] = [0.05, 0.10, 0.20, 1.0];

struct Patch {
    name: String,
    /// The patch and the layer over it: linear, premultiplied.
    colours: [[f32; 4]; 2],
    bytes: [u8; 3],
}

fn patches() -> Vec<Patch> {
    let text = std::fs::read_to_string(engine_dir().join("colour_chart.tsv")).expect("the chart");
    (text.lines().filter(|line| !line.starts_with('#')))
        .map(|line| {
            let field: Vec<&str> = line.split('\t').collect();
            assert_eq!(field.len(), 12, "{line}");
            let value = |k: usize| field[k].parse::<f32>().expect("a value");
            Patch {
                name: field[0].to_owned(),
                colours: [0, 4].map(|at| std::array::from_fn(|k| value(1 + at + k))),
                bytes: std::array::from_fn(|k| field[9 + k].parse().expect("a byte")),
            }
        })
        .collect()
}

enum Draw<'a> {
    /// The chart's colours, a texel each.
    Fill(&'a [[f32; 4]]),
    /// A picture, sampled this many texels to the right.
    Show(&'a Texture, f32),
}

struct Chart<'a> {
    name: &'a str,
    device: &'a Device,
    library: &'a Library,
    width: u32,
}

impl Chart<'_> {
    fn texture(&self, pf: PixelFormat, index: u32) -> Texture {
        let mut d = TextureDescriptor::new(TextureType::Type2D, pf, self.width, 1);
        d.usage = TextureUsage::RENDER_TARGET
            | TextureUsage::SHADER_READ
            | TextureUsage::PIXEL_FORMAT_VIEW;
        d.storage_mode = StorageMode::Shared;
        (self.device.new_texture(&d, Some(index)))
            .unwrap_or_else(|e| panic!("{}: {pf:?}: {e}", self.name))
    }

    /// A pass over `target` of each of `draws`, premultiplied over what is there.
    fn pass(&self, target: &Texture, clear: [f64; 4], draws: &[Draw]) {
        let name = self.name;
        let pf = target.descriptor().pixel_format;
        let function = |name| {
            StageSource::Function(FunctionDescriptor::new(
                self.library.function(name).expect("the function"),
            ))
        };
        let mut buffers = Buffers::new(self.device);
        let queue = self.device.new_command_queue(2).expect("a queue");
        let command_buffer = queue.command_buffer().expect("a command buffer");
        let mut p = RenderPassDescriptor::default();
        let c = &mut p.color_attachments[0];
        c.texture = Some(target.clone());
        c.load_action = LoadAction::Clear;
        c.clear_color = ClearColor::new(clear[0], clear[1], clear[2], clear[3]);
        let mut encoder = (command_buffer.render_command_encoder(&p))
            .unwrap_or_else(|e| panic!("{name}: {pf:?}: {e}"));
        let ok = |r: Result<(), Error>| r.unwrap_or_else(|e| panic!("{name}: {pf:?}: {e}"));
        for draw in draws {
            let mut d = RenderPipelineDescriptor::new(function("chart_vertex"));
            d.fragment = Some(function(match draw {
                Draw::Fill(_) => "chart_fill",
                Draw::Show(..) => "chart_show",
            }));
            let mut a = ColorAttachmentDescriptor::new(pf);
            a.blending_enabled = true;
            a.source_rgb_blend_factor = BlendFactor::One;
            a.source_alpha_blend_factor = BlendFactor::One;
            a.destination_rgb_blend_factor = BlendFactor::OneMinusSourceAlpha;
            a.destination_alpha_blend_factor = BlendFactor::OneMinusSourceAlpha;
            d.color_attachments[0] = Some(a);
            let state = (self.device)
                .new_render_pipeline_state(&d, |samplers| Ok(vec![1; samplers.len()]))
                .unwrap_or_else(|e| panic!("{name}: {pf:?}: {e}"));
            ok(encoder.set_render_pipeline_state(&state));
            match draw {
                Draw::Fill(colours) => {
                    let bytes: Vec<u8> = (colours.iter().flatten())
                        .flat_map(|v| v.to_le_bytes())
                        .collect();
                    let colours = buffers.of(self.device, &bytes);
                    ok(encoder.set_fragment_buffer(Some(&colours), 0, 0));
                    ok(encoder.set_fragment_bytes(&self.width.to_le_bytes(), 1));
                }
                Draw::Show(picture, by) => {
                    let by = [by.to_le_bytes(), [0; 4]].concat();
                    ok(encoder.set_fragment_texture(Some(picture), 0));
                    ok(encoder.set_fragment_bytes(&by, 0));
                }
            }
            ok(encoder.draw_primitives(PrimitiveType::Triangle, 0, 3, 1, 0));
        }
        encoder.end_encoding();
        finish(name, &command_buffer);
    }

    fn bytes(&self, t: &Texture) -> Vec<[u8; 4]> {
        let row = u64::from(self.width) * 4;
        let mut bytes = vec![0; row as usize];
        let all = Region {
            origin: [0; 3],
            size: [self.width, 1, 1],
        };
        (t.get_bytes(&mut bytes, row, row, all, 0, 0))
            .unwrap_or_else(|e| panic!("{}: {e}", self.name));
        (bytes.chunks_exact(4))
            .map(|t| [t[0], t[1], t[2], t[3]])
            .collect()
    }
}

#[test]
fn every_device_shows_the_colour_chart() {
    let Some(library) = library_at(&engine_dir().join("colour_chart.ll")) else {
        return;
    };
    let patches = patches();
    let [under, over] = [0, 1].map(|k| patches.iter().map(|p| p.colours[k]).collect::<Vec<_>>());
    const BLACK: [f64; 4] = [0.0, 0.0, 0.0, 1.0];
    each_device(Label::ColourChart, |name, _, device| {
        let _textures = (device.grant_indices(IndexClass::Texture, 1, 5))
            .unwrap_or_else(|e| panic!("{name}: {e}"));
        let _samplers = (device.grant_indices(IndexClass::Sampler, 1, 1))
            .unwrap_or_else(|e| panic!("{name}: {e}"));
        let chart = Chart {
            name,
            device: &device,
            library: &library,
            width: patches.len() as u32,
        };
        for pf in [PixelFormat::BGRA10XRSRGB, PixelFormat::RGBA16Float] {
            let window = chart.texture(pf, 1);
            let eye = chart.texture(PixelFormat::BGRA8UnormSRGB, 2);
            let display = chart.texture(PixelFormat::BGRA8UnormSRGB, 3);
            let image = chart.texture(PixelFormat::RGBA8Unorm, 4);
            let codes = (display.new_texture_view(
                PixelFormat::BGRA8Unorm,
                TextureType::Type2D,
                0..1,
                0..1,
                Some(5),
            ))
            .unwrap_or_else(|e| panic!("{name}: the codes' view: {e}"));
            chart.pass(&window, [0.0; 4], &[Draw::Fill(&under), Draw::Fill(&over)]);
            chart.pass(&eye, BACKDROP, &[Draw::Show(&window, 0.0)]);
            chart.pass(&display, BLACK, &[Draw::Show(&eye, 0.0)]);
            chart.pass(&image, BLACK, &[Draw::Show(&codes, 0.0)]);
            let got = chart.bytes(&image);
            let off: Vec<u8> = (got.iter().zip(&patches))
                .map(|(g, p)| (0..3).map(|k| g[k].abs_diff(p.bytes[k])).max().unwrap_or(0))
                .collect();
            println!(
                "{name}: {pf:?}: {} of {} patches off, the most {} of 255",
                off.iter().filter(|&&d| d > 0).count(),
                off.len(),
                off.iter().max().expect("patches")
            );
            for ((d, g), p) in off.iter().zip(&got).zip(&patches) {
                assert!(*d <= 1, "{name}: {pf:?}: {}: {g:?} for {:?}", p.name, p.bytes);
            }
        }
        // Half way between a black and a white texel of a window: Metal's 188 (the light's mean).
        let edge = Chart { width: 2, ..chart };
        let window = edge.texture(PixelFormat::BGRA10XRSRGB, 1);
        let eye = edge.texture(PixelFormat::BGRA8UnormSRGB, 2);
        let two = [[0.0, 0.0, 0.0, 1.0], [1.0; 4]];
        edge.pass(&window, [0.0; 4], &[Draw::Fill(&two)]);
        edge.pass(&eye, BLACK, &[Draw::Show(&window, 0.5)]);
        let half = edge.bytes(&eye)[0][0];
        println!("{name}: half way between black and white in a window: {half}");
        assert!(half.abs_diff(127) <= 2, "{name}: {half}");
    });
}

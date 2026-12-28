// SPDX-License-Identifier: GPL-3.0-or-later
//
// The colour chart through this Mac's own Metal, against the computed bytes (README.md):
//   xcrun -sdk macosx metal chart.metal -o build/chart.metallib
//   clang -fobjc-arc chart-metal.m -framework Metal -framework Foundation -o build/chart-metal
//   build/chart-metal build/chart.metallib chart.tsv
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <math.h>

static id<MTLDevice> gpu;
static id<MTLLibrary> library;
static id<MTLCommandQueue> queue;
static int failures;

static id<MTLRenderPipelineState> pipeline(NSString* fragment, MTLPixelFormat format) {
  MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
  d.vertexFunction = [library newFunctionWithName:@"chart_vertex"];
  d.fragmentFunction = [library newFunctionWithName:fragment];
  MTLRenderPipelineColorAttachmentDescriptor* a = d.colorAttachments[0];
  a.pixelFormat = format;
  a.blendingEnabled = YES;
  a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorOne;
  a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  NSError* e = nil;
  id<MTLRenderPipelineState> p = [gpu newRenderPipelineStateWithDescriptor:d error:&e];
  if (!p) NSLog(@"%@: %@", fragment, e), exit(1);
  return p;
}

static id<MTLTexture> texture(MTLPixelFormat format, NSUInteger width) {
  MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:1 mipmapped:NO];
  d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
  d.storageMode = MTLStorageModeShared;
  return [gpu newTextureWithDescriptor:d];
}

// A pass over `to`: the chart's colours of each of `fills`, or `picture` over the clear colour.
static void pass(id<MTLTexture> to, MTLClearColor clear, NSArray<id<MTLBuffer>>* fills, id<MTLTexture> picture, float by) {
  MTLRenderPassDescriptor* d = [MTLRenderPassDescriptor renderPassDescriptor];
  d.colorAttachments[0].texture = to;
  d.colorAttachments[0].loadAction = MTLLoadActionClear;
  d.colorAttachments[0].storeAction = MTLStoreActionStore;
  d.colorAttachments[0].clearColor = clear;
  id<MTLCommandBuffer> b = [queue commandBuffer];
  id<MTLRenderCommandEncoder> r = [b renderCommandEncoderWithDescriptor:d];
  if (picture) {
    const float at[2] = {by, 0};
    [r setRenderPipelineState:pipeline(@"chart_show", to.pixelFormat)];
    [r setFragmentTexture:picture atIndex:0];
    [r setFragmentBytes:at length:sizeof at atIndex:0];
    [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  }
  for (id<MTLBuffer> fill in fills) {
    const uint32_t width = (uint32_t)to.width;
    [r setRenderPipelineState:pipeline(@"chart_fill", to.pixelFormat)];
    [r setFragmentBuffer:fill offset:0 atIndex:0];
    [r setFragmentBytes:&width length:sizeof width atIndex:1];
    [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  }
  [r endEncoding];
  [b commit];
  [b waitUntilCompleted];
  if (b.error) NSLog(@"%@", b.error), exit(1);
}

int main(int argc, char** argv) {
  @autoreleasepool {
    if (argc != 3) return fprintf(stderr, "chart-metal CHART.metallib CHART.tsv\n"), 2;
    gpu = MTLCreateSystemDefaultDevice();
    queue = [gpu newCommandQueue];
    NSError* e = nil;
    library = [gpu newLibraryWithURL:[NSURL fileURLWithPath:@(argv[1])] error:&e];
    if (!library) return NSLog(@"%@", e), 1;
    NSMutableData *patches = [NSMutableData data], *layers = [NSMutableData data];
    NSMutableArray<NSArray<NSString*>*>* rows = [NSMutableArray array];
    for (NSString* line in [[NSString stringWithContentsOfFile:@(argv[2]) encoding:NSUTF8StringEncoding error:&e]
             componentsSeparatedByString:@"\n"]) {
      NSArray<NSString*>* f = [line componentsSeparatedByString:@"\t"];
      if (f.count != 12) continue;
      [rows addObject:f];
      for (int i = 0; i < 8; ++i) {
        const float v = f[1 + i].floatValue;
        [i < 4 ? patches : layers appendBytes:&v length:sizeof v];
      }
    }
    const NSUInteger n = rows.count;
    printf("%s, %lu patches\n", gpu.name.UTF8String, (unsigned long)n);
    NSArray* fills = @[ [gpu newBufferWithBytes:patches.bytes length:patches.length options:0],
                        [gpu newBufferWithBytes:layers.bytes length:layers.length options:0] ];
    for (NSNumber* format in @[ @(MTLPixelFormatBGRA10_XR_sRGB), @(MTLPixelFormatRGBA16Float) ]) {
      id<MTLTexture> window = texture(format.unsignedIntegerValue, n);
      id<MTLTexture> eye = texture(MTLPixelFormatBGRA8Unorm_sRGB, n), display = texture(MTLPixelFormatBGRA8Unorm_sRGB, n);
      id<MTLTexture> image = texture(MTLPixelFormatRGBA8Unorm, n);
      pass(window, MTLClearColorMake(0, 0, 0, 0), fills, nil, 0);
      pass(eye, MTLClearColorMake(0.05, 0.10, 0.20, 1), nil, window, 0);
      pass(display, MTLClearColorMake(0, 0, 0, 1), nil, eye, 0);
      pass(image, MTLClearColorMake(0, 0, 0, 1), nil, [display newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm], 0);
      uint8_t* out = malloc(4 * n);
      [image getBytes:out bytesPerRow:4 * n fromRegion:MTLRegionMake2D(0, 0, n, 1) mipmapLevel:0];
      int most = 0, off = 0;
      for (NSUInteger i = 0; i < n; ++i) {
        int d = 0;
        for (int k = 0; k < 3; ++k) d = MAX(d, abs(out[4 * i + k] - rows[i][9 + k].intValue));
        most = MAX(most, d), off += d > 0;
        if (d > 1)
          ++failures, printf("  %s: %d %d %d for %s %s %s\n", rows[i][0].UTF8String, out[4 * i], out[4 * i + 1], out[4 * i + 2],
                             rows[i][9].UTF8String, rows[i][10].UTF8String, rows[i][11].UTF8String);
      }
      printf("window format %lu: %d patches off by one or more, the most %d of 255\n", format.unsignedLongValue, off, most);
      free(out);
    }
    // An edge: half way between a black and a white texel of a window.
    const float edge[8] = {0, 0, 0, 1, 1, 1, 1, 1};
    id<MTLTexture> two = texture(MTLPixelFormatBGRA10_XR_sRGB, 2), eye = texture(MTLPixelFormatBGRA8Unorm_sRGB, 2);
    pass(two, MTLClearColorMake(0, 0, 0, 0), @[ [gpu newBufferWithBytes:edge length:sizeof edge options:0] ], nil, 0);
    pass(eye, MTLClearColorMake(0, 0, 0, 1), nil, two, 0.5);
    uint8_t out[8];
    [eye getBytes:out bytesPerRow:8 fromRegion:MTLRegionMake2D(0, 0, 2, 1) mipmapLevel:0];
    printf("half way between black and white in a window: %d (of the light: 188; of the codes: 127)\n", out[0]);
    return failures != 0;
  }
}

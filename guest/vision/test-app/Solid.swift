// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test's first page: a lit ring drawn with Metal itself in an MTKView, as many apps from outside draw. Whether it shows, and at
// what pace, is below it, and in the log one line a second.
import MetalKit
import SwiftUI

/// As in Shaders.metal.
struct Pose {
  var turn: simd_float4x4
  var zoom: Float
  var shape: Float  // width by height
}

final class Drawing: NSObject, MTKViewDelegate, ObservableObject {
  static let zooms = 0.5...2.0
  @Published private(set) var rate = 0
  @Published private(set) var total = 0
  @Published private(set) var lost = 0
  @Published private(set) var why: String?
  @Published private(set) var taps = 0
  @Published var zoom = 1.0
  let device = MTLCreateSystemDefaultDevice()
  private var queue: MTLCommandQueue?
  private var pipeline: MTLRenderPipelineState?
  private var nearer: MTLDepthStencilState?
  private var turn = simd_quatf(angle: 0.9, axis: [1, 0, 0])
  private var held = false
  private var second = 0.0, before = 0.0
  // The main thread's: frames asked of us, done by the GPU, failed there, without a drawable.
  private var asked = 0, done = 0, failed = 0, without = 0, doneBefore = 0

  override init() {
    super.init()
    guard let device else {
      broken("no Metal device")
      return
    }
    queue = device.makeCommandQueue()
    do {
      let library = try device.makeDefaultLibrary(bundle: .main)
      let wanted = MTLRenderPipelineDescriptor()
      wanted.vertexFunction = library.makeFunction(name: "ringAt")
      wanted.fragmentFunction = library.makeFunction(name: "ringLit")
      wanted.colorAttachments[0].pixelFormat = .bgra8Unorm_srgb
      wanted.depthAttachmentPixelFormat = .depth32Float
      pipeline = try device.makeRenderPipelineState(descriptor: wanted)
      let depth = MTLDepthStencilDescriptor()
      depth.depthCompareFunction = .less
      depth.isDepthWriteEnabled = true
      nearer = device.makeDepthStencilState(descriptor: depth)
      Log.say("device \(device.name), the pipeline is made")
    } catch {
      broken("no pipeline: \(error)")
    }
  }

  private func broken(_ s: String) {
    why = s
    Log.say(s)
  }

  func tapped() {
    taps += 1
    Log.say("tap \(taps)")
  }

  /// The page is there again: the time without it is no slow second.
  func shown() {
    second = Log.now
    before = second
    doneBefore = done
  }

  /// By a drag, in points.
  func drag(_ by: CGSize) {
    let far = Float(hypot(by.width, by.height))
    guard far > 0 else { return }
    turn = (simd_quatf(angle: far / 150, axis: [Float(by.height) / far, Float(by.width) / far, 0]) * turn).normalized
    held = true
  }
  func letGo() { held = false }

  func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) { Log.say("size \(Int(size.width))x\(Int(size.height))") }

  func draw(in view: MTKView) {
    asked += 1
    let now = Log.now
    if now - second >= 1 {
      rate = Int((Double(done - doneBefore) / (now - second)).rounded())
      total = done
      lost = failed + without
      Log.say("\(done) frames done, \(rate) a second, asked \(asked), failed \(failed), no drawable \(without)")
      second = now
      doneBefore = done
    }
    // It turns by itself, so a picture that stands still shows itself.
    if !held { turn = (simd_quatf(angle: Float(min(now - before, 0.1)) * 0.6, axis: [0, 1, 0]) * turn).normalized }
    before = now
    guard let pipeline, let nearer, let queue else { return }
    guard let pass = view.currentRenderPassDescriptor, let drawable = view.currentDrawable, let buffer = queue.makeCommandBuffer(),
      let encoder = buffer.makeRenderCommandEncoder(descriptor: pass)
    else {
      without += 1
      return
    }
    let size = view.drawableSize
    var pose = Pose(turn: simd_float4x4(turn), zoom: Float(zoom), shape: Float(size.width / max(size.height, 1)))
    encoder.setRenderPipelineState(pipeline)
    encoder.setDepthStencilState(nearer)
    encoder.setVertexBytes(&pose, length: MemoryLayout<Pose>.stride, index: 0)
    encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 96 * 32 * 6)
    encoder.endEncoding()
    buffer.present(drawable)
    buffer.addCompletedHandler { b in
      let ok = b.status == .completed, why = b.error
      DispatchQueue.main.async {
        if ok { self.done += 1 } else { self.failed += 1 }
        if !ok, self.failed == 1 { self.broken("a frame failed: \(String(describing: why))") }
      }
    }
    buffer.commit()
  }
}

struct MetalView: UIViewRepresentable {
  let drawing: Drawing
  func makeUIView(context: Context) -> MTKView {
    let v = MTKView(frame: .zero, device: drawing.device)
    v.colorPixelFormat = .bgra8Unorm_srgb
    v.depthStencilPixelFormat = .depth32Float
    v.clearColor = MTLClearColor(red: 0.01, green: 0.04, blue: 0.05, alpha: 1)
    v.delegate = drawing
    drawing.shown()
    return v
  }
  func updateUIView(_ v: MTKView, context: Context) {}
}

struct SolidPage: View {
  @ObservedObject var drawing: Drawing
  @State private var last = CGSize.zero
  @State private var zoomBefore: Double?

  var body: some View {
    VStack(spacing: 20) {
      MetalView(drawing: drawing)
        .clipShape(RoundedRectangle(cornerRadius: 24))
        .contentShape(Rectangle())
        .gesture(
          DragGesture(minimumDistance: 1)
            .onChanged { g in
              drawing.drag(CGSize(width: g.translation.width - last.width, height: g.translation.height - last.height))
              last = g.translation
            }
            .onEnded { _ in
              last = .zero
              drawing.letGo()
            }
        )
        .simultaneousGesture(
          MagnifyGesture()
            .onChanged { g in
              let from = zoomBefore ?? drawing.zoom
              zoomBefore = from
              drawing.zoom = min(max(from * g.magnification, Drawing.zooms.lowerBound), Drawing.zooms.upperBound)
            }
            .onEnded { _ in zoomBefore = nil }
        )
      Text("solid.rate \(drawing.rate) \(drawing.total) \(drawing.lost)").font(.title3).monospacedDigit()
      if let why = drawing.why { Text(verbatim: why).foregroundStyle(.red).lineLimit(3) }
      HStack(spacing: 24) {
        Label("solid.zoom", systemImage: "plus.magnifyingglass")
        Slider(value: $drawing.zoom, in: Drawing.zooms)
        Button("solid.taps \(drawing.taps)") { drawing.tapped() }.monospacedDigit()
      }
      Text("solid.how").font(.callout).foregroundStyle(.secondary)
    }
    .padding([.horizontal, .bottom], 32)
  }
}

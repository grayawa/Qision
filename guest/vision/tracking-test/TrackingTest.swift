// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: a visionOS app that shows and measures what comes out of ARKit (docs/vision/tracking.md). It asks
// through the public interface, as any app does: the head's pose, one world anchor, both hands. visionOS asks the user
// for permission. It draws a dot on each joint and one at the anchor, and writes numbers (Meter.swift).
import ARKit
import Combine
import QuartzCore
import RealityKit
import SwiftUI

let jointNames: [HandSkeleton.JointName] = [
  .wrist, .thumbKnuckle, .thumbIntermediateBase, .thumbIntermediateTip, .thumbTip,
  .indexFingerMetacarpal, .indexFingerKnuckle, .indexFingerIntermediateBase, .indexFingerIntermediateTip, .indexFingerTip,
  .middleFingerMetacarpal, .middleFingerKnuckle, .middleFingerIntermediateBase, .middleFingerIntermediateTip, .middleFingerTip,
  .ringFingerMetacarpal, .ringFingerKnuckle, .ringFingerIntermediateBase, .ringFingerIntermediateTip, .ringFingerTip,
  .littleFingerMetacarpal, .littleFingerKnuckle, .littleFingerIntermediateBase, .littleFingerIntermediateTip, .littleFingerTip,
  .forearmWrist, .forearmArm,
]

/// The two sessions: one for the head and the anchor, one for the hands, because ARKit stops all of a session when one
/// of its providers fails.
final class Tracking: @unchecked Sendable {
  let meter = Meter()
  private var tasks: [Task<Void, Never>] = []
  private var sessions: [ARKitSession] = []
  private var world: WorldTrackingProvider?
  private var anchor: WorldAnchor?
  private var before = SharedWith()

  @MainActor func start() {
    guard tasks.isEmpty else { return }
    before = shared_now()
    Log.shared.say("start: world tracking \(WorldTrackingProvider.isSupported ? "supported" : "NOT supported"), hands \(HandTrackingProvider.isSupported ? "supported" : "NOT supported")")
    let worldSession = ARKitSession(), handSession = ARKitSession()
    let world = WorldTrackingProvider(), hands = HandTrackingProvider()
    self.world = world
    sessions = [worldSession, handSession]
    for (name, session) in [("world", worldSession), ("hands", handSession)] {
      tasks.append(Task.detached { await self.watch(session, name) })
    }
    tasks.append(Task.detached { await self.run(worldSession, world, "world", WorldTrackingProvider.requiredAuthorizations) })
    tasks.append(Task.detached { await self.run(handSession, hands, "hands", HandTrackingProvider.requiredAuthorizations) })
    tasks.append(Task.detached { await self.follow(hands) })
    tasks.append(Task.detached { await self.ask(world) })
    tasks.append(Task.detached { await self.stay(world) })
    tasks.append(Task.detached { await self.count() })
  }

  @MainActor func stop() {
    sessions.forEach { $0.stop() }
    tasks.forEach { $0.cancel() }
    sessions = []
    tasks = []
    world = nil
    anchor = nil
    Log.shared.say("stop")
  }

  private func run(_ session: ARKitSession, _ provider: any DataProvider, _ name: String, _ wants: [ARKitSession.AuthorizationType]) async {
    let asked = CACurrentMediaTime()
    let had = await session.queryAuthorization(for: wants)
    Log.shared.say("\(name): permission before: \(wants.isEmpty ? "none needed" : had.map { "\($0.key) \($0.value)" }.joined(separator: ", "))")
    let got = await session.requestAuthorization(for: wants)
    if !wants.isEmpty { Log.shared.say("\(name): permission: \(got.map { "\($0.key) \($0.value)" }.joined(separator: ", "))") }
    do {
      try await session.run([provider])
      Log.shared.say(String(format: "%@: the session runs, %.0f ms after it was asked for", name, (CACurrentMediaTime() - asked) * 1000))
    } catch {
      Log.shared.say("\(name): the session FAILED: \(error)")
    }
  }

  private func watch(_ session: ARKitSession, _ name: String) async {
    for await event in session.events {
      switch event {
      case .authorizationChanged(let type, let status): Log.shared.say("\(name): \(type) is now \(status)")
      case .dataProviderStateChanged(_, let state, let error): Log.shared.say("\(name): the provider is \(state)\(error.map { ": \($0)" } ?? "")")
      @unknown default: Log.shared.say("\(name): another event")
      }
    }
  }

  private func follow(_ hands: HandTrackingProvider) async {
    for await update in hands.anchorUpdates {
      let hand = update.anchor
      var seen = HandSeen()
      seen.tracked = hand.isTracked && update.event != .removed
      if let skeleton = hand.handSkeleton {
        for name in jointNames {
          let joint = skeleton.joint(name)
          seen.joints.append(hand.originFromAnchorTransform * joint.anchorFromJointTransform)
          seen.known.append(joint.isTracked)
        }
      }
      meter.hand(hand.chirality == .left ? 0 : 1, seen, at: update.timestamp)
    }
  }

  private func ask(_ world: WorldTrackingProvider) async {
    while !Task.isCancelled {
      if world.state == .running {
        let device = world.queryDeviceAnchor(atTimestamp: CACurrentMediaTime())
        meter.device(device?.originFromAnchorTransform, state: device.map { "\($0.trackingState)" } ?? "")
        if anchor == nil, let device, device.trackingState == .tracked { await place(world, before: device.originFromAnchorTransform) }
      }
      try? await Task.sleep(for: .milliseconds(5))
    }
  }

  /// One anchor, a metre ahead of the wearer.
  private func place(_ world: WorldTrackingProvider, before head: simd_float4x4) async {
    var ahead = -simd_make_float3(head.columns.2)
    ahead.y = 0
    guard simd_length(ahead) > 0.1 else { return }
    var at = matrix_identity_float4x4
    at.columns.3 = simd_make_float4(simd_make_float3(head.columns.3) + simd_normalize(ahead), 1)
    let new = WorldAnchor(originFromAnchorTransform: at)
    anchor = new
    let asked = CACurrentMediaTime()
    do {
      try await world.addAnchor(new)
      Log.shared.say(String(format: "anchor: added after %.0f ms", (CACurrentMediaTime() - asked) * 1000))
    } catch {
      Log.shared.say("anchor: FAILED: \(error)")
    }
  }
  private func stay(_ world: WorldTrackingProvider) async {
    for await update in world.anchorUpdates {
      if update.anchor.id != anchor?.id {  // of an earlier start: this app has only one
        try? await world.removeAnchor(forID: update.anchor.id)
        continue
      }
      if update.event == .removed { Log.shared.say("anchor: removed") }
      meter.anchor(update.anchor.originFromAnchorTransform, tracked: update.anchor.isTracked, new: update.event == .added)
    }
  }

  private func count() async {
    var n = 0
    while !Task.isCancelled {
      try? await Task.sleep(for: .seconds(1))
      if Task.isCancelled { break }
      meter.report()
      n += 1
      if n == 10 {
        let now = shared_now()
        Log.shared.say("shared with other processes since the start: \(now.regions - before.regions) more regions, \(now.writable - before.writable) of them writable, \((Int64(now.bytes) - Int64(before.bytes)) / 1024) KB, \((Int64(now.writable_bytes) - Int64(before.writable_bytes)) / 1024) KB writable; \(now.send_rights - before.send_rights) more ports")
      }
    }
  }
}

struct Dots: View {
  let tracking: Tracking
  @State private var held: EventSubscription?

  var body: some View {
    RealityView { content in
      let ball = MeshResource.generateSphere(radius: 0.005)
      let colours: [UIColor] = [.cyan, .orange]
      let dots = (0..<2).map { side in
        jointNames.indices.map { j in
          let dot = ModelEntity(mesh: ball, materials: [UnlitMaterial(color: j >= 25 ? .gray : colours[side])])
          dot.isEnabled = false
          content.add(dot)
          return dot
        }
      }
      let mark = ModelEntity(mesh: .generateSphere(radius: 0.02), materials: [UnlitMaterial(color: .magenta)])
      mark.isEnabled = false
      content.add(mark)
      held = content.subscribe(to: SceneEvents.Update.self) { _ in
        let now = tracking.meter.drawn()
        for side in 0..<2 {
          let seen = now.hands[side]
          for (j, dot) in dots[side].enumerated() {
            dot.isEnabled = seen.tracked && j < seen.joints.count
            if dot.isEnabled { dot.position = simd_make_float3(seen.joints[j].columns.3) }
          }
        }
        mark.isEnabled = now.anchor != nil
        if let at = now.anchor { mark.position = simd_make_float3(at.columns.3) }
      }
    }
    .onAppear { tracking.start() }
    .onDisappear { tracking.stop() }
  }
}

struct Panel: View {
  let tracking: Tracking
  @Environment(\.openImmersiveSpace) private var open
  @Environment(\.dismissImmersiveSpace) private var dismiss
  @State private var on = false
  @State private var lines: [String] = []
  @State private var trying = false
  private let tick = Timer.publish(every: 0.5, on: .main, in: .common).autoconnect()

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      HStack {
        Button(on ? "Stop" : "Start") { Task { await turn(!on) } }
        Button("Try what is not allowed") {
          trying = true
          Task.detached {
            Log.shared.say("refusals: begin")
            if let file = Log.shared.file { refusals_run(file, 20) }
            Log.shared.say("refusals: end")
            await MainActor.run { trying = false }
          }
        }.disabled(trying)
      }
      Text(lines.joined(separator: "\n")).font(.system(size: 13, design: .monospaced)).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    }
    .padding(24)
    .onReceive(tick) { _ in lines = Log.shared.last }
    .task { await turn(true) }
  }

  private func turn(_ to: Bool) async {
    if to {
      let result = await open(id: "dots")
      Log.shared.say("the space: \(result)")
      if case .opened = result { on = true }
    } else {
      await dismiss()
      on = false
    }
  }
}

struct TrackingTest: App {
  private let tracking = Tracking()
  var body: some SwiftUI.Scene {
    WindowGroup { Panel(tracking: tracking) }.defaultSize(width: 1100, height: 700)
    ImmersiveSpace(id: "dots") { Dots(tracking: tracking) }.immersionStyle(selection: .constant(.mixed), in: .mixed)
  }
}

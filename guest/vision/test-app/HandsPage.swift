// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test: both hands as ARKit gives them to any app that the wearer allows them (docs/vision/tracking.md, "The hands"). It gives
// them only while the app has an immersive space open. Where the joints are goes to no log and no file: they are drawn, and that is all.
import ARKit
import RealityKit
import SwiftUI

@MainActor final class Hands: ObservableObject {
  static let space = "hands"
  enum Permission: String { case notAsked, allowed, refused }
  struct Hand {
    fileprivate(set) var tracked = false
    fileprivate(set) var rate = 0  // updates in the last second
    fileprivate(set) var pinches = 0
    fileprivate var updates = 0
    fileprivate var pinch = PinchCounter()
  }
  @Published private(set) var permission = Permission.notAsked { didSet { if permission != oldValue { Log.say("hands: \(permission)") } } }
  /// Waiting: visionOS has not begun yet, or the app is not the one in front.
  enum Provider: String { case stopped, waiting, runs }
  @Published private(set) var running = Provider.stopped { didSet { if running != oldValue { Log.say("hands: the provider: \(running)") } } }
  @Published private(set) var shown = [Hand(), Hand()]  // left, right
  @Published private(set) var why: String?
  @Published private(set) var open = false { didSet { if open != oldValue { Log.say(open ? "hands: the space is open" : "hands: the space is closed") } } }
  @Published var asked: Date?  // for the space, until it is there
  var wanted = false  // the page is there and its button was pressed
  private(set) var world: WorldTrackingProvider?
  private(set) var provider: HandTrackingProvider?
  private var sessions: [ARKitSession] = []
  private var tasks: [Task<Void, Never>] = []
  private var now = [Hand(), Hand()]

  func look() async { take(await ARKitSession().queryAuthorization(for: [.handTracking])) }
  /// visionOS asks the wearer, once; after that it answers by itself.
  func ask() async -> Bool {
    why = nil
    take(await ARKitSession().requestAuthorization(for: [.handTracking]))
    return permission == .allowed
  }
  private func take(_ all: [ARKitSession.AuthorizationType: ARKitSession.AuthorizationStatus]) {
    switch all[.handTracking] {
    case .allowed: permission = .allowed
    case .denied: permission = .refused
    default: permission = .notAsked
    }
  }

  func failed(_ s: String) {
    Log.say("hands: failed")
    why = s
  }

  /// The space is there.
  func start() {
    stop()
    why = nil
    asked = nil
    open = true
    now = [Hand(), Hand()]
    shown = now
    guard HandTrackingProvider.isSupported else { return failed(String(localized: "hands.unsupported")) }
    // Two sessions, for ARKit stops all of one when a provider of it fails. The world is only for where the balls go.
    let hands = HandTrackingProvider(), session = ARKitSession(), world = WorldTrackingProvider(), worldSession = ARKitSession()
    provider = hands
    self.world = world
    sessions = [session, worldSession]
    // What was on its way already when its task was ended must not be shown: hence `isCancelled`.
    tasks = [
      Task { [weak self] in
        for await event in session.events where !Task.isCancelled { self?.heard(event) }
      },
      Task { [weak self] in
        do { try await session.run([hands]) } catch { if !Task.isCancelled { self?.failed(error.localizedDescription) } }
      },
      Task { try? await worldSession.run([world]) },
      Task { [weak self] in
        for await update in hands.anchorUpdates where !Task.isCancelled { self?.came(update.anchor, there: update.event != .removed) }
      },
      Task { [weak self] in
        var last = Log.now, n = 0
        while (try? await Task.sleep(for: .seconds(1))) != nil, !Task.isCancelled {
          let at = Log.now
          self?.count(at - last)
          last = at
          n += 1
          if n % 10 == 0 { self?.note() }
        }
      },
    ]
  }

  func stop() {
    sessions.forEach { $0.stop() }
    tasks.forEach { $0.cancel() }
    sessions = []
    tasks = []
    provider = nil
    world = nil
    running = .stopped
    open = false
    for i in 0..<2 { (shown[i].tracked, shown[i].rate) = (false, 0) }
  }

  func placed() {
    world = nil
    if sessions.count > 1 { sessions.removeLast().stop() }
  }

  private func heard(_ event: ARKitSession.Event) {
    switch event {
    case .authorizationChanged(let type, let status): if type == .handTracking { take([type: status]) }
    case .dataProviderStateChanged(_, let state, let error):
      follow(state)
      if let error { failed(error.localizedDescription) }
    @unknown default: break
    }
  }

  private func follow(_ state: DataProviderState?) {
    switch state {
    case .running: running = .runs
    case .initialized, .paused: running = .waiting
    default: running = .stopped
    }
  }

  private func came(_ hand: HandAnchor, there: Bool) {
    let i = hand.chirality == .left ? 0 : 1, tracked = there && hand.isTracked
    now[i].updates += 1
    var apart: Float?
    if tracked, let s = hand.handSkeleton {
      apart = simd_distance(s.joint(.thumbTip).anchorFromJointTransform.columns.3, s.joint(.indexFingerTip).anchorFromJointTransform.columns.3)
    }
    now[i].pinch.see(apart)
    now[i].pinches = now[i].pinch.count
    // The window is made anew only for what the wearer can see.
    if tracked != shown[i].tracked || now[i].pinches != shown[i].pinches {
      now[i].tracked = tracked
      shown[i] = now[i]
    }
  }

  private func count(_ seconds: Double) {
    follow(provider?.state)
    for i in 0..<2 {
      now[i].rate = Int((Double(now[i].updates) / seconds).rounded())
      if now[i].updates == 0 { now[i].tracked = false }
      now[i].updates = 0
      shown[i] = now[i]
    }
  }
  private func note() { Log.say("hands: \(now.map { "\($0.tracked ? "tracked" : "not there"), \($0.rate) a second, \($0.pinches) pinches" }.joined(separator: "; "))") }
}

struct HandsPage: View {
  @ObservedObject var hands: Hands
  @Environment(\.openImmersiveSpace) private var openSpace
  @Environment(\.dismissImmersiveSpace) private var dismissSpace
  @Environment(\.scenePhase) private var phase
  @State private var busy = false

  var body: some View {
    Form {
      Section {
        Text("hands.what")
        if hands.open {
          Button("hands.close", systemImage: "xmark") { Task { await close() } }
        } else {
          Button("hands.open", systemImage: "hand.raised.fingers.spread") { Task { await open() } }.disabled(busy)
        }
        if let since = hands.asked {
          TimelineView(.periodic(from: since, by: 1)) { t in
            let seconds = max(0, Int(t.date.timeIntervalSince(since)))
            Text(seconds < 10 ? "volume.waiting \(seconds)" : "volume.missing \(seconds)").monospacedDigit()
              .foregroundStyle(seconds < 10 ? Color.secondary : Color.orange)
          }
        }
        if let why = hands.why { Text("hands.failed \(why)").foregroundStyle(.red) }
      }
      Section {
        LabeledContent("hands.permission") { Text(LocalizedStringKey("hands." + hands.permission.rawValue)) }
        LabeledContent("hands.provider") { Text(LocalizedStringKey("hands." + hands.running.rawValue)) }
        row("hands.left", hands.shown[0], .teal)
        row("hands.right", hands.shown[1], .orange)
      } footer: {
        Text(hands.permission == .refused ? "hands.where" : "hands.private")
      }
    }
    .task { await hands.look() }
    .onDisappear { Task { await close() } }
    // Its window was closed: the page may stay for a while.
    .onChange(of: phase) { _, now in
      if now == .background { Task { await close() } }
      if now == .active { Task { await hands.look() } }  // back from Settings
    }
  }

  private func row(_ name: LocalizedStringKey, _ hand: Hands.Hand, _ colour: Color) -> some View {
    LabeledContent {
      VStack(alignment: .trailing) {
        Text(hand.tracked ? "hands.tracked \(hand.rate)" : "hands.untracked")
        Text("hands.pinches \(hand.pinches)")
      }
      .monospacedDigit()
    } label: {
      Label { Text(name) } icon: { Image(systemName: "circle.fill").foregroundStyle(colour) }
    }
  }

  private func open() async {
    busy = true
    defer { busy = false }
    hands.wanted = true
    guard await hands.ask() else {
      if hands.permission == .notAsked { hands.failed(String(localized: "hands.noQuestion")) }
      return
    }
    guard hands.wanted else { return }
    hands.asked = .now
    let result = await openSpace(id: Hands.space)
    hands.asked = nil
    if case .opened = result {
      if !hands.wanted { await dismissSpace() }  // the page was left meanwhile
    } else {
      hands.failed(String(localized: "hands.noSpace"))
    }
  }
  private func close() async {
    hands.wanted = false
    guard hands.open else { return }
    busy = true
    defer { busy = false }
    hands.stop()
    await dismissSpace()
  }
}

/// One hand: a small ball at each joint and a stick to the joint before it. Grey is what ARKit says it did not see itself.
@MainActor private final class Bones {
  let root = Entity()
  private var dots: [HandSkeleton.JointName: ModelEntity] = [:]
  private var sticks: [HandSkeleton.JointName: ModelEntity] = [:]
  private var before: [HandSkeleton.JointName: HandSkeleton.JointName] = [:]
  private var grey: Set<HandSkeleton.JointName> = []
  private let seen: UnlitMaterial
  private static let guessed = UnlitMaterial(color: .gray)

  init(_ colour: UnlitMaterial.Color) {
    seen = UnlitMaterial(color: colour)
    let dot = MeshResource.generateSphere(radius: 0.006), stick = MeshResource.generateCylinder(height: 1, radius: 0.002)
    for name in HandSkeleton.JointName.allCases {
      dots[name] = ModelEntity(mesh: dot, materials: [seen])
      sticks[name] = ModelEntity(mesh: stick, materials: [seen])
      root.addChild(dots[name]!)
      root.addChild(sticks[name]!)
    }
    root.isEnabled = false
  }

  /// The tips of its fingers.
  func show(_ hand: HandAnchor?) -> [SIMD3<Float>] {
    guard let hand, hand.isTracked, let skeleton = hand.handSkeleton else {
      root.isEnabled = false
      return []
    }
    root.isEnabled = true
    let joints = skeleton.allJoints
    if before.isEmpty { for j in joints { before[j.name] = j.parentJoint?.name } }
    var at: [HandSkeleton.JointName: SIMD3<Float>] = [:]
    for j in joints { at[j.name] = simd_make_float3((hand.originFromAnchorTransform * j.anchorFromJointTransform).columns.3) }
    for j in joints {
      guard let dot = dots[j.name], let stick = sticks[j.name], let here = at[j.name] else { continue }
      dot.position = here
      if j.isTracked == grey.contains(j.name) {
        for e in [dot, stick] { e.model?.materials = [j.isTracked ? seen : Bones.guessed] }
        if j.isTracked { grey.remove(j.name) } else { grey.insert(j.name) }
      }
      let from = before[j.name].flatMap { at[$0] } ?? here, long = simd_distance(from, here)
      stick.isEnabled = long > 0.001
      if stick.isEnabled {
        stick.transform = Transform(scale: [1, long, 1], rotation: simd_quatf(from: [0, 1, 0], to: (here - from) / long), translation: (here + from) / 2)
      }
    }
    return [.thumbTip, .indexFingerTip, .middleFingerTip, .ringFingerTip, .littleFingerTip].compactMap { at[$0] }
  }
}

struct HandsSpace: View {
  @ObservedObject var hands: Hands
  @State private var held: EventSubscription?

  var body: some View {
    RealityView { content in
      let both = [Bones(.systemTeal), Bones(.systemOrange)]
      let toys = (0..<Balls.count).map { i in
        ModelEntity(mesh: .generateSphere(radius: Balls.radius), materials: [SimpleMaterial(color: Toys.colours[i], roughness: 0.3, isMetallic: false)])
      }
      for e in both.map(\.root) + toys { content.add(e) }
      for e in toys { e.isEnabled = false }
      var balls = Balls(), waited = 0.0
      held = content.subscribe(to: SceneEvents.Update.self) { event in
        let newest = hands.provider?.latestAnchors
        let tips = both[0].show(newest?.leftHand) + both[1].show(newest?.rightHand)
        if balls.at.isEmpty {
          // Before the wearer's eyes, or, should visionOS not say where they are, where those of somebody who sits would be.
          waited += event.deltaTime
          if let world = hands.world, world.state == .running, let head = world.queryDeviceAnchor(atTimestamp: CACurrentMediaTime()) {
            let m = head.originFromAnchorTransform
            balls.place(head: simd_make_float3(m.columns.3), ahead: -simd_make_float3(m.columns.2))
          } else if waited > 3 {
            balls.place(head: [0, 1.2, 0], ahead: [0, 0, -1])
          } else {
            return
          }
          hands.placed()
          for e in toys { e.isEnabled = true }
        }
        balls.step(Float(event.deltaTime), tips: tips)
        for (e, at) in zip(toys, balls.at) { e.position = at }
      }
    }
    .onAppear { hands.start() }
    .onDisappear { hands.stop() }
  }
}

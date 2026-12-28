// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test: what stands in the volume, and what can be done with it.
import RealityKit
import SwiftUI

/// A box and a ball. They have no light of their own, on purpose: how visionOS lights an app's things is to be seen on them.
@MainActor final class Toys: ObservableObject {
  static let colours: [SimpleMaterial.Color] = [.systemOrange, .systemTeal, .systemPink, .systemGreen, .systemIndigo]
  static let sizes: ClosedRange<Float> = 0.4...2.5
  /// The volume, in metres. A volume cuts off what reaches over its edges: this has room for both at their largest, however they are
  /// turned (the box's corners are then 0.22 from its middle), and 0.08 above its lower edge, where visionOS's bar for moving it is.
  static let room = SIMD3<Float>(0.8, 0.6, 0.6)
  @Published private(set) var pinched = 0
  @Published private(set) var turned = 0
  @Published private(set) var sized = 0
  let all: [ModelEntity]
  private let first: [Transform]
  private var colour: [Int] = [0, 1]
  private var lastSized = -1.0

  init() {
    let box = ModelEntity(mesh: .generateBox(size: 0.1, cornerRadius: 0.0125))
    box.collision = CollisionComponent(shapes: [.generateBox(size: [0.1, 0.1, 0.1])])
    box.position = [-0.15, 0, 0]
    box.orientation = simd_quatf(angle: .pi / 5, axis: [0, 1, 0]) * simd_quatf(angle: .pi / 7, axis: [1, 0, 0])
    let ball = ModelEntity(mesh: .generateSphere(radius: 0.05))
    ball.collision = CollisionComponent(shapes: [.generateSphere(radius: 0.05)])
    ball.position = [0.2, 0.05, 0.03]
    // A belt, or nobody would see the ball turn.
    ball.addChild(ModelEntity(mesh: .generateCylinder(height: 0.0125, radius: 0.051), materials: [SimpleMaterial(color: .white, roughness: 0.5, isMetallic: false)]))
    all = [box, ball]
    first = all.map(\.transform)
    for e in all { e.components.set([InputTargetComponent(), HoverEffectComponent()]) }
    paint()
  }

  private func paint() {
    for (i, e) in all.enumerated() {
      e.model?.materials = [SimpleMaterial(color: Toys.colours[colour[i]], roughness: i == 0 ? 0.35 : 0.2, isMetallic: i == 1)]
    }
  }

  func pinch(_ e: Entity) {
    guard let i = all.firstIndex(where: { $0 === e }) else { return }
    colour[i] = (colour[i] + 1) % Toys.colours.count
    paint()
    pinched += 1
    Log.say("volume: pinched \(pinched)")
  }

  /// By a drag, in points. Two hands also drag while they make it larger: that does not turn it.
  func turn(_ e: Entity, by: CGSize) {
    let far = Float(hypot(by.width, by.height))
    guard far > 0, !sizing else { return }
    e.orientation = (simd_quatf(angle: far / 150, axis: [Float(by.height) / far, Float(by.width) / far, 0]) * e.orientation).normalized
  }
  func turnEnded() {
    guard !sizing else { return }
    turned += 1
    Log.say("volume: turned \(turned)")
  }

  func size(_ e: Entity, _ to: Float) {
    lastSized = Log.now
    e.scale = SIMD3(repeating: min(max(to, Toys.sizes.lowerBound), Toys.sizes.upperBound))
  }
  func sizeEnded() {
    lastSized = Log.now
    sized += 1
    Log.say("volume: sized \(sized)")
  }
  private var sizing: Bool { lastSized >= 0 && Log.now - lastSized < 0.3 }

  func putBack() {
    for (e, t) in zip(all, first) { e.transform = t }
    colour = [0, 1]
    paint()
    Log.say("volume: put back")
  }
}

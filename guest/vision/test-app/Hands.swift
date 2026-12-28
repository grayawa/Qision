// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test, the page for hand tracking: what is worked out from the joints. Numbers alone, no ARKit, so that it is tested on a Mac
// (scripts/build-test-app.sh test).
import simd

/// Counts how often a thumb and an index finger meet. The ends of two fingers that touch are about a centimetre apart. Between the two
/// limits nothing changes, or one pinch at the edge would count many times.
struct PinchCounter {
  static let closed: Float = 0.015, open: Float = 0.025  // metres between the tips
  private(set) var count = 0
  private var isOpen = false  // a hand that comes into sight already pinching does not count

  /// nil: the hand is not there.
  mutating func see(_ apart: Float?) {
    guard let apart else { return isOpen = false }
    if apart > PinchCounter.open { isOpen = true }
    if apart < PinchCounter.closed, isOpen {
      isOpen = false
      count += 1
    }
  }
}

/// Balls that hang in the air. A fingertip pushes them away, and they come back by themselves, so none gets lost.
struct Balls {
  static let count = 5
  static let radius: Float = 0.04, tip: Float = 0.008  // metres
  private static let fastest: Float = 1.5
  private var home: [SIMD3<Float>] = []
  private var speed: [SIMD3<Float>] = []
  private(set) var at: [SIMD3<Float>] = []
  private(set) var pushes = 0
  private var touched: [Bool] = []

  /// Side by side, half a metre before a head at `head` that looks along `ahead`, and a little below its eyes.
  mutating func place(head: SIMD3<Float>, ahead: SIMD3<Float>) {
    var level = SIMD3(ahead.x, 0, ahead.z)
    level = simd_length(level) > 0.1 ? simd_normalize(level) : [0, 0, -1]
    let right = simd_cross(level, [0, 1, 0])
    home = (0..<Balls.count).map { i in
      let side = Float(i) - Float(Balls.count - 1) / 2
      return head + level * (0.5 - 0.02 * side * side) + right * (0.13 * side) + [0, -0.2, 0]
    }
    at = home
    speed = home.map { _ in .zero }
    touched = home.map { _ in false }
  }

  mutating func step(_ seconds: Float, tips: [SIMD3<Float>]) {
    let dt = min(max(seconds, 0.001), 0.05)
    for i in at.indices {
      speed[i] += (home[i] - at[i]) * (2 * dt)
      speed[i] *= exp(-1.2 * dt)
      at[i] += speed[i] * dt
      var touching = false
      for tip in tips {
        let way = at[i] - tip, far = simd_length(way), into = Balls.radius + Balls.tip - far
        guard into > 0 else { continue }
        touching = true
        let out = far > 0.001 ? way / far : [0, 1, 0]
        at[i] += out * into
        // As fast as the finger came, along the way out.
        let along = simd_dot(speed[i], out)
        speed[i] += out * max(0, min(into / dt, Balls.fastest) - along)
      }
      if touching, !touched[i] { pushes += 1 }
      touched[i] = touching
    }
  }
}

// SPDX-License-Identifier: GPL-3.0-or-later

// Tests what Pision Test's page for hand tracking works out from the joints (scripts/build-test-app.sh test).
import simd

var failed = 0
func check(_ what: String, _ ok: Bool) {
  if ok { return }
  print("FAILED: \(what)")
  failed += 1
}
func pinches(_ all: [Float?]) -> Int {
  var p = PinchCounter()
  all.forEach { p.see($0) }
  return p.count
}
check("two pinches", pinches([0.08, 0.01, 0.012, 0.05, 0.009, 0.06]) == 2)
check("a tremble at the edge is one", pinches([0.08, 0.014, 0.016, 0.014, 0.02, 0.013]) == 1)
check("a hand that comes pinching is none", pinches([nil, 0.01, 0.012]) == 0)
check("nor one that was lost while open", pinches([0.08, nil, 0.01, 0.05]) == 0)

var balls = Balls()
balls.step(0.011, tips: [.zero])  // before they are placed
balls.place(head: [1, 1.5, 2], ahead: [1, -0.4, 0])
let home = balls.at
check("five, ahead and below the eyes", home.count == 5 && home.allSatisfy { $0.x > 1.4 && $0.x < 1.55 && $0.y < 1.4 })
check("side by side", home[0].z < home[4].z && zip(home, home.dropFirst()).allSatisfy { simd_distance($0, $1) > 2 * Balls.radius })
for _ in 0..<90 { balls.step(1.0 / 90, tips: []) }
check("they hang still", zip(home, balls.at).allSatisfy { simd_distance($0, $1) < 1e-4 })

// A fingertip at 0.6 m/s through the middle one, as 90 pictures a second see it.
var most: Float = 0, inside = false
for i in 0..<90 {
  let tip = home[2] + [Float(i) / 90 * 0.6 - 0.2, 0, 0]
  balls.step(1.0 / 90, tips: i < 40 ? [tip] : [])
  if i < 40 { inside = inside || simd_distance(balls.at[2], tip) < Balls.radius }
  most = max(most, simd_distance(balls.at[2], home[2]))
}
check("the finger is never in it", !inside)
check("it is pushed away, \(most) m", most > 0.1 && most < 1)
check("one push", balls.pushes == 1)
check("the others stay", simd_distance(balls.at[0], home[0]) < 1e-4)
for _ in 0..<900 { balls.step(1.0 / 90, tips: []) }
check("it comes back", simd_distance(balls.at[2], home[2]) < 0.01)
balls.step(1.0 / 90, tips: [balls.at[1]])  // right in its middle
check("no nan", balls.at.allSatisfy { $0.x.isFinite && $0.y.isFinite && $0.z.isFinite })
balls.step(5, tips: [])
check("a long pause throws nothing away", balls.at.allSatisfy { simd_distance($0, home[2]) < 1 })
print(failed == 0 ? "testapphands: ok" : "testapphands: \(failed) failed")
if failed > 0 { fatalError() }

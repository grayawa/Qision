// SPDX-License-Identifier: GPL-3.0-or-later

// Tests the ARKit test app's Meter.swift on this computer: what it says of hands it is given (scripts/build-tracking-test.sh test).
import Foundation
import QuartzCore
import simd

var failed = 0
func check(_ what: String, _ ok: Bool) {
  if ok { return }
  print("FAILED: \(what)")
  failed += 1
}
func has(_ text: String) -> Bool { Log.shared.last.contains { $0.contains(text) } }

/// Made-up hands of a moment as ARKit would give them, in another world, with one joint of the right one moved.
let turn = simd_float4x4(simd_quatf(angle: 1.1, axis: simd_normalize(simd_float3(0.2, 1, 0.1))))
func give(_ meter: Meter, _ t: Double, at time: TimeInterval, off: Float, person: Bool = false) {
  var world = turn
  world.columns.3 = simd_float4(0.5, -0.2, 0.3, 1)
  var pose = IdtrPose()
  made_up_head(made_up_time(t), &pose)
  var head = matrix_identity_float4x4
  head.columns.3 = simd_float4(pose.position.0, pose.position.1, pose.position.2, 1)
  meter.device(world * head, state: "tracked")
  for side in 0..<2 {
    var hand = IdtrHand()
    made_up_hand(made_up_time(t + (person && side == 1 ? 77 : 0)), Int32(side), &hand)
    var seen = HandSeen()
    seen.tracked = true
    withUnsafeBytes(of: &hand.joints) { raw in
      let joints = raw.bindMemory(to: IdtrJoint.self)
      for j in 0..<27 {
        var m = matrix_identity_float4x4
        let p = joints[min(j, 24) + 1].pose.position
        m.columns.3 = simd_float4(p.0, p.1 + (side == 1 && j == 9 ? off : 0), p.2, 1)
        seen.joints.append(world * m)
        seen.known.append(j < 25)
      }
    }
    meter.hand(side, seen, at: time)
  }
}

let meter = Meter()
let clock = 123.456  // the sender's clock is that much ahead
for i in 0..<90 {
  let now = CACurrentMediaTime()
  give(meter, now + 0.02 + clock, at: now + 0.02, off: i < 5 ? 0 : 0.004)
  usleep(5000)
}
let place = matrix_identity_float4x4
var moved = place
moved.columns.3.x = 0.007
meter.anchor(place, tracked: true, new: true)
meter.anchor(moved, tracked: true, new: false)
meter.report()
check("made-up hands are recognized", has("hands: made-up ones"))
let left = Log.shared.last.first { $0.contains("left hand:") } ?? "", right = Log.shared.last.first { $0.contains("right hand:") } ?? ""
check("the left hand is where it was made", left.contains("worst 0.0"))
check("the right hand's joint is off by nearly 4 mm", right.contains("worst 3."))
check("tracked", left.contains("tracked 90 of 90") && left.contains("joints 25.0"))
check("for a moment to come", left.contains("age -"))
check("the hands' place to each other and to the head", has("both hands and the head together, from the record"))
check("the head", has("head: asked 90, no answer 0") && has("state: tracked 90"))
check("the anchor", has("anchor: tracked, 2 updates, at most 7.0 mm"))

meter.device(nil, state: "")
meter.report()
check("nothing came", has("asked 1, no answer 1") && (Log.shared.last.last { $0.contains("left hand:") } ?? "").contains("0.0/s"))

let other = Meter()
give(other, 50, at: 10, off: 0, person: true)
check("a person's hands are not compared", has("not made-up ones"))
other.report()
check("and nothing is said of a distance", !(Log.shared.last.last { $0.contains("left hand:") } ?? "").contains("record"))
print(failed == 0 ? "trackingmeter: ok" : "trackingmeter: \(failed) FAILED")
exit(failed == 0 ? 0 : 1)

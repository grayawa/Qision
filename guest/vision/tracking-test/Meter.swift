// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the numbers of the ARKit test app. Everything ARKit gives comes here; once a second a line for each kind of it
// goes to the log. No position and no direction is ever written, only counts, times and distances.
import Foundation
import QuartzCore
import simd

/// The log: the app's Documents/tracking.log, its standard output, and the last lines for the window.
final class Log: @unchecked Sendable {
  static let shared = Log()
  private let lock = NSLock()
  private var lines: [String] = []
  let file: UnsafeMutablePointer<FILE>?

  private init() {
    #if os(macOS)  // its test
      let at = FileManager.default.temporaryDirectory
    #else
      let at = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    #endif
    try? FileManager.default.createDirectory(at: at, withIntermediateDirectories: true)
    file = fopen(at.appendingPathComponent("tracking.log").path, "w")
  }
  func say(_ line: String) {
    lock.lock()
    defer { lock.unlock() }
    let text = String(format: "%.3f ", CACurrentMediaTime()) + line
    lines.append(text)
    if lines.count > 24 { lines.removeFirst(lines.count - 24) }
    print(text)
    fflush(stdout)
    if let file { fputs(text + "\n", file); fflush(file) }
  }
  var last: [String] { lock.withLock { lines } }
}

/// One stream's beat, in C's memory.
final class Pulse {
  private let beat = UnsafeMutablePointer<Beat>.allocate(capacity: 1)
  init() { memset(beat, 0, MemoryLayout<Beat>.size) }
  deinit { beat.deallocate() }
  func add(_ now: TimeInterval, _ data: TimeInterval) { beat_add(beat, now, data) }
  func take(_ now: TimeInterval, _ seconds: TimeInterval) -> BeatNumbers { beat_take(beat, now, seconds) }
}

struct HandSeen {
  var joints: [simd_float4x4] = []  // in the world, 27, in ARKit's order
  var known: [Bool] = []
  var tracked = false
}

final class Meter: @unchecked Sendable {
  private let lock = NSLock()
  private var began = CACurrentMediaTime()

  // The hands, the left one first.
  private var hands = [HandSeen(), HandSeen()]
  private let handBeat = [Pulse(), Pulse()]
  private var handTracked = [0, 0], jointsKnown = [0, 0]
  private var clock: Double?  // from visionOS's seconds to those of made-up hands
  private var clockTried: TimeInterval = 0
  private var apartSum = [Double](repeating: 0, count: 3), apartWorst = [Float](repeating: 0, count: 3), apartCount = [0, 0, 0]

  // The head.
  private let headBeat = Pulse()
  private var head: simd_float4x4?
  private var headAsked = 0, headNone = 0, headStates: [String: Int] = [:]

  // The anchor.
  private var anchorPlaced: simd_float3?, anchorNow: simd_float4x4?
  private var anchorUpdates = 0, anchorTracked = false, anchorMoved: Float = 0

  func hand(_ side: Int, _ seen: HandSeen, at time: TimeInterval) {
    let now = CACurrentMediaTime()
    lock.lock()
    defer { lock.unlock() }
    hands[side] = seen
    handBeat[side].add(now, time)
    if seen.tracked { handTracked[side] += 1 }
    jointsKnown[side] += seen.known.lazy.filter { $0 }.count
    compare(side, time, now)
  }

  func device(_ pose: simd_float4x4?, state: String) {
    let now = CACurrentMediaTime()
    lock.lock()
    defer { lock.unlock() }
    headAsked += 1
    guard let pose else {
      headNone += 1
      return
    }
    headStates[state, default: 0] += 1
    if head == nil || head! != pose { headBeat.add(now, now) }  // ARKit does not tell the time of a head's pose
    head = pose
  }

  func anchor(_ at: simd_float4x4, tracked: Bool, new: Bool) {
    lock.lock()
    defer { lock.unlock() }
    anchorUpdates += 1
    anchorTracked = tracked
    anchorNow = at
    let place = simd_make_float3(at.columns.3)
    if new || anchorPlaced == nil { anchorPlaced = place }
    anchorMoved = max(anchorMoved, simd_distance(place, anchorPlaced!))
  }

  /// For the dots: what was given last.
  func drawn() -> (hands: [HandSeen], anchor: simd_float4x4?) { lock.withLock { (hands, anchorNow) } }

  private func places(_ seen: HandSeen) -> HandPlaces? {
    guard seen.tracked, seen.joints.count >= Int(kSharedJoints), !seen.known.prefix(Int(kSharedJoints)).contains(false) else { return nil }
    var out = HandPlaces()
    for j in 0..<Int(kSharedJoints) {
      let p = seen.joints[j].columns.3
      hand_places_put(&out, Int32(j), p.x, p.y, p.z)
    }
    return out
  }

  /// If these are the hands of tools/made-up-tracking.c, how far they are from where they were made for that moment.
  private func compare(_ side: Int, _ time: TimeInterval, _ now: TimeInterval) {
    guard var mine = places(hands[side]) else { return }
    if clock == nil {
      // Both hands of one moment are needed: the second one's update brings them together.
      guard side == 1, now - clockTried > 10, let left = places(hands[0]) else { return }
      clockTried = now
      var add = 0.0
      let both = [left, mine]
      let apart = find_clock(time, both, &add)
      if apart.worst < 0.01 {
        clock = add
        Log.shared.say(String(format: "hands: made-up ones, recognized with %.1f mm left", apart.worst * 1000))
      } else {
        Log.shared.say("hands: not made-up ones, so nothing to compare them with here")
      }
      return
    }
    let t = made_up_time(time + clock!)
    count(side, hand_apart(t, Int32(side), &mine))
    if side == 1, let left = places(hands[0]), let head {
      let both = [left, mine], p = head.columns.3
      count(2, all_apart(t, both, rig_v3(p.x, p.y, p.z)))
    }
  }
  private func count(_ of: Int, _ apart: Apart) {
    apartSum[of] += Double(apart.mean)
    apartWorst[of] = max(apartWorst[of], apart.worst)
    apartCount[of] += 1
  }

  /// Once a second.
  func report() {
    let now = CACurrentMediaTime()
    lock.lock()
    defer { lock.unlock() }
    let seconds = now - began
    began = now
    let h = headBeat.take(now, seconds)
    let states = headStates.sorted { $0.key < $1.key }.map { "\($0.key) \($0.value)" }.joined(separator: ", ")
    Log.shared.say(String(format: "head: asked %d, no answer %d, a new pose %.1f/s, longest gap %.0f ms, state: %@", headAsked, headNone, h.rate, h.gap_ms,
                          states.isEmpty ? "none" : states))
    headAsked = 0
    headNone = 0
    headStates = [:]
    for side in 0..<2 {
      let b = handBeat[side].take(now, seconds)
      let n = max(Int(b.count), 1)
      var line = String(format: "%@ hand: %.1f/s, age %.1f ms (95 %% under %.1f), longest gap %.0f ms, back in time %d, tracked %d of %d, joints %.1f",
                        side == 0 ? "left" : "right", b.rate, b.age_ms, b.age_95_ms, b.gap_ms, b.back, handTracked[side], b.count, Double(jointsKnown[side]) / Double(n))
      if apartCount[side] > 0 { line += distance(side) }
      Log.shared.say(line)
      handTracked[side] = 0
      jointsKnown[side] = 0
    }
    if apartCount[2] > 0 { Log.shared.say("both hands and the head together" + distance(2)) }
    if anchorPlaced != nil {
      Log.shared.say(String(format: "anchor: %@, %d updates, at most %.1f mm from where it was put", anchorTracked ? "tracked" : "NOT tracked", anchorUpdates, anchorMoved * 1000))
      anchorUpdates = 0
    }
  }
  private func distance(_ of: Int) -> String {
    defer {
      apartSum[of] = 0
      apartWorst[of] = 0
      apartCount[of] = 0
    }
    return String(format: ", from the record: mean %.2f mm, worst %.2f mm", apartSum[of] / Double(apartCount[of]) * 1000, apartWorst[of] * 1000)
  }
}

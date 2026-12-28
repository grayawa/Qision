// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test: notes that are made here, through AVAudioEngine as games and music apps do it. The page counts those that visionOS says
// it played to the end, which shows a silent failure apart from a low volume.
import AVFAudio
import SwiftUI

final class Sound: ObservableObject {
  /// C major, from the middle C.
  static let notes: [(name: String, hertz: Double)] = [
    ("C", 261.63), ("D", 293.66), ("E", 329.63), ("F", 349.23), ("G", 392.00), ("A", 440.00), ("B", 493.88), ("C′", 523.25),
  ]
  private static let long = 1.2  // seconds
  @Published private(set) var asked = 0
  @Published private(set) var played = 0
  @Published private(set) var why: String?
  private let queue = DispatchQueue(label: "sound")  // the first start may take a while, which must not hold the window up
  private var engine: AVAudioEngine?
  private var voices: [(AVAudioPlayerNode, AVAudioPCMBuffer)] = []
  private var run = 0  // which start of the engine a note belongs to; on the queue

  func play(_ i: Int) {
    asked += 1
    queue.async { [self] in
      let problem = begin()
      if problem == nil {
        let (node, buffer) = voices[i]
        let from = CACurrentMediaTime(), its = run
        node.scheduleBuffer(buffer, at: nil, options: .interrupts, completionCallbackType: .dataPlayedBack) { [weak self] _ in
          // Also told of a note that was cut off: by the same one again, which is too early, or by silence(), which is another run.
          guard let self, CACurrentMediaTime() - from > Sound.long - 0.1 else { return }
          queue.async {
            guard its == self.run else { return }
            DispatchQueue.main.async { self.played += 1 }
          }
        }
        node.play()
      }
      DispatchQueue.main.async { [self] in
        if let problem, problem != why { Log.say("no sound: \(problem)") }
        why = problem
      }
    }
  }

  /// On the main thread, as every change of what the page shows: from another one SwiftUI ended the app now and then.
  @MainActor func scale() async {
    for i in Sound.notes.indices {
      play(i)
      try? await Task.sleep(nanoseconds: 260_000_000)
      if Task.isCancelled { return }
    }
  }

  /// The page is gone: nothing keeps the sound hardware awake.
  func rest() {
    Log.say("notes: \(asked) asked, \(played) played")
    queue.async { [self] in
      silence()
      engine?.stop()
    }
  }

  /// A player goes on saying that it plays when its engine has stopped, and then its play() does nothing: every later note was silent.
  private func silence() {
    run += 1
    for (node, _) in voices { node.stop() }
  }

  /// Why there is no sound, or nil.
  private func begin() -> String? {
    if engine?.isRunning == true { return nil }
    do {
      try AVAudioSession.sharedInstance().setCategory(.playback)
      try AVAudioSession.sharedInstance().setActive(true)
      if engine == nil {
        let e = AVAudioEngine()
        // Without an output the engine would end the app instead of saying so.
        guard e.outputNode.outputFormat(forBus: 0).sampleRate > 0, let format = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 1)
        else { return "no audio output" }
        var made: [(AVAudioPlayerNode, AVAudioPCMBuffer)] = []
        for note in Sound.notes {
          guard let buffer = Sound.tone(note.hertz, format) else { return "no audio buffer" }
          let node = AVAudioPlayerNode()
          e.attach(node)
          e.connect(node, to: e.mainMixerNode, format: format)
          made.append((node, buffer))
        }
        voices = made
        engine = e
      }
      silence()  // the system may have stopped the engine, too
      try engine?.start()
      return engine?.isRunning == true ? nil : "the audio engine does not run"
    } catch {
      return error.localizedDescription
    }
  }

  /// A struck string: three partials that fade.
  private static func tone(_ hertz: Double, _ format: AVAudioFormat) -> AVAudioPCMBuffer? {
    let n = Int(format.sampleRate * long)
    guard let b = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(n)), let to = b.floatChannelData?[0] else { return nil }
    b.frameLength = AVAudioFrameCount(n)
    for i in 0..<n {
      let t = Double(i) / format.sampleRate, w = 2 * Double.pi * hertz * t
      let ends = min(t / 0.005, 1) * min((long - t) / 0.05, 1)
      to[i] = Float(0.22 * ends * (sin(w) * exp(-3 * t) + 0.4 * sin(2 * w) * exp(-5 * t) + 0.15 * sin(3 * w) * exp(-8 * t)))
    }
    return b
  }
}

struct SoundPage: View {
  @ObservedObject var sound: Sound
  @State private var scale: Task<Void, Never>?

  var body: some View {
    VStack(spacing: 32) {
      HStack(spacing: 14) {
        ForEach(Sound.notes.indices, id: \.self) { i in
          Button {
            sound.play(i)
          } label: {
            Text(verbatim: Sound.notes[i].name).font(.title).frame(width: 44, height: 180 - CGFloat(i) * 10)
          }
          .buttonBorderShape(.roundedRectangle(radius: 16))
        }
      }
      Button("sound.scale", systemImage: "play.fill") {
        scale?.cancel()
        scale = Task { await sound.scale() }
      }
      Text("sound.count \(sound.asked) \(sound.played)").monospacedDigit().foregroundStyle(.secondary)
      if let why = sound.why { Text("sound.failed \(why)").foregroundStyle(.red) }
    }
    .padding(32)
    .onDisappear {
      scale?.cancel()
      sound.rest()
    }
  }
}

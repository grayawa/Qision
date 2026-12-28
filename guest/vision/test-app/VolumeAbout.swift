// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test: a second window with depth, drawn by RealityKit, and what the app keeps over a restart and an update.
import RealityKit
import SwiftUI

final class Volume: ObservableObject {
  static let window = "volume"
  @Published var asked: Date?
  @Published var toys: Toys?  // while it is open
  @Published var open = false {
    didSet {
      if open { asked = nil }
      if open != oldValue { Log.say(open ? "volume: open" : "volume: closed") }
    }
  }
}

struct VolumePage: View {
  @ObservedObject var volume: Volume
  @Environment(\.openWindow) private var openWindow
  @Environment(\.dismissWindow) private var dismissWindow

  var body: some View {
    VStack(spacing: 28) {
      Text("volume.what").multilineTextAlignment(.center).frame(maxWidth: 560)
      if volume.open {
        Button("volume.close", systemImage: "xmark") { dismissWindow(id: Volume.window) }
      } else {
        Button("volume.open", systemImage: "cube.transparent") {
          Log.say("volume: asked")
          volume.asked = .now
          openWindow(id: Volume.window)
        }
      }
      if let since = volume.asked {
        TimelineView(.periodic(from: since, by: 1)) { t in
          let seconds = max(0, Int(t.date.timeIntervalSince(since)))
          Text(seconds < 10 ? "volume.waiting \(seconds)" : "volume.missing \(seconds)").monospacedDigit()
            .foregroundStyle(seconds < 10 ? Color.secondary : Color.orange)
        }
      } else {
        Text(volume.open ? "volume.isOpen" : "volume.isClosed").foregroundStyle(.secondary)
      }
      if volume.open, let toys = volume.toys { ToysPanel(toys: toys) }
    }
    .controlSize(.extraLarge)
    .padding(32)
  }
}

/// In the app's window and not at the volume: visionOS keeps the bar that moves a volume at its lower front edge, right where an
/// ornament there would hang.
private struct ToysPanel: View {
  @ObservedObject var toys: Toys

  var body: some View {
    VStack(spacing: 20) {
      Text("volume.counts \(toys.pinched) \(toys.turned) \(toys.sized)").monospacedDigit()
      Button("volume.back", systemImage: "arrow.counterclockwise") { toys.putBack() }
    }
  }
}

struct VolumeContent: View {
  @ObservedObject var volume: Volume
  @StateObject private var toys = Toys()
  @Environment(\.scenePhase) private var phase
  // They go back by themselves also when visionOS breaks a gesture off.
  @GestureState private var dragged = CGSize.zero
  @GestureState private var sizeBefore: Float?

  var body: some View {
    RealityView { content in
      for e in toys.all { content.add(e) }
    }
    .gesture(
      DragGesture().targetedToAnyEntity()
        .updating($dragged) { g, last, _ in
          toys.turn(g.entity, by: CGSize(width: g.translation.width - last.width, height: g.translation.height - last.height))
          last = g.translation
        }
        .onEnded { _ in toys.turnEnded() }
    )
    .simultaneousGesture(
      MagnifyGesture().targetedToAnyEntity()
        .updating($sizeBefore) { g, before, _ in
          let from = before ?? g.entity.scale.x
          before = from
          toys.size(g.entity, from * Float(g.magnification))
        }
        .onEnded { _ in toys.sizeEnded() }
    )
    .simultaneousGesture(TapGesture().targetedToAnyEntity().onEnded { toys.pinch($0.entity) })
    .onAppear {
      volume.toys = toys
      volume.open = true
    }
    .onDisappear { volume.open = false }
    // Closed by its own button: the view may stay for a while.
    .onChange(of: phase) { _, now in volume.open = now != .background }
  }
}

/// The starts are kept in the app's settings and the note in a file: the two ways in which apps keep things.
final class Kept: ObservableObject {
  private static let file = Log.documents.appendingPathComponent("note.txt")
  let starts: Int
  let bytes: Int64
  @Published private(set) var why: String?
  @Published var note: String {
    didSet {
      do {
        try note.write(to: Kept.file, atomically: true, encoding: .utf8)
        why = nil
      } catch {
        why = error.localizedDescription
      }
    }
  }

  init() {
    starts = UserDefaults.standard.integer(forKey: "starts") + 1
    UserDefaults.standard.set(starts, forKey: "starts")
    note = (try? String(contentsOf: Kept.file, encoding: .utf8)) ?? ""
    var sum: Int64 = 0
    for case let url as URL in FileManager.default.enumerator(at: Bundle.main.bundleURL, includingPropertiesForKeys: [.fileSizeKey]) ?? .init() {
      sum += Int64((try? url.resourceValues(forKeys: [.fileSizeKey]))?.fileSize ?? 0)
    }
    bytes = sum
    Log.say("start \(starts), a note of \(note.count) letters")
  }
}

struct AboutPage: View {
  @ObservedObject var kept: Kept
  private let version = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "?"

  var body: some View {
    Form {
      Section {
        LabeledContent("about.starts") { Text(verbatim: "\(kept.starts)").monospacedDigit() }
        TextField("about.note", text: $kept.note)
        if let why = kept.why { Text(verbatim: why).foregroundStyle(.red) }
      } footer: {
        Text("about.keeps")
      }
      Section {
        LabeledContent("about.version") { Text(verbatim: version) }
        LabeledContent("about.size") { Text(kept.bytes, format: .byteCount(style: .file)) }
        LabeledContent("about.system") { Text(verbatim: ProcessInfo.processInfo.operatingSystemVersionString) }
      }
      Section {
        Text("about.what").foregroundStyle(.secondary)
      }
    }
  }
}

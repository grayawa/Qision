// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: "Pision Test", a small app as one from outside comes (docs/vision/apps.md). Each page is a real use of one
// thing that such an app needs, and says itself when that fails. No network, nothing of the wearer's looks. One page asks for the
// hands, draws them and keeps nothing of them.
import SwiftUI

/// Documents/pision-test.log in the app's container: new at each start, the seconds since then before each line. For the checks from
/// the computer's side. No name of a file and nothing that was typed goes into it.
enum Log {
  private static let begun = CACurrentMediaTime()
  private static let file: FileHandle? = {
    let at = documents.appendingPathComponent("pision-test.log")
    FileManager.default.createFile(atPath: at.path, contents: nil)
    return try? FileHandle(forWritingTo: at)
  }()
  static let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
  static var now: Double { -begun + CACurrentMediaTime() }
  static func say(_ s: String) { try? file?.write(contentsOf: Data(String(format: "%.1f %@\n", now, s).utf8)) }
}

enum Page: String, CaseIterable, Identifiable {
  case solid, draw, input, sound, files, volume, hands, about
  var id: Self { self }
  var name: LocalizedStringKey { LocalizedStringKey("page." + rawValue) }
  var symbol: String {
    switch self {
    case .solid: "cube"
    case .draw: "pencil.and.scribble"
    case .input: "keyboard"
    case .sound: "music.note"
    case .files: "folder"
    case .volume: "rotate.3d"
    case .hands: "hand.raised"
    case .about: "info.circle"
    }
  }
}

struct Pages: View {
  @ObservedObject var drawing: Drawing
  @ObservedObject var sketch: Sketch
  @ObservedObject var sound: Sound
  @ObservedObject var volume: Volume
  @ObservedObject var hands: Hands
  @ObservedObject var kept: Kept
  @State private var page: Page? = .solid

  var body: some View {
    NavigationSplitView {
      List(Page.allCases, selection: $page) { Label($0.name, systemImage: $0.symbol) }
        .navigationTitle("title")
    } detail: {
      let shown = page ?? .solid
      Group {
        switch shown {
        case .solid: SolidPage(drawing: drawing)
        case .draw: DrawPage(sketch: sketch)
        case .input: InputPage()
        case .sound: SoundPage(sound: sound)
        case .files: FilesPage()
        case .volume: VolumePage(volume: volume)
        case .hands: HandsPage(hands: hands)
        case .about: AboutPage(kept: kept)
        }
      }
      .navigationTitle(shown.name)
    }
  }
}

@main struct PisionTest: App {
  @StateObject private var drawing = Drawing()
  @StateObject private var sketch = Sketch()
  @StateObject private var sound = Sound()
  @StateObject private var volume = Volume()
  @StateObject private var hands = Hands()
  @StateObject private var kept = Kept()

  var body: some Scene {
    WindowGroup { Pages(drawing: drawing, sketch: sketch, sound: sound, volume: volume, hands: hands, kept: kept) }
      .defaultSize(width: 1100, height: 720)
    WindowGroup(id: Volume.window) { VolumeContent(volume: volume) }
      .windowStyle(.volumetric)
      .defaultSize(width: CGFloat(Toys.room.x), height: CGFloat(Toys.room.y), depth: CGFloat(Toys.room.z), in: .meters)
      // Beside the app's window: by itself visionOS may put it behind.
      .defaultWindowPlacement { _, context in
        context.windows.first { $0.id != Volume.window }.map { WindowPlacement(.trailing($0)) } ?? WindowPlacement()
      }
    ImmersiveSpace(id: Hands.space) { HandsSpace(hands: hands) }.immersionStyle(selection: .constant(.mixed), in: .mixed)
  }
}

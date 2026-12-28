// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: "Pision Apps" on visionOS's own Home View (docs/vision/apps.md). One window with one button, which
// asks the Android side for its page (VisionAppsActivity): PICO shows that in front of visionOS. There apps are added and
// removed, and the settings are behind it. It never asks by itself: visionOS may open an app's window again without the wearer.
import SwiftUI

/// The way to the Android side (VisionDoor.java): a file that it takes away as soon as it sees it.
enum Door {
  static let folder = "/private/var/mobile/Media/PisionApps"
  static let ask = folder + "/open"

  static func knock() -> Bool {
    let part = ask + ".part"
    unlink(part)
    let fd = open(part, O_WRONLY | O_CREAT | O_EXCL, 0o644)
    guard fd >= 0 else { return false }
    close(fd)
    return rename(part, ask) == 0
  }

  /// Whether the file is gone, within 3 s. One that nobody took is taken back.
  static func answered() async -> Bool {
    for _ in 0..<30 {
      if access(ask, F_OK) != 0 { return true }
      try? await Task.sleep(nanoseconds: 100_000_000)
    }
    unlink(ask)
    return false
  }
}

struct Page: View {
  @State private var asking = false
  @State private var failed = false

  var body: some View {
    VStack(spacing: 24) {
      Text("title").font(.extraLargeTitle2)
      Text(failed ? "failed" : "what").foregroundStyle(.secondary).multilineTextAlignment(.center)
      Button {
        asking = true
        Task {
          let opened = Door.knock() ? await Door.answered() : false
          failed = !opened
          asking = false
        }
      } label: {
        Label("open", systemImage: "square.grid.2x2").padding(.horizontal, 12)
      }
      .controlSize(.extraLarge)
      .disabled(asking)
    }
    .padding(44)
    .frame(width: 560)
    .fixedSize(horizontal: false, vertical: true)
  }
}

@main
struct PisionApps: App {
  var body: some Scene {
    WindowGroup { Page() }.windowResizability(.contentSize)
  }
}

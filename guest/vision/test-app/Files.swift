// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test: visionOS's own file picker, asked by an app from outside. When it does not come, visionOS tells the app nothing, so the
// page counts the seconds it waits and says what that means.
import SwiftUI
import UniformTypeIdentifiers

struct Words: FileDocument {
  static let readableContentTypes = [UTType.plainText]
  let data: Data
  init(_ s: String) { data = Data(s.utf8) }
  init(configuration: ReadConfiguration) throws { data = configuration.file.regularFileContents ?? Data() }
  func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper { FileWrapper(regularFileWithContents: data) }
}

struct FilesPage: View {
  enum Answer {
    case none, waiting(Date), closed, file(saved: Bool, name: String, bytes: Int64), failed(String)
  }
  @State private var answer = Answer.none
  @State private var opening = false
  @State private var saving = false
  @State private var words = Words("")

  var body: some View {
    VStack(spacing: 28) {
      HStack(spacing: 24) {
        Button("files.open", systemImage: "folder") {
          ask("open")
          opening = true
        }
        .fileImporter(isPresented: $opening, allowedContentTypes: [.item]) { came($0, saved: false) }
        Button("files.save", systemImage: "square.and.arrow.down") {
          ask("save")
          words = Words(String(localized: "files.text") + "\n\(Date.now.formatted(.iso8601))\n")
          saving = true
        }
        .fileExporter(isPresented: $saving, document: words, contentType: .plainText, defaultFilename: "Pision Test") { came($0, saved: true) }
      }
      .controlSize(.extraLarge)
      .disabled(opening || saving)
      status.multilineTextAlignment(.center).frame(maxWidth: 640, minHeight: 140, alignment: .top)
      Text("files.how").font(.callout).foregroundStyle(.secondary).multilineTextAlignment(.center).frame(maxWidth: 640)
    }
    .padding(32)
    .onChange(of: opening || saving) { _, open in
      guard !open else { return }
      // Closed. An answer comes about now; without one the wearer chose nothing.
      Task {
        try? await Task.sleep(nanoseconds: 1_000_000_000)
        if case .waiting = answer, !opening, !saving {
          answer = .closed
          Log.say("file picker: closed without a file")
        }
      }
    }
  }

  @ViewBuilder private var status: some View {
    switch answer {
    case .none: Text("files.none").foregroundStyle(.secondary)
    case .waiting(let since):
      TimelineView(.periodic(from: since, by: 1)) { t in
        let seconds = max(0, Int(t.date.timeIntervalSince(since)))
        VStack(spacing: 14) {
          Text("files.waiting \(seconds)").monospacedDigit()
          if seconds >= 10 {
            Text("files.missing").foregroundStyle(.orange)
            Button("files.stop") {
              opening = false
              saving = false
            }
          }
        }
      }
    case .closed: Text("files.closed")
    case .file(let saved, let name, let bytes):
      VStack(spacing: 8) {
        Label(saved ? "files.saved" : "files.opened", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
        Text(verbatim: name).font(.title2).lineLimit(2)
        Text(bytes, format: .byteCount(style: .file))
      }
    case .failed(let why): Text("files.failed \(why)").foregroundStyle(.red)
    }
  }

  private func ask(_ what: String) {
    answer = .waiting(.now)
    Log.say("file picker: asked to \(what)")
  }

  private func came(_ result: Result<URL, Error>, saved: Bool) {
    Task {
      do {
        let url = try result.get()
        let bytes = try await FilesPage.read(url)
        answer = .file(saved: saved, name: url.lastPathComponent, bytes: bytes)
        Log.say("file picker: \(saved ? "saved" : "opened"), \(bytes) bytes")
      } catch {
        answer = .failed(error.localizedDescription)
        Log.say("file picker: failed: \((error as NSError).domain) \((error as NSError).code)")
      }
    }
  }

  /// Its size, once its beginning could be read: a name alone would not show that the app may open it.
  private static func read(_ url: URL) async throws -> Int64 {
    try await Task.detached {
      let mine = url.startAccessingSecurityScopedResource()
      defer { if mine { url.stopAccessingSecurityScopedResource() } }
      let file = try FileHandle(forReadingFrom: url)
      defer { try? file.close() }
      _ = try file.read(upToCount: 4096)
      return Int64(try file.seekToEnd())
    }.value
  }
}

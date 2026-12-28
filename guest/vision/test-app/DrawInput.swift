// SPDX-License-Identifier: GPL-3.0-or-later

// Pision Test: drawing by hand, and the controls that most apps are made of.
import SwiftUI

final class Sketch: ObservableObject {
  struct Stroke {
    var colour: Color
    var points: [CGPoint]
  }
  static let colours: [Color] = [.black, .red, .orange, .green, .blue]
  @Published var strokes: [Stroke] = []
  @Published var colour = Sketch.colours[4]
}

struct DrawPage: View {
  @ObservedObject var sketch: Sketch
  @State private var drawing = false

  var body: some View {
    VStack(spacing: 20) {
      Canvas { context, _ in
        for s in sketch.strokes {
          context.stroke(DrawPage.path(s.points), with: .color(s.colour), style: StrokeStyle(lineWidth: 8, lineCap: .round, lineJoin: .round))
        }
      }
      .background(.white)
      .clipShape(RoundedRectangle(cornerRadius: 24))
      .contentShape(Rectangle())
      .gesture(
        DragGesture(minimumDistance: 0)
          .onChanged { g in
            if !drawing {
              drawing = true
              sketch.strokes.append(.init(colour: sketch.colour, points: []))
            }
            // "Clear" may have come in between.
            if !sketch.strokes.isEmpty { sketch.strokes[sketch.strokes.count - 1].points.append(g.location) }
          }
          .onEnded { _ in
            drawing = false
            Log.say("stroke \(sketch.strokes.count), \(sketch.strokes.last?.points.count ?? 0) points")
          }
      )
      HStack(spacing: 16) {
        ForEach(Array(zip(Sketch.colours, ["black", "red", "orange", "green", "blue"])), id: \.1) { colour, name in
          Button {
            sketch.colour = colour
          } label: {
            Circle().fill(colour).frame(width: 32, height: 32)
              .overlay { Circle().stroke(.white, lineWidth: sketch.colour == colour ? 4 : 0) }
          }
          .buttonBorderShape(.circle)
          .accessibilityLabel(Text(LocalizedStringKey("colour." + name)))
        }
        Spacer()
        Text("draw.strokes \(sketch.strokes.count)").monospacedDigit().foregroundStyle(.secondary)
        Button("draw.undo", systemImage: "arrow.uturn.backward") { _ = sketch.strokes.popLast() }
        Button("draw.clear", systemImage: "trash") { sketch.strokes = [] }
      }
      .disabled(drawing)
    }
    .padding([.horizontal, .bottom], 32)
  }

  /// Round through the middles between the points; a pinch without a move is a dot.
  static func path(_ p: [CGPoint]) -> Path {
    var r = Path()
    guard let first = p.first, let last = p.last else { return r }
    r.move(to: first)
    for (a, b) in zip(p, p.dropFirst()) { r.addQuadCurve(to: CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2), control: a) }
    r.addLine(to: last)
    return r
  }
}

struct InputPage: View {
  @State private var text = ""
  @State private var level = 50.0
  @State private var on = false
  @State private var count = 0

  var body: some View {
    Form {
      Section("input.keyboard") {
        TextField("input.type", text: $text)
        LabeledContent("input.letters") { Text(verbatim: "\(text.count)").monospacedDigit() }
      }
      Section("input.controls") {
        LabeledContent {
          Slider(value: $level, in: 0...100)
        } label: {
          Text("input.slider \(Int(level))").monospacedDigit()
        }
        Toggle(on ? "input.on" : "input.off", isOn: $on)
        Stepper(value: $count, in: -20...20) { Text("input.stepper \(count)").monospacedDigit() }
      }
      Section("input.list") {
        ForEach(1..<101) { Text("input.line \($0)").monospacedDigit() }
      }
    }
  }
}

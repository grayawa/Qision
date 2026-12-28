// SPDX-License-Identifier: GPL-3.0-or-later

// The text in a picture, read by macOS (Vision): for tools/vision_long_run.py, which has to know a
// system question when one is on the panel. One JSON line for each line of text:
// {"text": ..., "words": [[word, x, y], ...]}, a word's middle in parts of the picture from its top left.
// Usage: read_text PICTURE [left]     left: the left half only, as the panel has two eyes side by side

import CoreGraphics
import Foundation
import ImageIO
import Vision

let words = CommandLine.arguments
guard words.count > 1,
      let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: words[1]) as CFURL, nil),
      var picture = CGImageSourceCreateImageAtIndex(source, 0, nil) else {
    FileHandle.standardError.write("read_text: no picture\n".data(using: .utf8)!)
    exit(1)
}
if words.count > 2, words[2] == "left",
   let half = picture.cropping(to: CGRect(x: 0, y: 0, width: picture.width / 2, height: picture.height)) {
    picture = half
}
let request = VNRecognizeTextRequest()
request.recognitionLevel = .accurate
request.recognitionLanguages = ["en-US"]
request.usesLanguageCorrection = false
request.minimumTextHeight = 0.004  // a button's label is about a hundredth of the panel's height
try VNImageRequestHandler(cgImage: picture).perform([request])
for line in request.results ?? [] {
    guard let best = line.topCandidates(1).first else { continue }
    var found: [[Any]] = []
    for word in best.string.split(separator: " ") {
        guard let box = try? best.boundingBox(for: word.startIndex..<word.endIndex)?.boundingBox else { continue }
        found.append([String(word), box.midX, 1 - box.midY])
    }
    let row = try JSONSerialization.data(withJSONObject: ["text": best.string, "words": found])
    print(String(data: row, encoding: .utf8)!)
}

// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import Vision

guard CommandLine.arguments.count == 3 else {
    fputs("Usage: inspect-simulator-frame library|color-test SCREENSHOT\n", stderr)
    exit(2)
}

let path = CommandLine.arguments[2]
let screenshot = URL(fileURLWithPath: path)
switch CommandLine.arguments[1] {
case "library":
    let request = VNRecognizeTextRequest()
    request.recognitionLanguages = ["en-US"]
    try VNImageRequestHandler(url: screenshot).perform([request])
    let lines = (request.results ?? []).compactMap { $0.topCandidates(1).first?.string }
    print(lines.joined(separator: "\n"))
    let text = lines.joined(separator: " ").lowercased()
    // The embedded loading/logo screen, iOS Home Screen, and error alert
    // cannot satisfy the library's two independent navigation labels.
    guard !text.contains("could not start"), text.contains("all games"),
          text.contains("continue playing") || text.contains("favourites") else {
        exit(1)
    }

case "color-test":
    guard let image = NSBitmapImageRep(data: try Data(contentsOf: screenshot)) else {
        exit(2)
    }
    var dark = 0
    var light = 0
    let sampleSide = 20
    for y in 0..<sampleSide {
        for x in 0..<sampleSide {
            // The original guest fills the viewport. The center avoids the
            // virtual pad, display cutouts, and portrait/landscape letterbox.
            let pixelX = image.pixelsWide * (sampleSide + 2 * x) / (4 * sampleSide)
            let pixelY = image.pixelsHigh * (sampleSide + 2 * y) / (4 * sampleSide)
            guard let rgb = image.colorAt(x: pixelX, y: pixelY)?.usingColorSpace(.sRGB),
                  rgb.redComponent < 0.14, rgb.blueComponent > 0.78 else {
                continue
            }
            // RGB565 words 0x025F and 0x04BF from make-color-test.mjs.
            if abs(rgb.greenComponent - 18.0 / 63.0) < 0.13 { dark += 1 }
            if abs(rgb.greenComponent - 37.0 / 63.0) < 0.13 { light += 1 }
        }
    }
    let threshold = sampleSide * sampleSide / 2
    if dark > threshold { print("blue-dark") }
    else if light > threshold { print("blue-light") }
    else { exit(1) }

default:
    exit(2)
}

// Draws the app icon and writes it as a 1024 x 1024 PNG. Run by build_app.sh:
//   swift app/make_icon.swift <output.png>

import AppKit

let size = 1024.0
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size), pixelsHigh: Int(size), bitsPerSample: 8,
                           samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                           bytesPerRow: 0, bitsPerPixel: 0)!
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)

// Rounded dark tile.
let tile = NSRect(x: 100, y: 100, width: 824, height: 824)
let tilePath = NSBezierPath(roundedRect: tile, xRadius: 185, yRadius: 185)
NSGradient(starting: NSColor(white: 0.20, alpha: 1), ending: NSColor(white: 0.07, alpha: 1))!.draw(in: tilePath, angle: -90)

// A film frame with a red corner mark, and the format name underneath.
let frame = NSRect(x: 250, y: 470, width: 524, height: 300)
let framePath = NSBezierPath(roundedRect: frame, xRadius: 28, yRadius: 28)
framePath.lineWidth = 30
NSColor(white: 0.95, alpha: 1).setStroke()
framePath.stroke()
NSColor(red: 0.89, green: 0.12, blue: 0.14, alpha: 1).setFill()
NSBezierPath(ovalIn: NSRect(x: 300, y: 640, width: 84, height: 84)).fill()

let text = NSAttributedString(string: "DNG", attributes: [
    .font: NSFont.systemFont(ofSize: 190, weight: .heavy),
    .foregroundColor: NSColor(white: 0.95, alpha: 1),
    .kern: 8,
])
let textSize = text.size()
text.draw(at: NSPoint(x: (size - textSize.width) / 2, y: 215))

NSGraphicsContext.current?.flushGraphics()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))

// Sinh src/ui/macos/app.icns: cùng hình với app.ico (ô vuông bo góc xanh #1F6FEB, khung trắng chia đôi bởi một vạch dọc).
//   swift tools/make-app-icon-mac.swift
import AppKit

let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
let outIcns = root.appendingPathComponent("src/ui/macos/app.icns")
let iconset = FileManager.default.temporaryDirectory.appendingPathComponent("ExplorerPlus.iconset")
try? FileManager.default.removeItem(at: iconset)
try FileManager.default.createDirectory(at: iconset, withIntermediateDirectories: true)

func render(_ size: Int) -> Data {
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: size, pixelsHigh: size, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    let u = CGFloat(size) / 20.0   // lưới thiết kế 20×20, gốc ở góc trên trái
    func flipY(_ y: CGFloat, _ h: CGFloat) -> CGFloat { CGFloat(size) - y - h }
    NSColor(srgbRed: 0x1F / 255.0, green: 0x6F / 255.0, blue: 0xEB / 255.0, alpha: 1).setFill()
    NSBezierPath(roundedRect: NSRect(x: 0, y: 0, width: size, height: size), xRadius: 4.5 * u, yRadius: 4.5 * u).fill()
    let pw = max(1, 1.5 * u), half = pw / 2
    let fx = 4 * u, fy = 5 * u, fw = 12 * u, fh = 10 * u
    NSColor.white.setStroke()
    let frame = NSBezierPath(roundedRect: NSRect(x: fx + half, y: flipY(fy, fh) + half, width: fw - pw, height: fh - pw),
                             xRadius: 1.5 * u, yRadius: 1.5 * u)
    frame.lineWidth = pw
    frame.stroke()
    let mid = NSBezierPath()
    mid.move(to: NSPoint(x: CGFloat(size) / 2, y: flipY(fy, fh) + half))
    mid.line(to: NSPoint(x: CGFloat(size) / 2, y: flipY(fy, fh) + fh - half))
    mid.lineWidth = pw
    mid.stroke()
    NSGraphicsContext.restoreGraphicsState()
    return rep.representation(using: .png, properties: [:])!
}

for base in [16, 32, 128, 256, 512] {
    try render(base).write(to: iconset.appendingPathComponent("icon_\(base)x\(base).png"))
    try render(base * 2).write(to: iconset.appendingPathComponent("icon_\(base)x\(base)@2x.png"))
}
let p = Process()
p.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
p.arguments = ["-c", "icns", iconset.path, "-o", outIcns.path]
try p.run(); p.waitUntilExit()
try? FileManager.default.removeItem(at: iconset)
exit(p.terminationStatus)

// Renders app icon (.iconset) and menu bar template PNGs from assets/bridge60-white.svg.
// Usage: swift scripts/render-icons.swift <repo-root>
import AppKit
let root = URL(fileURLWithPath: CommandLine.arguments[1])
let svg = root.appendingPathComponent("assets/bridge60-white.svg")
guard let logo = NSImage(contentsOf: svg) else { fatalError("cannot load SVG") }
let la = logo.size.width / logo.size.height  // 180/147

func png(_ size: NSSize, scale: CGFloat = 1, _ draw: (CGRect) -> Void) -> Data {
    let px = NSSize(width: size.width * scale, height: size.height * scale)
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(px.width), pixelsHigh: Int(px.height), bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    draw(CGRect(origin: .zero, size: px))
    NSGraphicsContext.restoreGraphicsState()
    return rep.representation(using: .png, properties: [:])!
}

// App icon: dark rounded square (macOS grid: 824/1024 body), logo centred.
let iconset = root.appendingPathComponent("build/AppIcon.iconset")
try? FileManager.default.removeItem(at: iconset)
try! FileManager.default.createDirectory(at: iconset, withIntermediateDirectories: true)
for (base, scales) in [(16, [1, 2]), (32, [1, 2]), (128, [1, 2]), (256, [1, 2]), (512, [1, 2])] {
    for s in scales {
        let d = png(NSSize(width: base, height: base), scale: CGFloat(s)) { r in
            let inset = r.width * 100 / 1024
            let body = r.insetBy(dx: inset, dy: inset)
            let path = NSBezierPath(roundedRect: body, xRadius: body.width * 0.225, yRadius: body.width * 0.225)
            NSGradient(colors: [NSColor(white: 0.20, alpha: 1), NSColor(white: 0.07, alpha: 1)])!.draw(in: path, angle: -90)
            NSColor(white: 1, alpha: 0.08).setStroke(); path.lineWidth = max(1, r.width / 512); path.stroke()
            let w = body.width * 0.78, h = w / la
            logo.draw(in: CGRect(x: body.midX - w / 2 - body.width * 0.02, y: body.midY - h / 2, width: w, height: h))
        }
        let name = s == 1 ? "icon_\(base)x\(base).png" : "icon_\(base)x\(base)@2x.png"
        try! d.write(to: iconset.appendingPathComponent(name))
    }
}

// Menu bar template: logo only, black on transparent, 18 pt tall (template images are recoloured by macOS).
let res = root.appendingPathComponent("menubar/Resources")
try! FileManager.default.createDirectory(at: res, withIntermediateDirectories: true)
for s in [1, 2] {
    let h: CGFloat = 18, w = (h * la).rounded(.up)
    let d = png(NSSize(width: w, height: h), scale: CGFloat(s)) { r in
        logo.draw(in: r)
        NSColor.black.set(); r.fill(using: .sourceAtop)
    }
    try! d.write(to: res.appendingPathComponent(s == 1 ? "MenuIcon.png" : "MenuIcon@2x.png"))
}
// Logo for the status window header (white; tinted in SwiftUI).
try! png(NSSize(width: 180, height: 147), scale: 2) { r in logo.draw(in: r) }.write(to: res.appendingPathComponent("Logo@2x.png"))
print("ok")

// Linux tray app icons (linux/icons): app icon, tray icons for dark and light panels, logos.
let lin = root.appendingPathComponent("linux/icons")
try! FileManager.default.createDirectory(at: lin, withIntermediateDirectories: true)
let appIcon = NSImage(contentsOf: iconset.appendingPathComponent("icon_256x256@2x.png"))!
try! png(NSSize(width: 256, height: 256)) { r in appIcon.draw(in: r) }.write(to: lin.appendingPathComponent("bridge60.png"))
for (name, color) in [("tray-light", NSColor.white), ("tray-dark", NSColor.black)] {
    // Square canvas (tray hosts expect it), logo centred.
    try! png(NSSize(width: 64, height: 64)) { r in
        let w = r.width * 0.96, h = w / la
        let lr = CGRect(x: (r.width - w) / 2, y: (r.height - h) / 2, width: w, height: h)
        logo.draw(in: lr)
        color.set(); r.fill(using: .sourceAtop)
    }.write(to: lin.appendingPathComponent("\(name).png"))
}
for (name, color) in [("logo-light", NSColor.white), ("logo-dark", NSColor.black)] {
    try! png(NSSize(width: 180, height: 147), scale: 2) { r in logo.draw(in: r); color.set(); r.fill(using: .sourceAtop) }
        .write(to: lin.appendingPathComponent("\(name).png"))
}
print("linux icons ok")

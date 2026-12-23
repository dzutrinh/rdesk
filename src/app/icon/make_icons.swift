// Turns rdesk.svg and rdesk-small.svg into rdesk.icns (macOS) and rdesk.ico (Windows).
// Only needed after changing one of the drawings, and only works on a Mac: swift src/app/icon/make_icons.swift
import AppKit

let folder = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
func file(_ name: String) -> URL { folder.appendingPathComponent(name) }

/// How much of the picture the dark tile fills. Windows wants no margin; macOS exactly the one of Apple's
/// template, or it puts the icon on a gray tile of its own.
let macShare: CGFloat = 824 / 1024, windowsShare: CGFloat = 0.985

/// An icon of `size` pixels. The simple drawing has no margin, whatever `share` is.
func draw(_ size: Int, share: CGFloat) -> CGImage {
  let small = size <= 40
  let side = small ? CGFloat(size) : CGFloat(size) * share / macShare, corner = (CGFloat(size) - side) / 2
  let context = CGContext(data: nil, width: size, height: size, bitsPerComponent: 8, bytesPerRow: size * 4,
                          space: CGColorSpace(name: CGColorSpace.sRGB)!,
                          bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
  NSGraphicsContext.current = NSGraphicsContext(cgContext: context, flipped: false)
  NSImage(contentsOf: file(small ? "rdesk-small.svg" : "rdesk.svg"))!
    .draw(in: NSRect(x: corner, y: corner, width: side, height: side))
  return context.makeImage()!
}

func png(_ image: CGImage) -> Data { NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:])! }

func littleEndian(_ value: Int, bytes: Int) -> [UInt8] { (0..<bytes).map { UInt8(truncatingIfNeeded: value >> (8 * $0)) } }

/// The format of the small pictures in an .ico: BGRA from the bottom up, then a mask nobody uses any more.
func bitmap(_ image: CGImage) -> Data {
  let n = image.width, rep = NSBitmapImageRep(cgImage: image)
  var out = Data([40, n, n * 2].flatMap { littleEndian($0, bytes: 4) } + [1, 0, 32, 0])
  out.append(Data(count: 24))
  for y in (0..<n).reversed() {
    for x in 0..<n {
      let c = rep.colorAt(x: x, y: y)!  // without the alpha multiplied in, as Windows wants it
      for v in [c.blueComponent, c.greenComponent, c.redComponent, c.alphaComponent] { out.append(UInt8((v * 255).rounded())) }
    }
  }
  out.append(Data(count: (n + 31) / 32 * 4 * n))
  return out
}

let iconset = FileManager.default.temporaryDirectory.appendingPathComponent("rdesk.iconset")
try? FileManager.default.removeItem(at: iconset)
try! FileManager.default.createDirectory(at: iconset, withIntermediateDirectories: true)
// Nothing below 64 pixels: macOS doesn't recognize the shape of the tile there and shows a gray one around it.
// It scales the others down well.
for (name, size) in ["32x32@2x": 64, "128x128": 128, "128x128@2x": 256, "256x256@2x": 512, "512x512@2x": 1024] {
  try! png(draw(size, share: macShare)).write(to: iconset.appendingPathComponent("icon_\(name).png"))
}
let iconutil = Process()
iconutil.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
iconutil.arguments = ["-c", "icns", iconset.path, "-o", file("rdesk.icns").path]
try! iconutil.run()
iconutil.waitUntilExit()
try? FileManager.default.removeItem(at: iconset)

let sizes = [16, 20, 24, 32, 40, 48, 64, 256]
let pictures = sizes.map { size -> Data in
  let image = draw(size, share: windowsShare)
  return size == 256 ? png(image) : bitmap(image)
}
var ico = Data([0, 0, 1, 0] + littleEndian(sizes.count, bytes: 2))
var offset = 6 + 16 * sizes.count
for (size, picture) in zip(sizes, pictures) {
  ico.append(contentsOf: [UInt8(size % 256), UInt8(size % 256), 0, 0, 1, 0, 32, 0])  // 0 stands for 256
  ico.append(contentsOf: littleEndian(picture.count, bytes: 4) + littleEndian(offset, bytes: 4))
  offset += picture.count
}
for picture in pictures { ico.append(picture) }
try! ico.write(to: file("rdesk.ico"))
print("rdesk.icns, rdesk.ico: \(iconutil.terminationStatus == 0 ? "written" : "iconutil failed")")

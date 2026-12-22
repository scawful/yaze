// Run through studio_link.py, which passes one short-lived invitation on stdin.
import AppKit
import CoreImage.CIFilterBuiltins

let input = FileHandle.standardInput.readDataToEndOfFile()
let qr = CIFilter.qrCodeGenerator()
qr.message = input
qr.correctionLevel = "M"
guard input.starts(with: Data("yaze-studio:".utf8)), let result = qr.outputImage else { exit(1) }
let image = result.transformed(by: CGAffineTransform(scaleX: 4, y: 4))
let side = image.extent.width + 48
let view = NSImageView(frame: NSRect(x: 24, y: 24, width: side - 48, height: side - 48))
let bitmap = NSImage(size: image.extent.size)
bitmap.addRepresentation(NSCIImageRep(ciImage: image))
view.image = bitmap
let host = NSApplication.shared
host.setActivationPolicy(.accessory)
let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: side, height: side),
                      styleMask: [.titled, .closable], backing: .buffered, defer: false)
window.title = "Yaze · Scan in Mac & Sync → Pair project · Valid for two minutes"
window.backgroundColor = .white
window.contentView?.addSubview(view)
window.center()
window.isReleasedWhenClosed = false
let close = NotificationCenter.default.addObserver(forName: NSWindow.willCloseNotification,
    object: window, queue: .main) { _ in NSApp.terminate(nil) }
window.makeKeyAndOrderFront(nil)
host.activate(ignoringOtherApps: true)
Timer.scheduledTimer(withTimeInterval: 120, repeats: false) { _ in NSApp.terminate(nil) }
host.run()

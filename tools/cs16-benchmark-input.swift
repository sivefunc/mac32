import AppKit
import CoreGraphics
import Foundation

let arguments = CommandLine.arguments
guard arguments.count >= 2, let pid = Int32(arguments[1]) else { exit(2) }
let deadline = Date().addingTimeInterval(15)
var ready = false
while Date() < deadline {
    if let windows = CGWindowListCopyWindowInfo(.optionOnScreenOnly, kCGNullWindowID) as? [[String: Any]] {
        ready = windows.contains { window in
            guard (window[kCGWindowOwnerPID as String] as? Int32) == pid,
                  let bounds = window[kCGWindowBounds as String] as? [String: CGFloat]
            else { return false }
            return (bounds["Width"] ?? 0) > 400 && (bounds["Height"] ?? 0) > 300
        }
    }
    if ready { break }
    usleep(50000)
}
guard ready, let app = NSRunningApplication(processIdentifier: pid), app.activate() else { exit(1) }
let focusDeadline = Date().addingTimeInterval(3)
while !app.isActive && Date() < focusDeadline { usleep(50000) }
guard app.isActive else { exit(1) }
let eventSource = CGEventSource(stateID: .hidSystemState)
func key(_ code: CGKeyCode, _ down: Bool) {
    let event = CGEvent(keyboardEventSource: eventSource, virtualKey: code, keyDown: down)
    event?.flags = []
    event?.postToPid(pid)
}
if arguments.count >= 4 && arguments[2] == "--stress", let seconds = Double(arguments[3]) {
    let source = CGEventSource(stateID: .hidSystemState)
    if let windows = CGWindowListCopyWindowInfo(.optionOnScreenOnly, kCGNullWindowID) as? [[String: Any]],
       let window = windows.first(where: { ($0[kCGWindowOwnerPID as String] as? Int32) == pid && (($0[kCGWindowBounds as String] as? [String: CGFloat])?["Height"] ?? 0) > 300 }),
       let bounds = window[kCGWindowBounds as String] as? [String: CGFloat] {
        CGWarpMouseCursorPosition(CGPoint(x: (bounds["X"] ?? 0) + (bounds["Width"] ?? 0) / 2,
                                         y: (bounds["Y"] ?? 0) + (bounds["Height"] ?? 0) / 2))
    }
    let started = Date()
    var held: CGKeyCode = 13
    var tick = 0
    key(held, true)
    defer { key(13, false); key(1, false); key(15, false) }
    while Date().timeIntervalSince(started) < seconds {
        if !app.isActive {
            key(held, false); key(13, false); key(1, false); key(15, false)
            exit(1)
        }
        let next: CGKeyCode = Int(Date().timeIntervalSince(started)) % 8 < 4 ? 13 : 1
        if next != held { key(held, false); held = next; key(held, true) }
        if tick % 8 == 0 {
            // macOS/SDL maps a positive delta to MWHEELDOWN for this engine.
            CGEvent(scrollWheelEvent2Source: source, units: .line, wheelCount: 1, wheel1: 1, wheel2: 0, wheel3: 0)?.post(tap: .cghidEventTap)
        }
        if tick % 24 == 0 { key(15, true); key(15, false) }
        let position = CGEvent(source: nil)?.location ?? .zero
        for type in [CGEventType.leftMouseDown, .leftMouseUp] {
            if !arguments.contains("--no-fire") {
                CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: position, mouseButton: .left)?.post(tap: .cghidEventTap)
            }
            usleep(75000)
        }
        tick += 1
    }
} else {
    for value in arguments.dropFirst(2) {
        guard let code = CGKeyCode(value) else { exit(2) }
        key(code, true); usleep(50000); key(code, false); usleep(500000)
    }
}

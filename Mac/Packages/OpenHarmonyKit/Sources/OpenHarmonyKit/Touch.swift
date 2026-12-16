import Foundation

// uinput reports a fixed axis range independent of both window and render size.
public struct Touch: Equatable, Sendable {
    let x, y: Int
    public init(point: CGPoint, in size: CGSize) {
        func scaled(_ value: Double, _ extent: Double) -> Int {
            min(32767, max(0, Int(value * 32768 / max(extent, 1))))
        }
        x = scaled(point.x, size.width)
        y = scaled(point.y, size.height)
    }
    public var command: String { "echo P \(x) \(y) >&3" }
    public var move: String { "echo M \(x) \(y) >&3" }
    public static let release = "echo U >&3"
}

// SceneBoard claims a touch that starts on the navigation bar. Hold the
// initial press there until it resolves to Home, a tap or a horizontal drag.
public struct TouchDrag: Sendable {
    public private(set) var active = false
    private var edge: CGPoint?
    public init() {}

    public mutating func begin(_ point: CGPoint, in size: CGSize) -> [String] {
        active = true
        edge = point.y >= size.height - 16 ? point : nil
        return edge == nil ? [Touch(point: point, in: size).command] : []
    }

    public mutating func move(_ point: CGPoint, in size: CGSize) -> [String] {
        guard active else { return [] }
        if let edge {
            guard abs(point.x - edge.x) > max(12, edge.y - point.y) else { return [] }
            self.edge = nil
            return [Touch(point: edge, in: size).command, Touch(point: point, in: size).command]
        }
        return [Touch(point: point, in: size).command]
    }

    public mutating func finish(_ point: CGPoint, in size: CGSize) -> [String] {
        guard let edge else { return cancel() }
        self = TouchDrag()
        let rise = edge.y - point.y
        if rise >= 44 && rise > abs(point.x - edge.x) { return [Desktop.home] }
        return [Touch(point: edge, in: size).command, Touch.release]
    }

    public mutating func cancel() -> [String] {
        defer { self = TouchDrag() }
        return active && edge == nil ? [Touch.release] : []
    }
}

// The Mac draws the pointer immediately. Only hover can be coalesced on the
// way to the guest. A click must never overtake a queued position.
public struct HoverBuffer: Sendable {
    private var latest: Touch?
    private var pending: Touch?
    private var ticking = false
    public init() {}

    public mutating func offer(_ position: Touch?) -> Touch? {
        latest = position
        guard let position else {
            pending = nil
            return nil
        }
        if ticking {
            pending = position
            return nil
        }
        ticking = true
        return position
    }
    public mutating func tick() -> Touch? {
        if pending == nil { ticking = false }
        return flush()
    }
    public mutating func flush() -> Touch? {
        defer { pending = nil }
        return pending
    }

    // R changes the coordinate space. Follow it with M even when the pointer
    // has stopped moving, without repeating a press or an earlier drag.
    public mutating func reposition() -> Touch? {
        pending = nil
        return latest
    }
}

public struct Viewport: Equatable, Sendable {
    public let width, height: Int
    private let density: Int
    public var pixels: CGSize { CGSize(width: Double(width), height: Double(height)) }
    public init(_ size: CGSize, scale backingScale: CGFloat, metal: Bool = false) {
        // Limit both the longest edge and total memory of the guest's software buffers.
        let scale = min(backingScale, 3840 / max(1, size.width, size.height),
                        sqrt(8_294_400 / max(1, size.width * size.height)))
        // The guest's DRM timing rounds virtual monitor widths down to 8 pixels.
        // Give the renderer and the device identical dimensions at boot.
        // This guest samples native GPU buffers with the padded 64-pixel stride.
        // Match the compositor size to it so no padding reaches the desktop.
        let dx = metal ? 64 : 8
        let dy = metal ? 64 : 2
        width = max(dx, Int(size.width * scale) / dx * dx)
        height = max(dy, Int(size.height * scale) / dy * dy)
        density = min(200, max(100, Int((scale * 100).rounded())))
    }
    public var command: String { "echo R \(width) \(height) \(density) >&3" }
}

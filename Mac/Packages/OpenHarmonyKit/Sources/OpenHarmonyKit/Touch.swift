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

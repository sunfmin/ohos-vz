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
    public init(_ size: CGSize, scale backingScale: CGFloat) {
        // Limit both the longest edge and total memory of the guest's software buffers.
        let scale = min(backingScale, 3840 / max(1, size.width, size.height),
                        sqrt(8_294_400 / max(1, size.width * size.height)))
        // The guest's DRM timing rounds virtual monitor widths down to 8 pixels.
        // Give the renderer and the device identical dimensions at boot.
        width = max(8, Int(size.width * scale / 8) * 8)
        height = max(2, Int(size.height * scale / 2) * 2)
        density = min(200, max(100, Int((scale * 100).rounded())))
    }
    public var command: String { "echo R \(width) \(height) \(density) >&3" }
}

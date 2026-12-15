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
    let width, height: Int
    public init(_ size: CGSize) {
        let scale = min(1.5, 2560 / max(1, size.width, size.height))
        func pixels(_ points: Double) -> Int { max(2, Int((points * scale / 2).rounded()) * 2) }
        width = pixels(size.width)
        height = pixels(size.height)
    }
    public var command: String { "echo R \(width) \(height) >&3" }
}

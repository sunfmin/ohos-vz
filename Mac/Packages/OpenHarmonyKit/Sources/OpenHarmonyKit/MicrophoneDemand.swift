import Foundation

/// Only a Mac user action may grant the session. Guest reads expire even if
/// a guest app dies before sending its stop message.
public struct MicrophoneDemand: Sendable {
    private var enabled = false
    private var deadline: ContinuousClock.Instant?
    public init() {}

    public mutating func enable(_ value: Bool) {
        enabled = value
        deadline = nil
    }

    public mutating func receive(_ signal: Data, at now: ContinuousClock.Instant) {
        deadline = enabled && signal.last == UInt8(ascii: "R") ? now + .milliseconds(250) : nil
    }

    public func active(at now: ContinuousClock.Instant) -> Bool {
        guard enabled, let deadline else { return false }
        return now < deadline
    }
}

import Foundation

/// The serial port can deliver fragments, multiple packets or a partial guest write.
public struct SpeakerPackets: Sendable {
    public static let bytes = 256 * 2 * MemoryLayout<Int16>.size
    private static let head = Data("OHVA".utf8)
    private static let tail = Data("AVHO".utf8)
    private var pending = Data()
    public init() {}

    public mutating func receive(_ chunk: Data, play: (Data) -> Void) {
        pending.append(chunk)
        while pending.count >= Self.bytes + 8 {
            guard let start = pending.range(of: Self.head) else {
                pending = pending.suffix(3)
                return
            }
            pending.removeFirst(start.lowerBound - pending.startIndex)
            guard pending.count >= Self.bytes + 8 else { return }
            let end = start.upperBound + Self.bytes
            guard pending[end..<(end + 4)] == Self.tail else {
                pending.removeFirst()
                continue
            }
            play(pending[start.upperBound..<end])
            pending.removeFirst(Self.bytes + 8)
        }
    }
}

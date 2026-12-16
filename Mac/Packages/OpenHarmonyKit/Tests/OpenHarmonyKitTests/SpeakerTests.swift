import Foundation
import Testing
@testable import OpenHarmonyKit

@Test func audioPacketsSurviveSplitHeadersAndInterruptedWrites() {
    let pcm = Data((0..<1024).map { UInt8(truncatingIfNeeded: $0) })
    let packet = Data("OHVA".utf8) + pcm + Data("AVHO".utf8)
    var stream = SpeakerPackets()
    var received = [Data]()
    for byte in packet.prefix(587) + packet {
        stream.receive(Data([byte])) { received.append($0) }
    }
    #expect(received == [pcm])
    stream.receive(packet + packet) { received.append($0) }
    #expect(received == [pcm, pcm, pcm])
}

@Test func audioRejectsTruncatedOrInvalidFrames() {
    var stream = SpeakerPackets()
    let invalid = Data("OHVA".utf8) + Data(repeating: 0, count: 8192)
    stream.receive(invalid) { _ in Issue.record("Invalid audio reached the speakers") }
}

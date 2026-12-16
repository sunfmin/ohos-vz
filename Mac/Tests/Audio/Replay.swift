import Foundation
import OpenHarmonyKit
import Virtualization

/// Exercise a real Core Audio output queue with digital silence, without a guest or microphone.
@main struct Replay {
    static func main() async throws {
        let port = SpeakerPort()
        let serial = port.configure()
        defer {
            port.stop()
            withExtendedLifetime(serial) {}
        }
        guard let attachment = serial.attachment as? VZFileHandleSerialPortAttachment,
              let writer = attachment.fileHandleForWriting else { fatalError("Missing playback port") }
        let frame = Data("OHVA".utf8) + Data(repeating: 0, count: SpeakerPackets.bytes) + Data("AVHO".utf8)
        var sent = 0
        for count in [119, 2040, 34] {
            let start = ContinuousClock.now
            for i in 0..<count {
                let due = start + .seconds(Double(i * 256) / 44100)
                try await Task.sleep(until: due, clock: .continuous)
                try writer.write(contentsOf: frame)
                sent += 1
            }
            // Allow the output to drain and the idle timer to stop the device.
            try await Task.sleep(for: .milliseconds(1200))
            let played = port.completed.withLock { $0 }
            print("Completed \(played) of \(sent) packets")
            guard played == sent else { exit(1) }
        }
    }
}

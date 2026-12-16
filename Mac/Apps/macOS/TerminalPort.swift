import AppKit
import OpenHarmonyKit
import Virtualization

private actor TerminalWriter {
    func write(_ packets: AsyncStream<Data>, to handle: FileHandle) async {
        for await packet in packets {
            do { try handle.write(contentsOf: packet) }
            catch { break }
        }
    }
}

@MainActor
final class TerminalPort {
    private let input = Pipe()
    private let output = Pipe()
    private let packets = AsyncStream<Data>.makeStream(bufferingPolicy: .bufferingOldest(256))
    private var stream = Terminal()
    private var copyDeadline: Date?
    private(set) var active = false
    var focus: () -> Void = {}
    var visibilityChanged: (Bool) -> Void = { _ in }

    init() {
        let handle = input.fileHandleForWriting
        let stream = packets.stream
        Task { await TerminalWriter().write(stream, to: handle) }
    }

    deinit { packets.continuation.finish() }

    func configure() -> VZVirtioConsoleDeviceSerialPortConfiguration {
        let port = VZVirtioConsoleDeviceSerialPortConfiguration()
        port.attachment = VZFileHandleSerialPortAttachment(
            fileHandleForReading: input.fileHandleForReading, fileHandleForWriting: output.fileHandleForWriting)
        output.fileHandleForReading.readabilityHandler = { [weak self] file in
            let chunk = file.availableData
            if chunk.isEmpty { file.readabilityHandler = nil; return }
            Task { @MainActor in self?.receive(chunk) }
        }
        return port
    }

    private func receive(_ data: Data) {
        for event in stream.receive(data) {
            switch event {
            case .focus(let enabled):
                if active != enabled { visibilityChanged(enabled) }
                active = enabled
                copyDeadline = nil
                if enabled { focus() }
            case .copy(let text):
                guard active, let deadline = copyDeadline, deadline > Date() else { continue }
                copyDeadline = nil
                NSPasteboard.general.clearContents()
                NSPasteboard.general.setString(text, forType: .string)
            }
        }
    }

    func send(_ packet: String) {
        guard active else { return }
        let data = Data((packet + "\n").utf8)
        if case .dropped = packets.continuation.yield(data) { NSSound.beep() }
    }

    func copy() {
        guard active else { return }
        copyDeadline = Date().addingTimeInterval(2)
        send("C")
    }

    func paste() {
        guard active, let text = NSPasteboard.general.string(forType: .string) else { return }
        guard let packet = Terminal.paste(text) else { NSSound.beep(); return }
        send(packet)
    }
}

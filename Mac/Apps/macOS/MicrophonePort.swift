import AudioToolbox
import OpenHarmonyKit
import Virtualization

/// Core Audio callbacks and guest demand are serialized here. No samples are persisted.
final class MicrophonePort: @unchecked Sendable {
    private let work = audioCallbacks("microphone")
    private let requests = Pipe()
    private let samples = Pipe()
    private var demand = MicrophoneDemand()
    private var recorder: AudioQueueRef?
    private var checking = false
    private var retry = ContinuousClock.now

    func configure() throws -> VZVirtioConsoleDeviceSerialPortConfiguration {
        let fd = samples.fileHandleForWriting.fileDescriptor
        guard fcntl(fd, F_SETFL, O_NONBLOCK) == 0 else { throw POSIXError(.EIO) }
        let port = VZVirtioConsoleDeviceSerialPortConfiguration()
        port.attachment = VZFileHandleSerialPortAttachment(
            fileHandleForReading: samples.fileHandleForReading, fileHandleForWriting: requests.fileHandleForWriting)
        requests.fileHandleForReading.readabilityHandler = { [weak self] file in
            let signal = file.availableData
            let now = ContinuousClock.now
            if signal.isEmpty { file.readabilityHandler = nil }
            self?.work.async { [weak self] in
                guard let self else { return }
                demand.receive(signal, at: now)
                if !demand.active(at: .now) { close(); return }
                if recorder == nil && retry <= .now { open() }
                if !checking { scheduleCheck() }
            }
        }
        return port
    }

    func enable(_ enabled: Bool) {
        work.async { [self] in
            demand.enable(enabled)
            if !enabled { close() }
        }
    }

    private func scheduleCheck() {
        checking = true
        work.asyncAfter(deadline: .now() + .milliseconds(100)) { [weak self] in
            guard let self else { return }
            if demand.active(at: .now) { scheduleCheck(); return }
            checking = false
            close()
        }
    }

    private func open() {
        retry = .now + .seconds(1)
        var format = AudioStreamBasicDescription(mSampleRate: 44100, mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
            mBytesPerPacket: 2, mFramesPerPacket: 1, mBytesPerFrame: 2, mChannelsPerFrame: 1,
            mBitsPerChannel: 16, mReserved: 0)
        var queue: AudioQueueRef?
        let result = AudioQueueNewInputWithDispatchQueue(&queue, &format, 0, work) { [weak self] queue, buffer, _, _, _ in
            guard let self, recorder == queue else { return }
            if demand.active(at: .now) {
                let fd = samples.fileHandleForWriting.fileDescriptor
                let bytes = Int(buffer.pointee.mAudioDataByteSize)
                // Keep writes within Darwin's atomic pipe limit. Drop rather than
                // buffering speech while the VM is paused or congested.
                for offset in stride(from: 0, to: bytes, by: 512) {
                    let length = min(512, bytes - offset)
                    if write(fd, buffer.pointee.mAudioData + offset, length) != length { break }
                }
            }
            AudioQueueEnqueueBuffer(queue, buffer, 0, nil)
        }
        guard result == noErr, let queue else {
            NSLog("OpenHarmony microphone unavailable (%d)", result)
            return
        }
        recorder = queue
        for _ in 0..<4 {
            var buffer: AudioQueueBufferRef?
            guard AudioQueueAllocateBuffer(queue, 1024, &buffer) == noErr, let buffer,
                  AudioQueueEnqueueBuffer(queue, buffer, 0, nil) == noErr else { close(); return }
        }
        if AudioQueueStart(queue, nil) != noErr { close() }
    }

    private func close() {
        let old = recorder
        recorder = nil
        if let old { retireAudioQueue(old) }
    }
}

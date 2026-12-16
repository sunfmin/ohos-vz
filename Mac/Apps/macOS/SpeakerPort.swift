import AudioToolbox
import OpenHarmonyKit
import Synchronization
import Virtualization

// Core Audio hands borrowed buffers back on the supplied serial queue.
// Keep input and output independent so opening one device cannot stall the other.
func audioCallbacks(_ name: String) -> DispatchQueue {
    DispatchQueue(label: "OpenHarmony." + name, qos: .userInitiated)
}

func retireAudioQueue(_ queue: AudioQueueRef) {
    // The port has cleared its handle. Callbacks reject a retired queue,
    // leaving its disposer the sole owner of this pointer.
    struct Retired: @unchecked Sendable { let ref: AudioQueueRef }
    let retired = Retired(ref: queue)
    // Disposal may wait for pending callbacks. It must run outside their
    // serial queue and accesses no live port state.
    Task.detached(priority: .userInitiated) {
        AudioQueueDispose(retired.ref, true)
    }
}

/// All playback state lives on a serial queue, never on the VM or AppKit thread.
final class SpeakerPort: @unchecked Sendable {
    private let work = audioCallbacks("playback")
    private let input = Pipe()
    private let output = Pipe()
    private var packets = SpeakerPackets()
    private var player: AudioQueueRef?
    private var free = [AudioQueueBufferRef]()
    private var started = false
    private var lastPacket = ContinuousClock.now
    private var idleCheck = false
    private static let capacity = 128
    #if DEBUG
    let completed = Mutex(0)
    #endif

    func configure() -> VZVirtioConsoleDeviceSerialPortConfiguration {
        let port = VZVirtioConsoleDeviceSerialPortConfiguration()
        port.attachment = VZFileHandleSerialPortAttachment(
            fileHandleForReading: input.fileHandleForReading, fileHandleForWriting: output.fileHandleForWriting)
        // Construct the output during boot. A cold Core Audio device can take
        // longer to open than the entire first notification.
        work.async { [self] in _ = open() }
        output.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            guard !data.isEmpty, let self else { handle.readabilityHandler = nil; return }
            work.async { [self] in packets.receive(data) { play($0) } }
        }
        return port
    }

    func stop() {
        output.fileHandleForReading.readabilityHandler = nil
        work.async { [self] in dispose() }
    }

    private func open() -> AudioQueueRef? {
        var format = AudioStreamBasicDescription(mSampleRate: 44100, mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
            mBytesPerPacket: 4, mFramesPerPacket: 1, mBytesPerFrame: 4, mChannelsPerFrame: 2,
            mBitsPerChannel: 16, mReserved: 0)
        // Leave CurrentDevice unset so Core Audio follows the system output, including Bluetooth.
        var queue: AudioQueueRef?
        let result = AudioQueueNewOutputWithDispatchQueue(&queue, &format, 0, work) { [weak self] queue, buffer in
            guard let self, player == queue else { return }
            free.append(buffer)
            #if DEBUG
            completed.withLock { $0 += 1 }
            #endif
        }
        guard result == noErr, let queue else { return nil }
        player = queue
        for _ in 0..<Self.capacity {
            var buffer: AudioQueueBufferRef?
            guard AudioQueueAllocateBuffer(queue, UInt32(SpeakerPackets.bytes), &buffer) == noErr, let buffer else {
                dispose()
                return nil
            }
            free.append(buffer)
        }
        return queue
    }

    private func play(_ bytes: Data) {
        guard let queue = player ?? open() else { return }
        guard let buffer = free.popLast() else {
            if lastPacket.duration(to: .now) > .seconds(1) { dispose() }
            return
        }
        bytes.copyBytes(to: buffer.pointee.mAudioData.assumingMemoryBound(to: UInt8.self), count: bytes.count)
        buffer.pointee.mAudioDataByteSize = UInt32(bytes.count)
        guard AudioQueueEnqueueBuffer(queue, buffer, 0, nil) == noErr else { dispose(); return }
        lastPacket = .now
        if !started && free.count <= Self.capacity - 5 {
            guard AudioQueueStart(queue, nil) == noErr else { dispose(); return }
            started = true
        }
        if !idleCheck { checkIdle() }
    }

    private func checkIdle() {
        idleCheck = true
        work.asyncAfter(deadline: .now() + .milliseconds(350)) { [weak self] in
            guard let self else { return }
            let idle = lastPacket.duration(to: .now)
            if idle < .milliseconds(350) || (free.count < Self.capacity && idle < .seconds(2)) {
                checkIdle()
                return
            }
            idleCheck = false
            guard let player else { return }
            // Never synchronously wait for a callback on the queue that delivers it.
            if free.count < Self.capacity || AudioQueueStop(player, false) != noErr { dispose() }
            started = false
        }
    }

    private func dispose() {
        let current = player
        player = nil
        if let current { retireAudioQueue(current) }
        started = false
        free.removeAll(keepingCapacity: true)
    }
}

// Run with run.sh. This isolated scanout test never opens the installed VM's disks.
import Foundation
import Metal
import Virtualization

enum Failure: Error { case metalUnavailable, invalidConversion, noVisibleFrame, deviceErrors }

// A completed command buffer alone doesn't prove there was anything on screen.
func visible(_ buffer: MTLBuffer) -> Bool {
    let samples = UnsafeRawBufferPointer(start: buffer.contents(), count: buffer.length).bindMemory(
        to: UInt32.self)
    var colors = Set<UInt32>()
    var lit = 0
    for offset in stride(from: 0, to: samples.count, by: 137) {
        let pixel = samples[offset] & 0x00ff_ffff
        if pixel != 0 { lit += 1 }
        colors.insert(pixel)
    }
    return colors.count > 32 && lit > samples.count / (137 * 20)
}

func checkConversion(_ device: MTLDevice) throws {
    guard let buffer = device.makeBuffer(length: 16, options: .storageModeShared) else {
        throw Failure.metalUnavailable
    }
    let words = buffer.contents().bindMemory(to: UInt32.self, capacity: 4)
    words[0] = 0x0012_3456
    words[1] = 0
    words[2] = 0x0078_9abc
    words[3] = 0
    var valid = false
    let target = try MetalScanout(device: device, width: 1, height: 2) { output, _, _ in
        let pixels = output.contents().assumingMemoryBound(to: UInt32.self)
        valid = pixels[0] == 0xff56_3412 && pixels[1] == 0xffbc_9a78
    }
    guard target.present(buffer, stride: 2, format: 67), valid else { throw Failure.invalidConversion }
}

@MainActor
func run() async throws {
    guard let metal = MTLCreateSystemDefaultDevice() else { throw Failure.metalUnavailable }
    try checkConversion(metal)
    let images = URL(filePath: "build/oniro/img/images", directoryHint: .isDirectory)
    let scratch = URL(filePath: CommandLine.arguments[1], directoryHint: .isDirectory)
    let loader = VZLinuxBootLoader(kernelURL: images.appending(path: "Image"))
    loader.initialRamdiskURL = images.appending(path: "ramdisk.img")
    loader.commandLine = Desktop.kernel
    let config = VZVirtualMachineConfiguration()
    config.bootLoader = loader
    config.cpuCount = 4
    config.memorySize = 4 << 30
    config.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]
    config.storageDevices = try ["updater", "system", "vendor", "userdata"].map { name in
        let readOnly = name == "system" || name == "vendor"
        let disk = (readOnly ? images : scratch).appending(path: name + ".img")
        return VZVirtioBlockDeviceConfiguration(
            attachment: try VZDiskImageStorageDeviceAttachment(url: disk, readOnly: readOnly))
    }
    let (events, sender) = AsyncStream<String>.makeStream(bufferingPolicy: .bufferingNewest(1))
    let gpu = try LocalGPU(metal: metal) { pixels, index, seconds in
        if index >= 4 && seconds > 0 && visible(pixels) {
            sender.yield("Metal frame \(index), GPU time \(seconds) s")
        }
    }
    config.customVirtioDevices = [gpu.configuration()]
    try config.validate()
    let vm = VZVirtualMachine(configuration: config)
    let clock = ContinuousClock()
    let start = clock.now
    try await vm.start()
    let timeout = Task {
        try await Task.sleep(for: .seconds(90))
        sender.finish()
    }
    var frames = events.makeAsyncIterator()
    let result = await frames.next()
    timeout.cancel()
    try await vm.stop()
    guard gpu.failed == 0 else { throw Failure.deviceErrors }
    guard let result else { throw Failure.noVisibleFrame }
    print("\(metal.name) \(gpu.width)x\(gpu.height) \(result), test duration \(start.duration(to:clock.now))")
}

do { try await run() } catch {
    print("Scanout test failed", error)
    exit(1)
}

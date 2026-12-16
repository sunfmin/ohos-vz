import Foundation
import Metal
import Virtualization

// Virtio 1.2 section 5.7, controlq. Host and guest are little-endian arm64.
@MainActor
final class LocalGPU: NSObject, @MainActor VZCustomVirtioDeviceConfigurationDelegate, @MainActor VZCustomVirtioDeviceDelegate {
    let width = 1600, height = 1000
    let metal: MTLDevice
    private let scanout: MetalScanout
    init(metal: MTLDevice, onFrame: @escaping (MTLBuffer, Int, Double) -> Void) throws {
        self.metal = metal
        scanout = try MetalScanout(device: metal, width: width, height: height, onFrame: onFrame)
    }
    private var active: UInt32 = 0
    private(set) var failed = 0
    private final class Resource {
        let width: Int, height: Int
        let pixels: MTLBuffer
        let format: UInt32
        var pages = [VZGuestMemoryMapping]()
        init(_ width: Int, _ height: Int, _ format: UInt32, _ pixels: MTLBuffer) {
            self.width = width
            self.height = height
            self.pixels = pixels
            self.format = format
        }
    }
    private var resources = [UInt32: Resource]()
    func configuration() -> VZCustomVirtioDeviceConfiguration {
        let gpu = VZCustomVirtioDeviceConfiguration()
        gpu.deviceID = 16
        gpu.pciClassID = 3
        gpu.pciSubclassID = 128
        gpu.virtioQueueCount = 2
        let config: [UInt32] = [0, 0, 1, 0]
        gpu.deviceSpecificConfiguration = VZVirtioDeviceSpecificConfiguration(
            configurationData: config.withUnsafeBytes { Data($0) })
        gpu.provider = VZCustomVirtioDeviceDelegateProvider(deviceQueue: .main, delegate: self)
        return gpu
    }
    func customVirtioConfiguration(
        _ config: VZCustomVirtioDeviceConfiguration, didCreateDevice device: VZCustomVirtioDevice
    ) {
        device.delegate = self
        print("GPU created", metal.name)
    }
    func customVirtioDeviceDidAcceptDriverOk(_ device: VZCustomVirtioDevice) { print("GPU negotiated") }
    func customVirtioDeviceWillReset(_ device: VZCustomVirtioDevice) {
        resources.removeAll()
        active = 0
    }
    func customVirtioDevice(_ device: VZCustomVirtioDevice, didReceiveNotificationFor queue: VZVirtioQueue) {
        while let item = queue.nextElement() {
            defer { item.returnToQueue() }
            // No hardware cursor in this test. Always return both queues' descriptors.
            guard queue.queueIndex == 0 else { continue }
            guard (24...262176).contains(item.readBuffersByteCount),
                item.readBuffersByteCount.isMultiple(of: 4), item.writeBuffersByteCount >= 24
            else {
                failed += 1
                continue
            }
            do {
                let data = try item.readBytes(withExactLength: item.readBuffersByteCount)
                let reply = execute(device, data)
                guard item.writeBuffersByteCount >= reply.count * 4 else {
                    failed += 1
                    continue
                }
                try item.write(reply.withUnsafeBytes { Data($0) })
            } catch {
                failed += 1
                print("GPU queue error", error)
            }
        }
    }
    private func execute(_ device: VZCustomVirtioDevice, _ data: Data) -> [UInt32] {
        var w = [UInt32](repeating: 0, count: data.count / 4)
        _ = w.withUnsafeMutableBytes { data.copyBytes(to: $0) }
        var hdr: [UInt32] = [0x1100, w[1] & 1, w[2], w[3], w[4], 0]
        func error(_ code: UInt32 = 0x1205) -> [UInt32] {
            failed += 1
            if failed < 12 { print("GPU error", String(w[0], radix: 16), w.prefix(14)) }
            hdr[0] = code
            return hdr
        }
        // The queue's 24-byte header is followed by little-endian command words.
        switch w[0] {
        case 0x100:  // GET_DISPLAY_INFO
            hdr[0] = 0x1101
            print("GPU display info", width, height)
            return hdr + [0, 0, UInt32(width), UInt32(height), 1, 0] + Array(repeating: 0, count: 15 * 6)
        case 0x101:  // RESOURCE_CREATE_2D
            guard w.count >= 10, w[6] != 0, resources[w[6]] == nil, resources.count < 24,
                [1, 2, 67, 134].contains(w[7]), (1...4096).contains(w[8]), (1...4096).contains(w[9])
            else { return error() }
            let size = Int(w[8]) * Int(w[9]) * 4
            guard resources.values.reduce(size, { $0 + $1.pixels.length }) <= 192 * 1024 * 1024,
                let buffer = metal.makeBuffer(length: size, options: .storageModeShared)
            else { return error(0x1201) }
            resources[w[6]] = Resource(Int(w[8]), Int(w[9]), w[7], buffer)
        case 0x102:  // RESOURCE_UNREF
            guard w.count >= 8, resources.removeValue(forKey: w[6]) != nil else { return error(0x1203) }
            if active == w[6] { active = 0 }
        case 0x103:  // SET_SCANOUT
            guard w.count >= 12, w[10] == 0 else { return error(0x1202) }
            if w[11] != 0 {
                guard let r = resources[w[11]], w[6] == 0, w[7] == 0, r.width >= w[8], r.height >= w[9],
                    w[8] == width, w[9] == height
                else { return error() }
            }
            active = w[11]
        case 0x104:  // RESOURCE_FLUSH
            guard w.count >= 12, let r = resources[w[10]] else { return error(0x1203) }
            if active == w[10] {
                guard scanout.present(r.pixels, stride: r.width, format: r.format) else {
                    return error(0x1200)
                }
            }
        case 0x105:  // TRANSFER_TO_HOST_2D
            guard w.count >= 14, let r = resources[w[12]], w[11] == 0 else { return error() }
            let x = Int(w[6])
            let y = Int(w[7])
            let columns = Int(w[8])
            let rows = Int(w[9])
            let row = r.width * 4
            let offset = Int(w[10])
            guard x + columns <= r.width, y + rows <= r.height, rows > 0, columns > 0,
                offset == y * row + x * 4
            else { return error() }
            // Oniro uses the same pitch for guest backing and resource.
            let end = offset + (rows - 1) * row + columns * 4
            var pos = 0
            for page in r.pages {
                let stop = min(end, pos + page.length)
                let start = max(pos, offset)
                if start < stop {
                    // Copy only the requested rectangle. Row padding and pixels outside the
                    // damaged area must retain the previous transfer's contents.
                    var cursor = start
                    while cursor < stop {
                        let rowStart = offset + ((cursor - offset) / row) * row
                        let right = min(stop, rowStart + columns * 4)
                        if cursor < right {
                            memcpy(
                                r.pixels.contents() + cursor, page.mutableBytes + (cursor - pos),
                                right - cursor)
                        }
                        cursor = rowStart + row
                    }
                }
                pos += page.length
                if pos >= end { break }
            }
            if pos < end { return error() }
        case 0x106:  // RESOURCE_ATTACH_BACKING
            guard w.count >= 8, let r = resources[w[6]], r.pages.isEmpty, w[7] > 0,
                w.count == 8 + 4 * Int(w[7]), w[7] <= 16384
            else { return error() }
            var pages = [VZGuestMemoryMapping]()
            var size = 0
            for i in stride(from: 8, to: w.count, by: 4) {
                let addr = UInt64(w[i]) | (UInt64(w[i + 1]) << 32)
                let len = Int(w[i + 2])
                size += len
                guard len > 0, size <= r.pixels.length + 65536, addr <= UInt64.max - UInt64(len),
                    let page = device.guestMemoryMapping(atPhysicalAddress: addr, length: len)
                else { return error() }
                pages.append(page)
            }
            guard size >= r.pixels.length else { return error() }
            r.pages = pages
        case 0x107:  // RESOURCE_DETACH_BACKING
            guard w.count >= 8, let r = resources[w[6]] else { return error(0x1203) }
            r.pages.removeAll()
        default: return error(0x1200)
        }
        return hdr
    }
}

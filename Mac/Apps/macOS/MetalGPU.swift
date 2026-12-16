#if OHVZ_GPU
import AppKit
import OpenHarmonyKit
import Virtualization

// A separate build because device ID 16 replaces the VZ 2D graphics device.
// Single-VM, single-display. The VZ callbacks and the EGL context share a queue.
@MainActor
final class MetalGPU: NSObject, @MainActor VZCustomVirtioDeviceConfigurationDelegate,
    @MainActor VZCustomVirtioDeviceDelegate
{
    // Keep the boot DRM mode distinct from the 64-aligned compositor sizes.
    // Otherwise returning to the boot size reuses the previous viewport in
    // Oniro. The host layer and guest desktop track the actual window.
    private let bootWidth: UInt32, bootHeight: UInt32
    private var outputSize: CGSize
    private var rect = (width: UInt32(0), height: UInt32(0))
    private var first = true
    private let measure = CommandLine.arguments.contains("--frame-times")

    private let surface = NSView()
    init(display: VZVirtualMachineView, viewport: Viewport) throws {
        bootWidth = UInt32(viewport.width - 8)
        bootHeight = UInt32(viewport.height - 2)
        outputSize = viewport.pixels
        super.init()
        guard let path = Bundle.main.privateFrameworksPath, ov_init(path) == 0 else {
            throw Failure.renderer
        }
        surface.frame = CGRect(origin: .zero, size: viewport.pixels)
        surface.autoresizingMask = []
        surface.wantsLayer = true
        display.addSubview(surface)
        guard let layer = surface.layer else { throw Failure.renderer }
        layer.contentsScale = 1
        let result = ov_window(Unmanaged.passUnretained(layer).toOpaque())
        guard result == 0 else {
            NSLog("EGL window failed %d", result)
            throw Failure.surface
        }
    }
    enum Failure: Error { case renderer, surface }
    private var active: UInt32 = 0
    private var failed = 0
    private var surfaces = VirglSurfaces()
    // Virgl borrows this iovec until detach, resource release, or reset.
    private final class Backing {
        let pages: [VZGuestMemoryMapping]
        let base: UnsafeMutablePointer<iovec>
        init(_ pages: [VZGuestMemoryMapping]) {
            self.pages = pages
            base = .allocate(capacity: pages.count)
            for (i, p) in pages.enumerated() {
                base[i] = iovec(iov_base: p.mutableBytes, iov_len: p.length)
            }
        }
        deinit { base.deallocate() }
    }
    private var backing = [UInt32: Backing]()
    func resize(_ viewport: Viewport) {
        outputSize = viewport.pixels
        surface.frame = CGRect(origin: .zero, size: viewport.pixels)
        surface.layer?.contentsScale = 1
    }

    func configuration() -> VZCustomVirtioDeviceConfiguration {
        let gpu = VZCustomVirtioDeviceConfiguration()
        gpu.deviceID = 16
        gpu.pciClassID = 3
        gpu.pciSubclassID = 128
        gpu.virtioQueueCount = 2
        let config: [UInt32] = [0, 0, 1, 2]
        gpu.optionalFeatures.subset0 = 17  // VIRGL and CONTEXT_INIT
        gpu.deviceSpecificConfiguration = VZVirtioDeviceSpecificConfiguration(
            configurationData: config.withUnsafeBytes { Data($0) })
        gpu.provider = VZCustomVirtioDeviceDelegateProvider(deviceQueue: .main, delegate: self)
        return gpu
    }
    func customVirtioConfiguration(
        _ config: VZCustomVirtioDeviceConfiguration, didCreateDevice device: VZCustomVirtioDevice
    ) { device.delegate = self }
    func customVirtioDeviceWillReset(_ device: VZCustomVirtioDevice) {
        ov_reset()
        backing.removeAll()
        active = 0
        surfaces = VirglSurfaces()
    }
    func customVirtioDevice(
        _ device: VZCustomVirtioDevice, didReceiveNotificationFor queue: VZVirtioQueue
    ) {
        while let item = queue.nextElement() {
            defer { item.returnToQueue() }
            guard queue.queueIndex == 0, (24...16_777_216).contains(item.readBuffersByteCount),
                item.readBuffersByteCount.isMultiple(of: 4), item.writeBuffersByteCount >= 24
            else { continue }
            do {
                let data = try item.readBytes(withExactLength: item.readBuffersByteCount)
                let reply = execute(device, data)
                guard item.writeBuffersByteCount >= reply.count * 4 else {
                    print("short", reply.count, item.writeBuffersByteCount)
                    continue
                }
                try item.write(reply.withUnsafeBytes { Data($0) })
            } catch { print("queue error", error) }
        }
    }
    private func execute(_ device: VZCustomVirtioDevice, _ data: Data) -> [UInt32] {
        var w = [UInt32](repeating: 0, count: data.count / 4)
        _ = w.withUnsafeMutableBytes { data.copyBytes(to: $0) }
        var hdr: [UInt32] = [0x1100, w[1] & 1, w[2], w[3], w[4], 0]
        func error(_ code: UInt32 = 0x1205, _ reason: Int32 = -1) -> [UInt32] {
            failed += 1
            if failed <= 26 { NSLog("GPU command %x failed %d", w[0], reason) }
            hdr[0] = code
            return hdr
        }
        let type = w[0]
        defer { if w[1] & 1 != 0 { ov_sync() } }
        if type == 0x105 && w.count >= 14 && surfaces.isRendered(w[12]) { return hdr }
        switch type {
        case 0x100:
            hdr[0] = 0x1101
            return hdr + [0, 0, bootWidth, bootHeight, 1, 0] + Array(repeating: 0, count: 90)
        case 0x108, 0x109:
            guard w.count >= 8 else { return error() }
            let id = type == 0x108 ? w[6] &+ 1 : w[6]
            guard id == 1 || id == 2 else { return error() }
            var ver: UInt32 = 0
            var len: UInt32 = 0
            virgl_renderer_get_cap_set(id, &ver, &len)
            if type == 0x108 {
                hdr[0] = 0x1102
                return hdr + [id, ver, len, 0]
            }
            var caps = [UInt32](repeating: 0, count: Int((len + 3) / 4))
            guard w[7] <= ver else { return error() }
            virgl_renderer_fill_caps(id, w[7], &caps)
            hdr[0] = 0x1103
            return hdr + caps
        case 0x103:
            guard w.count >= 12, w[10] == 0 else { return error() }
            active = w[11]
            rect = (w[8], w[9])
        case 0x104:
            guard w.count >= 12 else { return error() }
            if active != 0 && w[10] == active {
                let rc = ov_present(active, rect.width, rect.height)
                guard rc == 0 else { return error(0x1200, rc) }
                if measure { NSLog("GPU present %llu", clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)) }
                if first {
                    NSLog("Metal scanout %ux%u", rect.width, rect.height)
                    first = false
                }
            }
        case 0x106:
            guard w.count >= 8, w[7] > 0, w[7] <= 65536, w.count == 8 + 4 * Int(w[7]),
                backing[w[6]] == nil
            else { return error() }
            var pages = [VZGuestMemoryMapping]()
            for i in stride(from: 8, to: w.count, by: 4) {
                let addr = UInt64(w[i]) | (UInt64(w[i + 1]) << 32)
                let len = Int(w[i + 2])
                guard len > 0, addr <= UInt64.max - UInt64(len),
                    let page = device.guestMemoryMapping(atPhysicalAddress: addr, length: len)
                else { return error() }
                pages.append(page)
            }
            let b = Backing(pages)
            let rc = virgl_renderer_resource_attach_iov(
                Int32(bitPattern: w[6]), b.base, Int32(pages.count))
            guard rc == 0 else { return error(0x1200, rc) }
            backing[w[6]] = b
        case 0x107:
            guard w.count >= 8 else { return error() }
            virgl_renderer_resource_detach_iov(Int32(bitPattern: w[6]), nil, nil)
            backing[w[6]] = nil
        case 0x101, 0x102, 0x105, 0x200...0x207:
            if type == 0x207 {
                guard let uploads = surfaces.uploads(for: w, willWrite: ov_invalidate_scale) else {
                    return error()
                }
                for id in uploads {
                    guard let b = backing[id] else { continue }
                    let rc = ov_upload(id, b.base, b.pages.count)
                    guard rc == 0 else { return error(0x1200, rc) }
                }
                if let pass = surfaces.scalingPass {
                    ov_prepare_scale(pass.source, pass.target, bootWidth, bootHeight,
                                     UInt32(outputSize.width), UInt32(outputSize.height))
                }
            }
            let count = Int32(w.count)
            let rc = ov_execute(&w, count)
            guard rc == 0 else {
                ov_cancel_scale()
                return error(0x1200, rc)
            }
            if type == 0x101 { surfaces.create(w[6]) }
            if type == 0x201 { surfaces.destroyContext(w[4]) }
            if type == 0x102 {
                surfaces.release(w[6])
                backing[w[6]] = nil
                if active == w[6] { active = 0 }
            }
        default: return error(0x1200)
        }
        return hdr
    }
}
#endif

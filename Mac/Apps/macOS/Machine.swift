import AppKit
import Virtualization
import OpenHarmonyKit

@MainActor
final class Machine: NSObject, VZVirtualMachineDelegate, VZGraphicsDisplayObserver {
    private let input = Pipe()
    private let output = Pipe()
    let terminal = TerminalPort()
    private let speaker = SpeakerPort()
    let microphone = MicrophonePort()
    private let audioImage = Machine.folder.appending(path: "vendor-audio.img")
    private(set) lazy var hasAudio = FileManager.default.fileExists(atPath: audioImage.path)
    private(set) var vm: VZVirtualMachine?
    private var startup: Task<Void, Never>?
    private var stopping = false
    private var readiness = Readiness()
    var onStatus: (String?) -> Void = { _ in }

    #if OHVZ_GPU
    private var metal: MetalGPU?
    static let folder = URL.applicationSupportDirectory.appending(
        path: "com.sunfmin.openharmony.gpu", directoryHint: .isDirectory)
    #else
    static let folder = URL.applicationSupportDirectory.appending(path: "com.sunfmin.openharmony", directoryHint: .isDirectory)
    #endif

    var onScanout: (CGSize) -> Void = { _ in }

    func boot(into display: VZVirtualMachineView, viewport: Viewport) throws {
        self.viewport = viewport
        terminal.visibilityChanged = { [weak self] visible in
            self?.send(Desktop.terminalVisible(visible))
        }
        NotificationCenter.default.addObserver(self, selector: #selector(syncTimeZone),
            name: .NSSystemTimeZoneDidChange, object: nil)
        onScanout(viewport.pixels)
        let c = VZVirtualMachineConfiguration()
        let loader = VZLinuxBootLoader(kernelURL: Self.folder.appending(path: "Image"))
        loader.initialRamdiskURL = Self.folder.appending(path: "ramdisk.img")
        loader.commandLine = Desktop.kernel
        c.bootLoader = loader
        c.cpuCount = 4
        c.memorySize = 4 * 1024 * 1024 * 1024
        c.storageDevices = try ["updater", "system", "vendor", "userdata"].map { name in
            let image = name == "vendor" && hasAudio ? audioImage : Self.folder.appending(path: name + ".img")
            let disk = try VZDiskImageStorageDeviceAttachment(
                url: image, readOnly: name == "system" || name == "vendor")
            return VZVirtioBlockDeviceConfiguration(attachment: disk)
        }
        let serial = VZVirtioConsoleDeviceSerialPortConfiguration()
        serial.attachment = VZFileHandleSerialPortAttachment(
            fileHandleForReading: input.fileHandleForReading,
            fileHandleForWriting: output.fileHandleForWriting)
        c.serialPorts = [serial, terminal.configure()]
        if hasAudio {
            c.serialPorts.append(speaker.configure())
            c.serialPorts.append(try microphone.configure())
        }
        let net = VZVirtioNetworkDeviceConfiguration()
        net.attachment = VZNATNetworkDeviceAttachment()
        c.networkDevices = [net]
        c.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]
        #if OHVZ_GPU
        let gpu = try MetalGPU(display: display, viewport: viewport)
        metal = gpu
        c.customVirtioDevices = [gpu.configuration()]
        #else
        let gpu = VZVirtioGraphicsDeviceConfiguration()
        gpu.scanouts = [VZVirtioGraphicsScanoutConfiguration(
            widthInPixels: viewport.width, heightInPixels: viewport.height)]
        c.graphicsDevices = [gpu]
        #endif
        try c.validate()
        output.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            if data.isEmpty { handle.readabilityHandler = nil; return }
            Task { @MainActor in self?.consume(data) }
        }
        let machine = VZVirtualMachine(configuration: c)
        vm = machine
        machine.delegate = self
        machine.graphicsDevices.first?.displays.first?.addObserver(self)
        #if !OHVZ_GPU
        display.virtualMachine = machine
        #endif
        machine.start { [weak self] result in
            switch result {
            case .success: self?.prepare()
            case .failure(let error): self?.onStatus(error.localizedDescription)
            }
        }
    }

    private let session = UUID().uuidString
    private(set) var installer: HAPInstaller?
    private var waitingForAddress = true
    private var ready = false
    private var relay: GuestRelay?
    private var viewport: Viewport?
    private var hover = HoverBuffer()
    private var settlePointer: Task<Void, Never>?

    func resize(_ next: Viewport) {
        guard next != viewport else { return }
        viewport = next
        if ready { applyViewport() }
    }

    private var display: VZGraphicsDisplay? { vm?.graphicsDevices.first?.displays.first }

    private func applyViewport() {
        guard !stopping, let viewport else { return }
        #if OHVZ_GPU
        onScanout(viewport.pixels)
        metal?.resize(viewport)
        #endif
        if let display {
            let current = display.sizeInPixels
            onScanout(current)
            do { try display.reconfigure(sizeInPixels: viewport.pixels) }
            catch { NSLog("Display mode request failed: %@", error.localizedDescription) }
            NSLog("OpenHarmony viewport %.0fx%.0f, scanout %.0fx%.0f", viewport.pixels.width,
                  viewport.pixels.height, current.width, current.height)
        }
        restoreInput(viewport)
    }

    private func restoreInput(_ viewport: Viewport) {
        settlePointer?.cancel()
        write(viewport.command)
        guard let point = hover.reposition() else { return }
        write(point.move)
        // The window manager can rescale the previous pointer after the
        // resolution call returns. Only correct it once the resize settles.
        settlePointer = Task { [weak self] in
            do { try await Task.sleep(for: .milliseconds(200)) } catch { return }
            guard let self, !self.stopping else { return }
            self.write(point.move)
        }
    }

    nonisolated func displayDidEndReconfiguration(_ display: VZGraphicsDisplay) {
        Task { @MainActor [weak self] in
            guard let self, let size = self.display?.sizeInPixels else { return }
            self.onScanout(size)
        }
    }

    private func consume(_ data: Data) {
        guard !stopping else { return }
        if ready {
            if readiness.didRestart(data) {
                write("exec 3<>/dev/ohvz-input")
                if let viewport { restoreInput(viewport) }
                NSLog("OpenHarmony input reconnected")
            }
            return
        }
        guard waitingForAddress, let address = readiness.received(data) else { return }
        waitingForAddress = false
        startup?.cancel()
        let tool = Self.folder.appending(path: "hdc")
        let command = Desktop.bootstrap(token: session)
        startup = Task { [weak self] in
            do {
                guard let self else { return }
                do {
                    try await GuestConnection.start(tool: tool, address: address, command: command)
                } catch {
                    try Task.checkCancellation()
                    let relay = try GuestRelay(address: address)
                    self.relay = relay
                    try await GuestConnection.start(tool: tool, address: relay.target, command: command)
                }
                guard !Task.isCancelled else { return }
                let target = self.relay?.target ?? address
                self.installer = HAPInstaller(tool: tool, address: target, session: self.session)
                NSLog("OpenHarmony HDC %@", target)
                self.write(Desktop.quietConsole)
                if self.hasAudio {
                    self.write("chmod 600 /dev/hvc2 /dev/hvc3 && chown audio_host /dev/hvc2 /dev/hvc3")
                }
                self.write("exec 3<>/dev/ohvz-input")
                self.write(Desktop.connectKeyboard)
                self.ready = true
                self.write(Desktop.configureTerminal)
                self.applyViewport()
                self.send(Desktop.home)
                self.onStatus(nil)
                NSLog("OpenHarmony desktop ready")
                // Xvnc and the first GTK window start asynchronously at boot.
                for delay in [1, 2, 3] {
                    try await Task.sleep(for: .seconds(delay))
                    if self.terminal.active { break }
                    self.send(Desktop.terminalVisible(false))
                }
            } catch {
                if !Task.isCancelled { self?.onStatus(error.localizedDescription) }
            }
        }
    }

    func move(_ point: Touch?) {
        settlePointer?.cancel()
        guard ready, !stopping, let first = hover.offer(point) else { return }
        write(first.move)
        Task { [weak self] in
            while true {
                try? await Task.sleep(for: .milliseconds(16))
                guard let self, !self.stopping, let next = self.hover.tick() else { return }
                self.write(next.move)
            }
        }
    }

    func send(_ command: String) {
        guard ready, !stopping else { return }
        settlePointer?.cancel()
        if let point = hover.flush() { write(point.move) }
        write(command)
    }
    @objc private func syncTimeZone() {
        if !stopping, let command = Desktop.timeZone(TimeZone.autoupdatingCurrent.identifier) {
            write(command)
        }
    }
    private func prepare() {
        startup = Task { [weak self] in
            // Set the persistent parameter before TimeService caches the zone.
            for _ in 0..<6 {
                do { try await Task.sleep(for: .milliseconds(100)) } catch { return }
                self?.syncTimeZone()
            }
            for attempt in 0..<60 {
                do { try await Task.sleep(for: .seconds(1)) } catch { return }
                guard let self else { return }
                if attempt == 0 { self.syncTimeZone() }
                self.write(Desktop.startup(token: self.session))
            }
            self?.onStatus("系统启动超时，请退出并重新打开。")
        }
    }

    private func write(_ command: String) {
        guard vm?.state == .running else { return }
        do { try input.fileHandleForWriting.write(contentsOf: Data(("\n" + command + "\n").utf8)) }
        catch { onStatus(error.localizedDescription) }
    }

    func shutdown() -> NSApplication.TerminateReply {
        guard vm?.state == .running else { return .terminateNow }
        stopping = true
        microphone.enable(false)
        installer = nil
        startup?.cancel()
        write("sync; poweroff -f")
        Task { [weak self] in
            try? await Task.sleep(for: .seconds(5))
            guard let self, self.stopping else { return }
            self.stopping = false
            NSApp.reply(toApplicationShouldTerminate: true)
        }
        return .terminateLater
    }

    nonisolated func guestDidStop(_ virtualMachine: VZVirtualMachine) {
        Task { @MainActor in self.stopped("OpenHarmony 已关机") }
    }
    nonisolated func virtualMachine(_ virtualMachine: VZVirtualMachine, didStopWithError error: any Error) {
        Task { @MainActor in self.stopped(error.localizedDescription) }
    }
    private func stopped(_ message: String) {
        speaker.stop()
        microphone.enable(false)
        installer = nil
        startup?.cancel()
        if stopping {
            stopping = false
            NSApp.reply(toApplicationShouldTerminate: true)
        } else { onStatus(message) }
    }
}

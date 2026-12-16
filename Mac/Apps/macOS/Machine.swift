import AppKit
import Virtualization
import OpenHarmonyKit

@MainActor
final class Machine: NSObject, VZVirtualMachineDelegate {
    private let input = Pipe()
    private let output = Pipe()
    let terminal = TerminalPort()
    private(set) var vm: VZVirtualMachine?
    private var startup: Task<Void, Never>?
    private var stopping = false
    private var readiness = Readiness()
    var onStatus: (String?) -> Void = { _ in }

    static let folder = URL.applicationSupportDirectory.appending(path: "com.sunfmin.openharmony", directoryHint: .isDirectory)

    func boot(into display: VZVirtualMachineView) throws {
        let c = VZVirtualMachineConfiguration()
        let loader = VZLinuxBootLoader(kernelURL: Self.folder.appending(path: "Image"))
        loader.initialRamdiskURL = Self.folder.appending(path: "ramdisk.img")
        loader.commandLine = Desktop.kernel
        c.bootLoader = loader
        c.cpuCount = 4
        c.memorySize = 4 * 1024 * 1024 * 1024
        c.storageDevices = try ["updater", "system", "vendor", "userdata"].map { name in
            let image = Self.folder.appending(path: name + ".img")
            let disk = try VZDiskImageStorageDeviceAttachment(
                url: image, readOnly: name == "system" || name == "vendor")
            return VZVirtioBlockDeviceConfiguration(attachment: disk)
        }
        let serial = VZVirtioConsoleDeviceSerialPortConfiguration()
        serial.attachment = VZFileHandleSerialPortAttachment(
            fileHandleForReading: input.fileHandleForReading,
            fileHandleForWriting: output.fileHandleForWriting)
        c.serialPorts = [serial, terminal.configure()]
        let net = VZVirtioNetworkDeviceConfiguration()
        net.attachment = VZNATNetworkDeviceAttachment()
        c.networkDevices = [net]
        c.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]
        let gpu = VZVirtioGraphicsDeviceConfiguration()
        gpu.scanouts = [VZVirtioGraphicsScanoutConfiguration(
            widthInPixels: Desktop.scanout, heightInPixels: Desktop.scanout)]
        c.graphicsDevices = [gpu]
        try c.validate()
        output.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            if data.isEmpty { handle.readabilityHandler = nil; return }
            Task { @MainActor in self?.consume(data) }
        }
        let machine = VZVirtualMachine(configuration: c)
        vm = machine
        machine.delegate = self
        display.virtualMachine = machine
        machine.start { [weak self] result in
            switch result {
            case .success: self?.prepare()
            case .failure(let error): self?.onStatus(error.localizedDescription)
            }
        }
    }

    private let session = UUID().uuidString
    private var waitingForAddress = true
    private var ready = false
    private var viewport: Viewport?

    func resize(_ size: CGSize) {
        let next = Viewport(size)
        guard next != viewport else { return }
        viewport = next
        if ready { send(next.command) }
    }

    private func consume(_ data: Data) {
        guard waitingForAddress, !stopping, let address = readiness.received(data) else { return }
        waitingForAddress = false
        startup?.cancel()
        let tool = Self.folder.appending(path: "hdc")
        let command = Desktop.bootstrap(token: session)
        startup = Task { [weak self] in
            do {
                try await GuestConnection.start(tool: tool, address: address, command: command)
                guard let self, !Task.isCancelled else { return }
                self.write("exec 3<>/dev/ohvz-input")
                self.ready = true
                if let viewport = self.viewport { self.send(viewport.command) }
                self.onStatus(nil)
                NSLog("OpenHarmony desktop ready")
            } catch {
                if !Task.isCancelled { self?.onStatus(error.localizedDescription) }
            }
        }
    }

    func send(_ command: String) {
        if ready && !stopping { write(command) }
    }
    private func prepare() {
        startup = Task { [weak self] in
            for _ in 0..<60 {
                do { try await Task.sleep(for: .seconds(1)) } catch { return }
                guard let self else { return }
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
        startup?.cancel()
        if stopping {
            stopping = false
            NSApp.reply(toApplicationShouldTerminate: true)
        } else { onStatus(message) }
    }
}

// ohvz: boot an arm64 Linux kernel (OpenHarmony's) with Apple's Virtualization.framework.
// The serial console is wired to this process's stdin/stdout.
import Foundation
import Virtualization

struct Options {
    var kernel = ""
    var initrd: String?
    var disks: [(path: String, readOnly: Bool)] = []
    var share: String?
    var cmdline = "console=hvc0 rdinit=/init"
    var cpus = 4
    var memoryMiB: UInt64 = 2048
    var display: (width: Int, height: Int)? = nil
    var noNet = false
    var noConsoleInput = false
}

func usage() -> Never {
    FileHandle.standardError.write("""
    usage: ohvz --kernel Image [--initrd file] [--disk raw.img]... [--disk-ro raw.img]... [--share host_dir]
                [--cmdline "..."] [--cpus N] [--mem MiB] [--display WxH] [--no-net] [--no-console-input]
    --share mounts host_dir in the guest as virtiofs tag "host".
    --no-net omits the virtio network device for offline testing.
    --no-console-input keeps the serial console read-only (host cannot write commands to hvc0).

    """.data(using: .utf8)!)
    exit(2)
}

func parse() -> Options {
    var o = Options()
    var it = CommandLine.arguments.dropFirst().makeIterator()
    func next() -> String { guard let v = it.next() else { usage() }; return v }
    while let a = it.next() {
        switch a {
        case "--kernel": o.kernel = next()
        case "--initrd": o.initrd = next()
        case "--disk": o.disks.append((next(), false))
        case "--disk-ro": o.disks.append((next(), true))
        case "--share": o.share = next()
        case "--cmdline": o.cmdline = next()
        case "--cpus": o.cpus = Int(next()) ?? o.cpus
        case "--mem": o.memoryMiB = UInt64(next()) ?? o.memoryMiB
        case "--display":
            let parts = next().split(separator: "x")
            if parts.count == 2, let w = Int(parts[0]), let h = Int(parts[1]), w >= 320, h >= 320 {
                o.display = (w, h)
            } else { usage() }
        case "--no-net": o.noNet = true
        case "--no-console-input": o.noConsoleInput = true
        default: usage()
        }
    }
    if o.kernel.isEmpty { usage() }
    return o
}

var keepAlive: [AnyObject] = []

func configuration(_ o: Options) throws -> VZVirtualMachineConfiguration {
    let boot = VZLinuxBootLoader(kernelURL: URL(fileURLWithPath: o.kernel))
    boot.commandLine = o.cmdline
    if let i = o.initrd { boot.initialRamdiskURL = URL(fileURLWithPath: i) }

    let c = VZVirtualMachineConfiguration()
    c.bootLoader = boot
    c.cpuCount = o.cpus
    c.memorySize = o.memoryMiB * 1024 * 1024

    // The guest reads from our own pipe, never stdin directly: when stdin hits EOF
    // (e.g. </dev/null) VZ stops the whole VM with "Internal Virtualization error".
    // So copy stdin into the pipe and keep the pipe open after stdin ends.
    let console = VZVirtioConsoleDeviceSerialPortConfiguration()
    let input = Pipe()
    keepAlive.append(input)
    if !o.noConsoleInput {
        FileHandle.standardInput.readabilityHandler = { h in
            let d = h.availableData
            if d.isEmpty { h.readabilityHandler = nil } else { input.fileHandleForWriting.write(d) }
        }
    }
    console.attachment = VZFileHandleSerialPortAttachment(
        fileHandleForReading: input.fileHandleForReading,
        fileHandleForWriting: FileHandle.standardOutput)
    c.serialPorts = [console]

    if !o.noNet {
        let net = VZVirtioNetworkDeviceConfiguration()
        net.attachment = VZNATNetworkDeviceAttachment()
        c.networkDevices = [net]
    }

    // Order matters: the guest sees them as vda, vdb, ... in this order.
    c.storageDevices = try o.disks.map { d in
        VZVirtioBlockDeviceConfiguration(attachment: try VZDiskImageStorageDeviceAttachment(
            url: URL(fileURLWithPath: d.path), readOnly: d.readOnly))
    }
    if let s = o.share {
        let fs = VZVirtioFileSystemDeviceConfiguration(tag: "host")
        fs.share = VZSingleDirectoryShare(directory: VZSharedDirectory(url: URL(fileURLWithPath: s), readOnly: false))
        c.directorySharingDevices = [fs]
    }
    c.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]
    if let d = o.display {
        let gpu = VZVirtioGraphicsDeviceConfiguration()
        gpu.scanouts = [VZVirtioGraphicsScanoutConfiguration(widthInPixels: d.width, heightInPixels: d.height)]
        c.graphicsDevices = [gpu]
    }
    // No memory balloon: nothing drives it, and it is a suspect for the
    // "Internal Virtualization error" stops under guest memory pressure.
    try c.validate()
    return c
}

// Raw terminal so keystrokes (Ctrl-C etc.) go to the guest; restored on exit.
var saved = termios()
let isTTY = isatty(STDIN_FILENO) == 1
if isTTY {
    tcgetattr(STDIN_FILENO, &saved)
    var raw = saved
    cfmakeraw(&raw)
    raw.c_oflag |= tcflag_t(OPOST | ONLCR)
    tcsetattr(STDIN_FILENO, TCSANOW, &raw)
}
func finish(_ code: Int32) -> Never {
    if isTTY { tcsetattr(STDIN_FILENO, TCSANOW, &saved) }
    exit(code)
}

final class Delegate: NSObject, VZVirtualMachineDelegate {
    func guestDidStop(_ vm: VZVirtualMachine) { finish(0) }
    func virtualMachine(_ vm: VZVirtualMachine, didStopWithError error: Error) {
        FileHandle.standardError.write("vm stopped after \(String(format: "%.1f", Date().timeIntervalSince(started)))s: \(error)\n".data(using: .utf8)!)
        finish(1)
    }
}

let started = Date()
let opts = parse()
let vm: VZVirtualMachine
do { vm = VZVirtualMachine(configuration: try configuration(opts)) } catch {
    FileHandle.standardError.write("config error: \(error)\n".data(using: .utf8)!)
    finish(1)
}
let delegate = Delegate()
vm.delegate = delegate
vm.start { result in
    if case .failure(let e) = result {
        FileHandle.standardError.write("start failed: \(e)\n".data(using: .utf8)!)
        finish(1)
    }
}
RunLoop.main.run()

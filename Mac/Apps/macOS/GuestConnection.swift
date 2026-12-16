import Foundation

enum GuestConnection: LocalizedError {
    case unavailable
    var errorDescription: String? { "无法连接鸿蒙桌面服务，请检查本机 hdc 和虚拟机镜像。" }

    // Drain while running. A bundle dump or a PNG can exceed the pipe capacity.
    static func run(_ tool: URL, _ args: [String], seconds: Int = 5, limit: Int = 4 << 20) async throws -> Data {
        try Task.checkCancellation()
        let process = Process()
        process.executableURL = tool
        process.arguments = args
        process.standardInput = FileHandle.nullDevice
        let output = Pipe()
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        let fd = output.fileHandleForReading.fileDescriptor
        guard fcntl(fd, F_SETFL, O_NONBLOCK) == 0 else { throw Self.unavailable }
        try process.run()
        defer { if process.isRunning { process.terminate() } }
        let deadline = ContinuousClock.now + .seconds(seconds)
        var result = Data()
        var buffer = [UInt8](repeating: 0, count: 32768)
        while .now < deadline {
            try Task.checkCancellation()
            let exited = !process.isRunning
            let count = read(fd, &buffer, buffer.count)
            if count > 0 {
                guard result.count + count <= limit else { throw Self.unavailable }
                result.append(buffer, count: count)
            } else if count < 0 && errno == EINTR {
                continue
            } else if count < 0 && errno != EAGAIN {
                throw Self.unavailable
            } else if exited {
                guard process.terminationStatus == 0 else { throw Self.unavailable }
                // A server forked by the first hdc client can retain stdout.
                return result
            } else {
                try await Task.sleep(for: .milliseconds(10))
            }
        }
        throw Self.unavailable
    }

    static func start(tool: URL, address: String, command: String) async throws {
        for _ in 0..<3 {
            _ = try await run(tool, ["tconn", address])
            let result = String(decoding: try await run(tool, ["-t", address, "shell", command]), as: UTF8.self)
            if result.contains("OHVZ_TOUCH_READY") { return }
            try await Task.sleep(for: .milliseconds(500))
        }
        throw Self.unavailable
    }
}

import Foundation

enum GuestConnection: LocalizedError {
    case unavailable
    var errorDescription: String? { "无法连接鸿蒙桌面服务，请检查本机 hdc 和虚拟机镜像。" }

    // Limit the lifetime of every subprocess. Never wait on the AppKit thread.
    static func start(tool: URL, address: String, command: String) async throws {
        func run(_ args: [String]) async throws -> String {
            let process = Process()
            process.executableURL = tool
            process.arguments = args
            process.standardInput = FileHandle.nullDevice
            let output = Pipe()
            process.standardOutput = output
            process.standardError = FileHandle.nullDevice
            try process.run()
            defer { if process.isRunning { process.terminate() } }
            for _ in 0..<100 {
                if !process.isRunning {
                    return String(decoding: output.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
                }
                try await Task.sleep(for: .milliseconds(50))
            }
            throw Self.unavailable
        }

        for _ in 0..<3 {
            _ = try await run(["tconn", address])
            let result = try await run(["-t", address, "shell", command])
            if result.contains("OHVZ_TOUCH_READY") { return }
            try await Task.sleep(for: .milliseconds(500))
        }
        throw Self.unavailable
    }
}

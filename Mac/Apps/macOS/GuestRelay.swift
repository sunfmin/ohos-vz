import Foundation

// Give hdc a single loopback connection to this VM when its shared server
// can't route directly to the private VZ network. Close the listener on accept.
@MainActor
final class GuestRelay {
    private let listener: FileHandle
    let target: String
    private var task: Task<Void, Never>?
    private let connection = Process()

    init(address: String) throws {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw GuestConnection.unavailable }
        listener = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr.s_addr = INADDR_LOOPBACK.bigEndian
        var len = socklen_t(addr.sin_len)
        let bound = withUnsafeMutablePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(fd, $0, len) == 0 && getsockname(fd, $0, &len) == 0
            }
        }
        guard bound, listen(fd, 1) == 0, fcntl(fd, F_SETFL, O_NONBLOCK) == 0 else {
            throw GuestConnection.unavailable
        }
        target = "127.0.0.1:\(UInt16(bigEndian: addr.sin_port))"
        connection.executableURL = URL(fileURLWithPath: "/usr/bin/nc")
        connection.arguments = ["-G", "3"] + address.split(separator: ":").map(String.init)
        task = Task { [listener, connection] in
            defer { try? listener.close() }
            for _ in 0..<100 {
                do { try await Task.sleep(for: .milliseconds(25)) } catch { return }
                let socket = accept(listener.fileDescriptor, nil, nil)
                if socket < 0 { continue }
                let client = FileHandle(fileDescriptor: socket, closeOnDealloc: true)
                defer { try? client.close() }
                guard fcntl(socket, F_SETFL, 0) == 0 else { return }
                connection.standardInput = client
                connection.standardOutput = client
                do { try connection.run() }
                catch { NSLog("Guest connection failed: %@", error.localizedDescription) }
                return
            }
        }
    }

    deinit {
        task?.cancel()
        if connection.isRunning { connection.terminate() }
    }
}

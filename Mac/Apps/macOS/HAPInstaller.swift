import Foundation
import OpenHarmonyKit

/// Bound to the authenticated boot session, including when HDC uses a loopback relay.
struct HAPInstaller: Sendable {
    let tool: URL
    let address: String
    let session: String

    private struct Tile: Encodable {
        let bundle, ability, title: String
        let picture: String?
    }

    private func hdc(_ args: [String], seconds: Int = 6) async throws -> String {
        let output = try await GuestConnection.run(tool, ["-t", address] + args, seconds: seconds)
        return String(decoding: output, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func shell(_ command: String, seconds: Int = 6) async throws -> String {
        let test = #"test "$(cat /dev/ohvz-session)" = "\#(session)" || exit 1"#
        let output = try await hdc(["shell", "\(test); echo OHVZ_OK; \(command)"], seconds: seconds)
        guard output.hasPrefix("OHVZ_OK") else { throw GuestConnection.unavailable }
        return output.dropFirst(7).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func send(_ file: URL, to path: String) async throws {
        let result = try await hdc(["file", "send", file.path, path], seconds: 60)
        guard result.contains("FileTransfer finish"), !result.contains("[Fail]") else {
            throw HAP.Failure("向虚拟机传输文件失败，请检查连接和剩余空间。")
        }
    }

    func install(_ source: URL) async throws -> String {
        let files = FileManager.default
        guard HAP.selection([source]) != nil,
              try source.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true else {
            throw HAP.Failure("请选择一个本地 HAP 文件。")
        }
        let id = UUID().uuidString
        let temp = files.temporaryDirectory.appending(path: id, directoryHint: .isDirectory)
        try files.createDirectory(at: temp, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        defer { try? files.removeItem(at: temp) }
        let package = temp.appending(path: "app.hap")
        try files.copyItem(at: source, to: package)
        func resource(_ name: String) async throws -> Data {
            try await GuestConnection.run(URL(fileURLWithPath: "/usr/bin/unzip"),
                ["-p", package.path, name], limit: 1024 * 1024)
        }
        guard let manifest = try? await resource("module.json") else {
            throw HAP.Failure("无法读取 HAP 的 module.json，请检查文件格式。")
        }
        let hap = try HAP(manifest: manifest)
        let list = try await shell("bm dump -a")
        guard list.hasPrefix("ID:") else { throw GuestConnection.unavailable }
        let update = list.split(whereSeparator: \.isWhitespace).contains(Substring(hap.bundle))
        let query = "bm dump -n \(hap.bundle)"
        if update { _ = try hap.entry(in: await shell(query)) }
        let remote = "/data/local/tmp/ohvz-\(id).hap"
        do {
            try await send(package, to: remote)
            let cmd = "bm install \(update ? "-r " : "")-p \(remote); rm -f \(remote)"
            try hap.checkInstall(await shell(cmd, seconds: 90))
        } catch {
            _ = try? await shell("rm -f \(remote)")
            throw error
        }

        let result = update ? "已更新" : "已安装"
        do {
            guard let entry = try hap.entry(in: await shell(query)) else {
                return "\(result) \(hap.bundle) · 没有可公开启动的主界面"
            }
            let label = try await shell("bm dump -l -n \(hap.bundle)")
            let title = label.isEmpty || label.hasPrefix("error:") ? hap.bundle : String(label.prefix(80))
            var picture: String?
            if let icon = entry.icon, let png = try? await resource("resources/base/media/\(icon).png"),
               png.starts(with: [137, 80, 78, 71, 13, 10, 26, 10]) {
                picture = "data:image/png;base64," + png.base64EncodedString()
            }
            let tile = Tile(bundle: hap.bundle, ability: entry.name, title: title, picture: picture)
            let file = temp.appending(path: "tile.json")
            try JSONEncoder().encode(tile).write(to: file)
            // This image uses user 100. Publish only complete tiles in our own launcher's filesDir.
            let folder = "/data/app/el2/100/base/com.sunfmin.desktop/haps/entry/files"
            let staging = "\(folder)/\(id).tmp"
            try await send(file, to: staging)
            let start = "aa start -b com.sunfmin.desktop -a EntryAbility --ps refreshTiles yes"
            let launched = try await shell("mv -f \(staging) \(folder)/\(hap.bundle).tile && \(start)")
            guard launched.contains("start ability successfully") else { throw GuestConnection.unavailable }
            return "\(result) \(title)"
        } catch {
            throw HAP.Failure("\(result) \(hap.bundle)，桌面刷新失败。请检查桌面组件后重新拖入。")
        }
    }
}

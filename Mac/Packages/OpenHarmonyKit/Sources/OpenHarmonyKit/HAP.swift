import Foundation

/// Only the package manager chooses the launch target. Never run a command from a HAP.
public struct HAP: Sendable {
    public struct Failure: LocalizedError {
        public let errorDescription: String?
        public init(_ message: String) { errorDescription = message }
    }

    public static func selection(_ urls: [URL]) -> URL? {
        guard urls.count == 1, let url = urls.first, url.isFileURL, !url.hasDirectoryPath,
              url.pathExtension.lowercased() == "hap" else { return nil }
        return url
    }

    public let bundle: String
    private let service: Bool

    public init(manifest: Data) throws {
        guard let json = try? JSONSerialization.jsonObject(with: manifest) as? [String: Any],
              let app = json["app"] as? [String: Any], let name = app["bundleName"] as? String,
              name.utf8.count <= 128, name.wholeMatch(of: /[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z0-9_]+)*/) != nil,
              let module = json["module"] as? [String: Any], module["type"] as? String == "entry" else {
            throw Failure("请选择包含 module.json 的单个主模块 HAP（entry）。")
        }
        guard name != "com.sunfmin.desktop", name != "com.sunfmin.ghostty" else {
            throw Failure("桌面和终端由虚拟机管理，不能通过拖放替换。")
        }
        bundle = name
        let extensions = module["extensionAbilities"] as? [[String: Any]]
        service = extensions?.contains { $0["type"] as? String == "service" } == true
    }

    public func checkInstall(_ text: String) throws {
        if text.trimmingCharacters(in: .whitespacesAndNewlines) == "install bundle successfully." { return }
        if text.contains("9568344") && service {
            throw Failure("系统拒绝应用配置（9568344）。此包声明了后台服务，请检查镜像是否授予 allowAppUsePrivilegeExtension。")
        }
        let reason = text.trimmingCharacters(in: .whitespacesAndNewlines).prefix(360)
        throw Failure(reason.isEmpty ? "设备没有确认安装结果。" : "安装失败 · \(reason)")
    }

    public func entry(in dump: String) throws -> (name: String, icon: String?)? {
        guard let start = dump.firstIndex(of: "{"),
              let json = try? JSONSerialization.jsonObject(with: Data(dump[start...].utf8)) as? [String: Any],
              let info = json["applicationInfo"] as? [String: Any], info["bundleName"] as? String == bundle,
              let preinstalled = json["isPreInstallApp"] as? Bool,
              let modules = json["hapModuleInfos"] as? [[String: Any]] else {
            throw Failure("无法核对已安装的应用。")
        }
        guard !preinstalled else { throw Failure("无法通过拖放替换系统预装应用。") }
        for module in modules where module["moduleType"] as? Int == 1 {
            guard let main = module["mainAbility"] as? String, !main.isEmpty,
                  let abilities = module["abilityInfos"] as? [[String: Any]],
                  let ability = abilities.first(where: { $0["name"] as? String == main }),
                  ability["visible"] as? Bool == true, ability["enabled"] as? Bool == true else { continue }
            let path = (ability["iconPath"] ?? info["iconPath"]) as? String ?? ""
            let icon = path.wholeMatch(of: /\$media:([A-Za-z0-9_]+)/)?.1
            return (main, icon.map(String.init))
        }
        return nil
    }
}

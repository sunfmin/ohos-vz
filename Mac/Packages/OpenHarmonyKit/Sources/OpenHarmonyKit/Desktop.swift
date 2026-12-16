import Foundation

public enum Desktop {
    public static let kernel = [
        "ip=dhcp loglevel=3 console=hvc0 panic=5 init=init root=/dev/ram0 rw",
        "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000",
        "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required",
        "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required",
        "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
    ].joined(separator: " ")
    public static let back = "uitest uiInput keyEvent Back"
    public static let home = "echo H >&3"
    public static let systemHome = "uitest uiInput keyEvent Home"
    public static let terminal = "echo G >&3"
    public static func startup(token: String) -> String {
        [
            "if param get bootevent.boot.completed | grep -q true; then if [ ! -f /dev/ohvz-session ]; then sleep 1",
            "sh /data/tools/ghostty/start", systemHome, "echo \(token) >/dev/ohvz-session", "fi",
            #"ifconfig eth0 | sed -n 's/.*inet addr:\([0-9.]*\).*/OHVZ_IP=\1/p'"#, "fi"
        ].joined(separator: "; ")
    }
    public static func bootstrap(token: String) -> String {
        // Verify the VM before launching anything on the developer connection.
        [
            "test \"$(cat /dev/ohvz-session)\" = \(token) || exit 1",
            "umask 077", "if [ ! -p /dev/ohvz-input ]; then mkfifo /dev/ohvz-input || exit 1", "fi",
            "if ! pidof ohvz-desktop >/dev/null; then : > /dev/ohvz-status",
            "(nohup /data/tools/ohvz-desktop </dev/null >/dev/ohvz-status 2>&1 &)",
            "fi", "n=0", "while [ $n -lt 25 ]; do if grep -q '^OHVZ_TOUCH_READY$' /dev/ohvz-status; then echo OHVZ_TOUCH_READY",
            "break", "fi", "n=$((n+1))", "sleep .1", "done"
        ].joined(separator: "; ")
    }

    // The emulator kernel has no USB keyboard. Use the guest's input tool.
    public static func key(code: UInt16, text: String) -> String? {
        let special: [UInt16: Int] = [36: 2054, 76: 2054, 51: 2055, 53: 2070,
                                      48: 2049, 123: 2014, 124: 2015, 125: 2013, 126: 2012]
        if let id = special[code] { return "uinput -K -d \(id) -u \(id)" }
        guard !text.isEmpty, text.utf8.count <= 64 else { return nil }
        let data = Data(text.utf8).base64EncodedString()
        return "uinput -K -t \"$(echo \(data) | base64 -d)\""
    }
}

// Match the guest's response, never an echo of the command that we sent.
public struct Readiness: Sendable {
    private var partial = ""
    public init() {}
    public mutating func received(_ data: Data) -> String? {
        partial += String(decoding: data, as: UTF8.self).replacingOccurrences(of: "\r", with: "")
        let lines = partial.components(separatedBy: "\n")
        partial = String((lines.last ?? "").suffix(128))
        for line in lines.dropLast() where line.hasPrefix("OHVZ_IP=192.168.") {
            let address = line.dropFirst("OHVZ_IP=".count)
            let parts = address.split(separator: ".", omittingEmptySubsequences: false)
            if parts.count == 4 && parts.allSatisfy({ UInt8($0).map(String.init) == String($0) }) {
                return "\(address):55555"
            }
        }
        return nil
    }
}

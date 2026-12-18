import Foundation

public enum Desktop {
    public static let kernel = [
        "ip=dhcp loglevel=3 console=hvc0 panic=5 init=init root=/dev/ram0 rw",
        "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000",
        "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required",
        "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required",
        "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
    ].joined(separator: " ")
    private static let keyboard = "/dev/ohvz-monitor/keys"
    public static let connectKeyboard = "exec 4<>\(keyboard)"
    private static func keyPress(_ id: Int) -> String { "echo K \(id) >&4" }
    public static let back = keyPress(2)
    public static let home = "echo H >&3"
    public static let systemHome = keyPress(1)
    public static let terminal = "echo G >&3"
    public static let capture = "echo C >&3"
    // This is the host's private command console. Leave the user's PTY alone.
    // Without line editing, the console can also work on images without stty.
    public static let quietConsole = "PS1= PS2=; set +o emacs; set +o vi; "
        + "chroot /data/tools/ghostty /bin/busybox stty -echo 2>/dev/null || :"
    public static func timeZone(_ id: String) -> String? {
        guard !id.isEmpty, !id.hasPrefix("/"), !id.contains(".."),
              id.utf8.allSatisfy({ (65...90).contains($0) || (97...122).contains($0)
                  || (48...57).contains($0) || "_+-/".utf8.contains($0) }),
              TimeZone(identifier: id) != nil else { return nil }
        return "[ \"$(param get persist.time.timezone | xargs)\" = '\(id)' ] || param set persist.time.timezone '\(id)'"
    }

    // Xvnc keeps repainting even when the guest disconnects its only viewer.
    // Remember just the visible Ghostty window. Keep its shell and PTY running.
    public static let configureTerminal = [
        #"ohx() { nsenter -t "$p" -m -- chroot /data/tools/ghostty /bin/busybox env -i DISPLAY=:8 HOME=/root XAUTHORITY=/root/.Xauthority PATH=/bin:/usr/bin xdotool "$@"; }"#,
        #"ohterm() { p=$(pidof ghostty) || return; if [ "$1" = show ]; then if [ "$p" = "$ohpid" ] && [ -n "$ohwin" ]; then ohx windowactivate "$ohwin" && ohwin=; fi; return; fi"#,
        #"[ "$p" = "$ohpid" ] && [ -n "$ohwin" ] && return; w=$(ohx search --onlyvisible --class ghostty | head -1)"#,
        #"[ -n "$w" ] && ohx windowminimize "$w" && ohwin=$w && ohpid=$p; }"#
    ].joined(separator: "; ")

    public static func terminalVisible(_ visible: Bool) -> String {
        visible ? "ohterm show" : "ohterm hide"
    }

    public static func startup(token: String) -> String {
        [
            "if param get bootevent.boot.completed | grep -q true; then if [ ! -f /dev/ohvz-session ]; then sleep 1",
            "sh /data/tools/ghostty/start", "uitest uiInput keyEvent Home", "echo \(token) >/dev/ohvz-session", "fi",
            #"ifconfig eth0 | sed -n 's/.*inet addr:\([0-9.]*\).*/OHVZ_IP=\1/p'"#, "fi"
        ].joined(separator: "; ")
    }
    public static func bootstrap(token: String) -> String {
        // Start uinput in the verified HDC session. The boot console only
        // writes framed keystrokes. No typed text becomes shell source.
        let keys = [
            "while read -r kind data; do case \"$kind\" in",
            #"K) uinput -K -d "$data" -u "$data" </dev/null ;;"#,
            #"C) set -- $data; uinput -K -d "$1" -d "$2" -u "$2" -u "$1" </dev/null ;;"#,
            #"T) uinput -K -t "$(echo "$data" | base64 -d)" </dev/null ;;"#,
            "esac; done"
        ].joined(separator: " ")
        // Rotate the FIFO before notifying the console. Touches written while
        // the reader was down must never arrive on the new touchscreen.
        let supervise = [
            "failures=0", "while [ $failures -lt 3 ]; do /data/tools/ohvz-desktop >/dev/ohvz-status 2>&1",
            "if grep -q ^OHVZ_TOUCH_READY$ /dev/ohvz-status; then failures=0; else failures=$((failures+1)); fi",
            "[ $failures -lt 3 ] || exit 1", "sleep .2",
            "mkfifo /dev/ohvz-new && mv -f /dev/ohvz-new /dev/ohvz-input || exit 1",
            #"printf "\nOHVZ_INPUT_REOPEN\n" >/dev/hvc0"#, "done"
        ].joined(separator: "; ")
        // Verify the VM before launching anything on the developer connection.
        return [
            "test \"$(cat /dev/ohvz-session)\" = \(token) || exit 1",
            "umask 077", "if [ ! -p /dev/ohvz-input ]; then mkfifo /dev/ohvz-input || exit 1", "fi",
            "if mkdir /dev/ohvz-monitor 2>/dev/null; then : > /dev/ohvz-status",
            "mkfifo \(keyboard) || exit 1",
            "(nohup sh -c '\(keys)' <>\(keyboard) >/dev/null 2>&1 &)",
            "(nohup sh -c '\(supervise)' </dev/null >/dev/null 2>&1 &)",
            "fi", "n=0", "while [ $n -lt 25 ]; do if grep -q '^OHVZ_TOUCH_READY$' /dev/ohvz-status; then echo OHVZ_TOUCH_READY",
            "break", "fi", "n=$((n+1))", "sleep .1", "done"
        ].joined(separator: "; ")
    }

    // The emulator kernel has no USB keyboard. Use the guest's input tool.
    public static func key(code: UInt16, text: String, control: Bool = false, option: Bool = false) -> String? {
        let special: [UInt16: Int] = [36: 2054, 76: 2054, 51: 2055, 53: 2070,
                                      48: 2049, 123: 2014, 124: 2015, 125: 2013, 126: 2012]
        if control || option {
            let mod = control ? 2072 : 2045
            if let id = special[code] { return "echo C \(mod) \(id) >&4" }
            guard text.utf8.count == 1, let ch = text.lowercased().utf8.first else { return nil }
            let id: Int? = switch ch {
            case 97...122: 2017 + Int(ch - 97)
            case 48...57: 2000 + Int(ch - 48)
            case 47: 2064
            default: nil
            }
            return id.map { "echo C \(mod) \($0) >&4" }
        }
        if let id = special[code] { return keyPress(id) }
        guard !text.isEmpty, text.utf8.count <= 64 else { return nil }
        let data = Data(text.utf8).base64EncodedString()
        return "echo T \(data) >&4"
    }
}

// Match the guest's response, never an echo of the command that we sent.
public struct Readiness: Sendable {
    private var partial = ""
    public init() {}
    private mutating func completeLines(_ data: Data) -> ArraySlice<String> {
        partial += String(decoding: data, as: UTF8.self).replacingOccurrences(of: "\r", with: "")
        let lines = partial.components(separatedBy: "\n")
        partial = String((lines.last ?? "").suffix(128))
        return lines.dropLast()
    }
    public mutating func didRestart(_ data: Data) -> Bool {
        completeLines(data).contains("OHVZ_INPUT_REOPEN")
    }
    public mutating func received(_ data: Data) -> String? {
        for line in completeLines(data) where line.hasPrefix("OHVZ_IP=192.168.") {
            let address = line.dropFirst("OHVZ_IP=".count)
            let parts = address.split(separator: ".", omittingEmptySubsequences: false)
            if parts.count == 4 && parts.allSatisfy({ UInt8($0).map(String.init) == String($0) }) {
                return "\(address):55555"
            }
        }
        return nil
    }
}

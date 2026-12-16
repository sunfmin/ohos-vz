import Foundation

public struct Terminal: Sendable {
    public enum Event: Equatable, Sendable {
        case focus(Bool)
        case copy(String)
    }

    private var incoming = Data()
    public init() {}

    public mutating func receive(_ chunk: Data) -> [Event] {
        incoming.append(chunk)
        var events: [Event] = []
        while let end = incoming.firstIndex(of: 10) {
            let line = String(decoding: incoming[..<end], as: UTF8.self)
            incoming.removeSubrange(...end)
            if line == "ON" { events.append(.focus(true)) }
            if line == "OFF" { events.append(.focus(false)) }
            if line.hasPrefix("COPY "), let data = Data(base64Encoded: String(line.dropFirst(5))),
               let text = String(data: data, encoding: .utf8), !text.isEmpty {
                events.append(.copy(text))
            }
        }
        if incoming.count > 90000 { incoming.removeAll() }
        return events
    }

    public static func paste(_ text: String) -> String? {
        guard !text.isEmpty, text.utf8.count <= 65536 else { return nil }
        return "V " + Data(text.utf8).base64EncodedString()
    }

    public static func key(code: UInt16, text: String, control: Bool = false,
                           shift: Bool = false, option: Bool = false) -> String? {
        let special: [UInt16: UInt32] = [36:0xff0d, 76:0xff0d, 51:0xff08, 53:0xff1b, 48:0xff09,
            123:0xff51, 124:0xff53, 125:0xff54, 126:0xff52, 115:0xff50,
            119:0xff57, 116:0xff55, 121:0xff56, 117:0xffff]
        let mods = (control ? 1 : 0) | (shift ? 2 : 0) | (option ? 4 : 0)
        if let sym = special[code] { return "K \(sym) \(mods)" }
        guard let scalar = text.unicodeScalars.first else { return nil }
        if text.unicodeScalars.count > 1 { return paste(text) }
        guard scalar.value >= 32 && !(0xf700...0xf8ff).contains(scalar.value) else { return nil }
        if scalar.value > 127 { return paste(text) }
        return "K \(scalar.value) \(mods)"
    }
}

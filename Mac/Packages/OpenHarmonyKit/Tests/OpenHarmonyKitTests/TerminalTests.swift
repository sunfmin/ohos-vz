import Testing
import Foundation
@testable import OpenHarmonyKit

@Test func terminalKeysGoDirectlyToGhostty() {
    #expect(Terminal.key(code: 0, text: "a") == "K 97 0")
    #expect(Terminal.key(code: 36, text: "\r") == "K 65293 0")
    #expect(Terminal.key(code: 8, text: "c", control: true) == "K 99 1")
    #expect(Terminal.key(code: 123, text: "") == "K 65361 0")
    #expect(Terminal.paste("你好\n") == "V 5L2g5aW9Cg==")
}

@Test func retainIncompletePacketsAndBoundTheClipboard() {
    var stream = Terminal()
    #expect(stream.receive(Data("O".utf8)) == [])
    #expect(stream.receive(Data("N\nCOPY YQ==\nOFF\n".utf8)) == [.focus(true),.copy("a"),.focus(false)])
    #expect(stream.receive(Data("COPY invalid!\n".utf8)) == [])
    #expect(Terminal.paste(String(repeating: "a", count: 65537)) == nil)
}

@Test func terminalVisibilityTogglesTheGuestHelperWindow() {
    #expect(Desktop.terminalVisible(true) == "ohterm show")
    #expect(Desktop.terminalVisible(false) == "ohterm hide")
    #expect(Desktop.configureTerminal.contains("ohterm()"))
}

import AgentXcodeRenderTesting
import Foundation
import AppKit
import Testing
import OpenHarmonyKit

@testable import OpenHarmonyMac

/// One row of `agent-xcode help render`'s matrix on the Mac: each appearance and window size is
/// covered once. The Mac offers one text size here, the default.
struct Case: Sendable, CustomTestStringConvertible {
    let name: String
    let size: CGSize
    let style: Appearance
    var testDescription: String { name }

    static let minimum = DesktopController.minimumSize
    static let all: [Case] = [
        Case(name: "minimum-light", size: minimum, style: .light),
        Case(name: "large-dark", size: CGSize(width: 1200, height: 800), style: .dark),
    ]
}

/// Off the simulator the test runs in the app's process: the pictures go to a directory of this
/// run's own under its temporary directory and leave through the result bundle (`agent-xcode help
/// render`). Of this run's own, so lightbox's manifest there names no picture of another run or
/// edition, and each one recorded names those before it.
let pictures = URL.temporaryDirectory.appending(
    path: "render/\(ProcessInfo.processInfo.globallyUniqueString)", directoryHint: .isDirectory)

@MainActor
@Suite(.serialized)
struct DesktopScreenRenderTests {
    @Test func dropReadsExactlyOneLocalPackage() {
        let board = NSPasteboard.withUniqueName()
        defer { board.releaseGlobally() }
        let file = URL(fileURLWithPath: "/tmp/应用 测试.HAP")
        board.writeObjects([file as NSURL])
        #expect(HAPDropView.file(from: board) == file)
        board.clearContents()
        board.writeObjects([file as NSURL, URL(fileURLWithPath: "/tmp/second.hap") as NSURL])
        #expect(HAPDropView.file(from: board) == nil)
    }

    @Test(arguments: Case.all)
    func theGuestHasNavigationDuringBoot(_ row: Case) async {
        let rendered = await render(
            "desktop-\(row.name)", size: row.size, style: row.style,
            into: pictures, shows: Shows(screen: "desktop", state: "starting"),
            of: { DesktopController() })
        #expect(rendered.says("正在启动 OpenHarmony…"))
        #expect(Set(rendered.identifiers).isSuperset(of: ["desktop.home", "desktop.back", "desktop.terminal"]))
        expectLaidOut(rendered, in: row.size, controls: ["返回", "桌面", "Ghostty"], minimumControl: nil)
    }
}

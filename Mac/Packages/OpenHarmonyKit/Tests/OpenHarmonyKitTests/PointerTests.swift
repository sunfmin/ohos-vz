import Foundation
import Testing
@testable import OpenHarmonyKit

@Test func bottomSwipeUsesAdaptiveHomeWithoutStartingASceneBoardGesture() {
    for (size, down, up) in [
        (CGSize(width: 920, height: 690), CGPoint(x: 453, y: 685), CGPoint(x: 454, y: 318)),
        (CGSize(width: 680, height: 900), CGPoint(x: 339, y: 892), CGPoint(x: 339, y: 378))
    ] {
        var drag = TouchDrag()
        #expect(drag.begin(down, in: size).isEmpty)
        #expect(drag.move(up, in: size).isEmpty)
        #expect(drag.finish(up, in: size) == [Desktop.home])
        #expect(drag.cancel().isEmpty)
    }
}

@Test func edgeTapsNormalDragsAndResizeCancellationKeepTheirOwnTouches() {
    let size = CGSize(width: 920, height: 690)
    let edge = CGPoint(x: 400, y: 683)
    let middle = CGPoint(x: 390, y: 422)
    let tap = Touch(point: edge, in: size).command
    var drag = TouchDrag()
    _ = drag.begin(edge, in: size)
    #expect(drag.finish(edge, in: size) == [tap, Touch.release])
    _ = drag.begin(edge, in: size)
    #expect(drag.cancel().isEmpty)
    #expect(drag.finish(middle, in: size).isEmpty)
    #expect(drag.begin(middle, in: size) == [Touch(point: middle, in: size).command])
    #expect(drag.move(edge, in: size) == [tap])
    #expect(drag.cancel() == [Touch.release])
}

@Test func horizontalDragFromBottomEdgeReplaysHeldPressThenStreamsMoves() {
    let size = CGSize(width: 920, height: 690)
    let edge = CGPoint(x: 400, y: 684)
    let slight = CGPoint(x: 410, y: 684)
    let sideways = CGPoint(x: 420, y: 680)
    let further = CGPoint(x: 460, y: 680)
    var drag = TouchDrag()
    #expect(drag.begin(edge, in: size).isEmpty)
    #expect(drag.move(slight, in: size).isEmpty)
    #expect(drag.move(sideways, in: size) == [
        Touch(point: edge, in: size).command,
        Touch(point: sideways, in: size).command
    ])
    #expect(drag.move(further, in: size) == [Touch(point: further, in: size).command])
    #expect(drag.finish(further, in: size) == [Touch.release])
}

@Test func touchCoordinatesStayAlignedWhenChangingShape() {
    for size in [CGSize(width: 360, height: 720), CGSize(width: 1200, height: 800)] {
        #expect(Touch(point: CGPoint(x: size.width / 4, y: size.height / 2), in: size).move == "echo M 8192 16384 >&3")
        #expect(Touch(point: CGPoint(x: size.width / 2, y: size.height / 2), in: size).command == "echo P 16384 16384 >&3")
        #expect(Touch(point: CGPoint(x: -1, y: size.height + 12), in: size).command == "echo P 0 32767 >&3")
    }
}

@Test func hoverKeepsTheNewestPointAndFlushesBeforeAButton() {
    let size = CGSize(width: 800, height: 600)
    func point(_ i: Int) -> Touch {
        Touch(point: CGPoint(x: Double(i % 800), y: Double(i % 600)), in: size)
    }
    var mouse = HoverBuffer()
    let initial = mouse.offer(point(0))
    #expect(initial == point(0))
    for i in 1...2000 {
        let immediate = mouse.offer(point(i))
        #expect(immediate == nil)
    }
    #expect(mouse.tick() == point(2000))
    #expect(mouse.offer(point(9)) == nil)
    #expect(mouse.flush() == point(9))
    #expect(mouse.tick() == nil)
    #expect(mouse.offer(point(10)) == point(10))
}

@Test func resizeRestoresOnlyTheLastHoverStillInsideTheWindow() {
    var mouse = HoverBuffer()
    let first = Touch(point: CGPoint(x: 0, y: 0), in: CGSize(width: 800, height: 600))
    let current = Touch(point: CGPoint(x: 300, y: 300), in: CGSize(width: 800, height: 600))
    _ = mouse.offer(first)
    _ = mouse.offer(current)
    #expect(mouse.reposition() == current)
    #expect(mouse.tick() == nil)
    #expect(mouse.reposition() == current)
    _ = mouse.offer(nil)
    #expect(mouse.reposition() == nil)
}

@Test func desktopFollowsEachWindowDimensionWithinThePixelBudget() {
    let size = CGSize(width: 800, height: 600)
    #expect(Viewport(size, scale: 1).command == "echo R 800 600 100 >&3")
    #expect(Viewport(size, scale: 2).command == "echo R 1600 1200 200 >&3")
    #expect(Viewport(CGSize(width: 600, height: 800), scale: 2).command == "echo R 1200 1600 200 >&3")
    #expect(Viewport(CGSize(width: 4000, height: 2000), scale: 2).command == "echo R 3840 1920 100 >&3")
    #expect(Viewport(CGSize(width: 1622, height: 997), scale: 2).command == "echo R 3240 1994 200 >&3")
    #expect(Viewport(CGSize(width: 3000, height: 3000), scale: 2).width == 2880)
}

@Test func onlyACompleteLocalAddressFromTheConsoleStartsTheBridge() {
    var console = Readiness()
    #expect(console.received(Data("# echo OHVZ_IP=192.168.1.2\r\nOHVZ_IP=192.168.64.".utf8)) == nil)
    #expect(console.received(Data("9\r".utf8)) == nil)
    #expect(console.received(Data("\n# ".utf8)) == "192.168.64.9:55555")
    var invalid = Readiness()
    #expect(invalid.received(Data("OHVZ_IP=192.168.5.999\nOHVZ_IP=192.168.7.8;id\nOHVZ_IP=4.3.2.1\n".utf8)) == nil)
}

@Test func typingCannotInsertShellSyntax() {
    let command = Desktop.key(code: 0, text: "'$(pwd)'")
    #expect(command?.contains("pwd") == false)
    #expect(Desktop.key(code: 36, text: "\r") == "echo K 2054 >&4")
}

@Test func appKeysAndNativeHomeUseTheVerifiedKeyboardReader() {
    #expect(Desktop.key(code: 32, text: "u") == "echo T dQ== >&4")
    #expect(Desktop.key(code: 7, text: "x") == "echo T eA== >&4")
    #expect(Desktop.key(code: 51, text: "\u{7f}") == "echo K 2055 >&4")
    #expect(Desktop.key(code: 17, text: "t", control: true) == "echo C 2072 2036 >&4")
    #expect(Desktop.key(code: 18, text: "1", option: true) == "echo C 2045 2001 >&4")
    #expect(Desktop.key(code: 44, text: "/", control: true) == "echo C 2072 2064 >&4")
    #expect(Desktop.key(code: 48, text: "\t", control: true) == "echo C 2072 2049 >&4")
    #expect(Desktop.key(code: 0, text: ";", control: true) == nil)
    #expect(Desktop.key(code: 0, text: "ab", control: true) == nil)
    #expect(Desktop.bootstrap(token: "abcd").contains("C) set -- $data;") == true)
    #expect(Desktop.systemHome == "echo K 1 >&4")
    #expect(Desktop.back == "echo K 2 >&4")
    #expect(Desktop.capture == "echo C >&3")
    #expect(Desktop.startup(token: "abcd").contains(">&4") == false)
}

@Test func onlyGuestNotificationReopensInputAfterTheHelperRestarts() {
    var console = Readiness()
    #expect(console.didRestart(Data("# echo OHVZ_INPUT_REOPEN\r\nnoise\nOHVZ_INPUT_".utf8)) == false)
    #expect(console.didRestart(Data("REOPEN\r\n# ".utf8)) == true)
    #expect(console.didRestart(Data("OHVZ_INPUT_REOPENED\n".utf8)) == false)
}

@Test func onlyTimeZoneIdentifiersCanReachTheConsole() {
    for id in ["Asia/Shanghai", "America/Argentina/Buenos_Aires", "Etc/GMT+8", "UTC"] {
        #expect(Desktop.timeZone(id)?.contains(id) == true)
    }
    for id in ["", "Asia/Shanghai;reboot", "UTC\nexit", "$(pwd)", "../a", "/foo", "foo bar"] {
        #expect(Desktop.timeZone(id) == nil)
    }
}

@Test func nativeGraphicsDoesNotExposePaddedRowsOrColumns() {
    for size in [CGSize(width: 920, height: 690), CGSize(width: 520, height: 772),
                 CGSize(width: 1120, height: 680), CGSize(width: 3000, height: 2200)] {
        let mode = Viewport(size, scale: 2, metal: true)
        #expect(mode.width % 64 == 0)
        #expect(mode.height % 64 == 0)
        #expect(mode.width * mode.height <= 8_294_400)
    }
    #expect(Viewport(CGSize(width: 920, height: 690), scale: 2, metal: true).command == "echo R 1792 1344 200 >&3")
}

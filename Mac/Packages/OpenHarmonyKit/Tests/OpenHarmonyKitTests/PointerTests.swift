import Foundation
import Testing
@testable import OpenHarmonyKit

@Test func touchCoordinatesStayAlignedWhenChangingShape() {
    for size in [CGSize(width: 360, height: 720), CGSize(width: 1200, height: 800)] {
        #expect(Touch(point: CGPoint(x: size.width / 4, y: size.height / 2), in: size).move == "echo M 8192 16384 >&3")
        #expect(Touch(point: CGPoint(x: size.width / 2, y: size.height / 2), in: size).command == "echo P 16384 16384 >&3")
        #expect(Touch(point: CGPoint(x: -1, y: size.height + 12), in: size).command == "echo P 0 32767 >&3")
    }
}

@Test func desktopFollowsEachWindowDimensionWithinThePixelBudget() {
    #expect(Viewport(CGSize(width: 800, height: 600)).command == "echo R 1200 900 >&3")
    #expect(Viewport(CGSize(width: 600, height: 800)).command == "echo R 900 1200 >&3")
    #expect(Viewport(CGSize(width: 4000, height: 2000)).command == "echo R 2560 1280 >&3")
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
    #expect(Desktop.key(code: 36, text: "\r") == "uinput -K -d 2054 -u 2054")
}

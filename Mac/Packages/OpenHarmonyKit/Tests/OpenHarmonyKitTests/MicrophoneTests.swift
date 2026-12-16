import Foundation
import Testing
@testable import OpenHarmonyKit

@Test func guestCannotTurnOnMicrophoneOrKeepItAfterStop() {
    var mic = MicrophoneDemand()
    let now = ContinuousClock.now
    mic.receive(Data("R".utf8), at: now)
    #expect(mic.active(at: now) == false)
    mic.enable(true)
    #expect(mic.active(at: now) == false)
    mic.receive(Data("RR".utf8), at: now)
    #expect(mic.active(at: now))
    #expect(mic.active(at: now + .milliseconds(350)) == false)
    mic.receive(Data("RS".utf8), at: now)
    #expect(mic.active(at: now) == false)
    mic.receive(Data("R".utf8), at: now)
    mic.enable(false)
    #expect(mic.active(at: now) == false)
    mic.enable(true)
    #expect(mic.active(at: now) == false)
}

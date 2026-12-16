import Foundation
import Testing
@testable import OpenHarmonyKit

@Test func onlyOneLocalHAPPerInstall() {
    let file = URL(fileURLWithPath: "/tmp/我的 日历.HAP")
    #expect(HAP.selection([file]) == file)
    #expect(HAP.selection([file, file]) == nil)
    #expect(HAP.selection([URL(fileURLWithPath: "/a.app")]) == nil)
    #expect(HAP.selection([URL(string: "https://example.org/app.hap")!]) == nil)
}

@Test func guestInstallationMustReportSuccess() throws {
    let hap = try HAP(manifest: Data(#"{"app":{"bundleName":"com.test.timer"},"module":{"type":"entry","extensionAbilities":[{"type":"service"}]}}"#.utf8))
    try hap.checkInstall("install bundle successfully.\r\n")
    for response in ["", "[Fail] disconnected", "error: malformed", "error: code:9568344"] {
        #expect(throws: HAP.Failure.self) { try hap.checkInstall(response) }
    }
    do { try hap.checkInstall("error: code:9568344") }
    catch { #expect(error.localizedDescription.contains("allowAppUsePrivilegeExtension")) }
}

@Test func validatedBundleAndLaunchableEntryComeFromMatchingPackages() throws {
    func parse(_ id: String) throws -> HAP {
        try HAP(manifest: Data(#"{"app":{"bundleName":"\#(id)"},"module":{"type":"entry"}}"#.utf8))
    }
    for name in ["../x", "a;id", "x$(touch x)", "-n", "a..b", "com.sunfmin.desktop", "com.sunfmin.ghostty"] {
        #expect(throws: HAP.Failure.self) { _ = try parse(name) }
    }
    let hap = try parse("org.test_2")
    let dump = #"org.test_2: {"applicationInfo":{"bundleName":"org.test_2"},"isPreInstallApp":false,"hapModuleInfos":[{"mainAbility":"Start","moduleType":1,"abilityInfos":[{"name":"Start","visible":true,"enabled":true,"iconPath":"$media:main"}]}]}"#
    #expect(try hap.entry(in: dump)?.name == "Start")
    #expect(try hap.entry(in: dump)?.icon == "main")
    #expect(try hap.entry(in: dump.replacingOccurrences(of: "true", with: "false")) == nil)
    #expect(throws: HAP.Failure.self) { _ = try parse("org.other").entry(in: dump) }
    #expect(throws: HAP.Failure.self) { _ = try hap.entry(in: dump.replacingOccurrences(of: "false", with: "true")) }
}

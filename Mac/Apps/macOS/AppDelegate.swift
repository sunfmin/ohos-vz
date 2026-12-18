import AppKit
import AVFoundation
import OpenHarmonyKit

@main
@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private let machine = Machine()
    private var microphoneOn = false
    private var window: NSWindow?

    static func main() {
        let app = NSApplication.shared
        let delegate = AppDelegate()
        app.delegate = delegate
        withExtendedLifetime(delegate) { app.run() }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        if NSClassFromString("XCTestCase") != nil || ProcessInfo.processInfo.environment["XCTestConfigurationFilePath"] != nil { return }
        let screen = DesktopController(machine: machine)
        let window = NSWindow(contentViewController: screen)
        #if OHVZ_GPU
        window.title = "OpenHarmony GPU"
        #else
        window.title = "OpenHarmony"
        #endif
        window.contentMinSize = DesktopController.minimumSize
        let area = window.screen?.visibleFrame.size ?? CGSize(width: 1280, height: 900)
        window.setContentSize(CGSize(width: min(920, area.width - 80), height: min(738, area.height - 90)))
        window.center()
        window.setFrameAutosaveName("OpenHarmonyAdaptiveDesktop")
        self.window = window
        window.delegate = self
        NSApp.mainMenu = menu(screen)
        window.makeKeyAndOrderFront(nil)
        NSApp.activate()
        screen.view.layoutSubtreeIfNeeded()
        do { try machine.boot(into: screen.display, viewport: screen.viewport) }
        catch { machine.onStatus(error.localizedDescription) }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
    func windowShouldClose(_ sender: NSWindow) -> Bool {
        if (window?.contentViewController as? DesktopController)?.installing == true {
            NSSound.beep()
            return false
        }
        return true
    }
    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        if let window, !windowShouldClose(window) { return .terminateCancel }
        return machine.shutdown()
    }

    @objc private func toggleMicrophone(_ item: NSMenuItem) {
        if microphoneOn {
            machine.microphone.enable(false)
            microphoneOn = false
            item.state = .off
            return
        }
        Task {
            item.isEnabled = false
            defer { item.isEnabled = true }
            guard await AVCaptureDevice.requestAccess(for: .audio) else {
                let alert = NSAlert()
                alert.messageText = "麦克风未启用"
                alert.informativeText = "请在 macOS「系统设置 → 隐私与安全性 → 麦克风」中允许此应用访问麦克风。"
                if let window { await alert.beginSheetModal(for: window) }
                return
            }
            microphoneOn = true
            item.state = .on
            machine.microphone.enable(true)
        }
    }

    private func menu(_ screen: DesktopController) -> NSMenu {
        let app = NSMenu(title: "OpenHarmony")
        app.addItem(withTitle: "退出 OpenHarmony", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        let edit = NSMenu(title: "编辑")
        edit.addItem(withTitle: "复制", action: #selector(DesktopController.copySelection), keyEquivalent: "c").target = screen
        edit.addItem(withTitle: "粘贴", action: #selector(DesktopController.pasteText), keyEquivalent: "v").target = screen
        edit.addItem(.separator())
        edit.addItem(withTitle: "放大终端字体", action: #selector(DesktopController.zoomIn), keyEquivalent: "=").target = screen
        edit.addItem(withTitle: "缩小终端字体", action: #selector(DesktopController.zoomOut), keyEquivalent: "-").target = screen
        edit.addItem(withTitle: "恢复终端字号", action: #selector(DesktopController.resetZoom), keyEquivalent: "0").target = screen
        let device = NSMenu(title: "设备")
        device.addItem(withTitle: "安装 HAP…", action: #selector(DesktopController.chooseHAP), keyEquivalent: "o").target = screen
        if machine.hasAudio {
            device.addItem(withTitle: "启用麦克风", action: #selector(toggleMicrophone(_:)), keyEquivalent: "").target = self
        }
        device.addItem(.separator())
        device.addItem(withTitle: "返回", action: #selector(DesktopController.back), keyEquivalent: "[").target = screen
        device.addItem(withTitle: "桌面", action: #selector(DesktopController.home), keyEquivalent: "1").target = screen
        device.addItem(withTitle: "系统原桌面", action: #selector(DesktopController.systemHome), keyEquivalent: "3").target = screen
        device.addItem(withTitle: "Ghostty", action: #selector(DesktopController.terminal), keyEquivalent: "2").target = screen
        device.addItem(withTitle: "系统圈选与语音", action: #selector(DesktopController.capture), keyEquivalent: "4").target = screen
        let bar = NSMenu()
        for submenu in [app, edit, device] {
            let item = NSMenuItem(title: submenu.title, action: nil, keyEquivalent: "")
            item.submenu = submenu
            bar.addItem(item)
        }
        return bar
    }
}

import AppKit
import OpenHarmonyKit
import UniformTypeIdentifiers
import Virtualization

@MainActor
final class HAPDropView: NSView {
    var accept: (URL) -> Bool = { _ in false }

    static func file(from board: NSPasteboard) -> URL? {
        guard board.pasteboardItems?.count == 1,
              let urls = board.readObjects(forClasses: [NSURL.self],
                  options: [.urlReadingFileURLsOnly: true]) as? [URL] else { return nil }
        return HAP.selection(urls)
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        guard sender.draggingSourceOperationMask.contains(.copy),
              Self.file(from: sender.draggingPasteboard) != nil else { return [] }
        layer?.borderColor = NSColor.controlAccentColor.cgColor
        layer?.borderWidth = 4
        return .copy
    }
    override func draggingExited(_ sender: NSDraggingInfo?) { layer?.borderWidth = 0 }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        layer?.borderWidth = 0
        guard let file = Self.file(from: sender.draggingPasteboard) else { return false }
        return accept(file)
    }
}

@MainActor
final class TouchSurface: NSView {
    override var isFlipped: Bool { true }
    var send: (String) -> Void = { _ in }
    var hover: (Touch?) -> Void = { _ in }
    weak var terminal: TerminalPort?
    private var wheel = 0.0
    override var acceptsFirstResponder: Bool { true }
    override func keyDown(with event: NSEvent) {
        if event.modifierFlags.contains(.command) { super.keyDown(with: event); return }
        if let terminal, terminal.active {
            let flags = event.modifierFlags
            let control = flags.contains(.control)
            let option = flags.contains(.option)
            let text = (control || option ? event.charactersIgnoringModifiers : event.characters) ?? ""
            if let packet = Terminal.key(code: event.keyCode, text: text, control: control,
                                         shift: flags.contains(.shift), option: option) {
                terminal.send(packet)
            }
            return
        }
        let flags = event.modifierFlags
        let control = flags.contains(.control)
        let option = flags.contains(.option)
        let text = (control || option ? event.charactersIgnoringModifiers : event.characters) ?? ""
        if let command = Desktop.key(code: event.keyCode, text: text, control: control, option: option) { send(command) }
    }
    private var drag = TouchDrag()
    private var pressed: Bool { drag.active || scrollPoint != nil }
    private var scrollPoint: CGPoint?
    private var scrollEnd: Task<Void, Never>?

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    private var tracking: NSTrackingArea?
    private var hotspot: CGPoint?
    private let arrow = NSCursor.arrow
    private let transparent = NSCursor(image: NSImage(size: NSSize(width: 16, height: 16)), hotSpot: .zero)

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        window?.acceptsMouseMovedEvents = true
        wantsLayer = true
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let tracking { removeTrackingArea(tracking) }
        let area = NSTrackingArea(rect: .zero,
            options: [.mouseMoved, .mouseEnteredAndExited, .activeAlways, .inVisibleRect, .enabledDuringMouseDrag],
            owner: self, userInfo: nil)
        tracking = area
        addTrackingArea(area)
        if let window { move(to: convert(window.mouseLocationOutsideOfEventStream, from: nil)) }
    }

    // VZ can hide the system cursor. Draw a single local arrow at the actual
    // hotspot so movement stays visible even before the guest renders a frame.
    override func resetCursorRects() { addCursorRect(bounds, cursor: transparent) }
    private func arrowRect(_ point: CGPoint) -> NSRect {
        NSRect(origin: CGPoint(x: point.x - arrow.hotSpot.x, y: point.y - arrow.hotSpot.y), size: arrow.image.size)
    }
    override func draw(_ dirtyRect: NSRect) {
        NSColor.clear.setFill()
        dirtyRect.fill(using: .copy)
        if let hotspot {
            arrow.image.draw(in: arrowRect(hotspot), from: .zero, operation: .sourceOver,
                             fraction: 1, respectFlipped: true, hints: nil)
        }
    }
    private func move(to point: CGPoint) {
        if let hotspot { setNeedsDisplay(arrowRect(hotspot).integral) }
        hotspot = bounds.contains(point) ? point : nil
        guard let hotspot else { hover(nil); return }
        setNeedsDisplay(arrowRect(hotspot).integral)
        hover(pressed ? nil : Touch(point: point, in: bounds.size))
    }
    private func track(_ event: NSEvent) { move(to: convert(event.locationInWindow, from: nil)) }
    override func mouseEntered(with event: NSEvent) { track(event) }
    override func mouseMoved(with event: NSEvent) { track(event) }
    override func mouseExited(with event: NSEvent) {
        move(to: CGPoint(x: -1, y: -1))
        NSCursor.arrow.set()
    }
    private func contact(_ location: CGPoint) {
        send(Touch(point: location, in: bounds.size).command)
    }
    func cancelTouch() {
        scrollEnd?.cancel()
        if scrollPoint != nil { send(Touch.release) }
        scrollPoint = nil
        drag.cancel().forEach(send)
    }
    override func mouseDown(with event: NSEvent) {
        cancelTouch()
        window?.makeFirstResponder(self)
        drag.begin(convert(event.locationInWindow, from: nil), in: bounds.size).forEach(send)
        track(event)
    }
    override func mouseDragged(with event: NSEvent) {
        track(event)
        drag.move(convert(event.locationInWindow, from: nil), in: bounds.size).forEach(send)
    }
    override func mouseUp(with event: NSEvent) {
        drag.finish(convert(event.locationInWindow, from: nil), in: bounds.size).forEach(send)
        track(event)
    }
    override func rightMouseDown(with event: NSEvent) {
        cancelTouch()
        send(Desktop.back)
    }
    override func scrollWheel(with event: NSEvent) {
        if let terminal, terminal.active {
            if event.phase == .began { wheel = 0 }
            wheel += event.scrollingDeltaY / (event.hasPreciseScrollingDeltas ? 26 : 1)
            let steps = Int(wheel)
            if steps != 0 {
                terminal.send("W " + String(steps))
                wheel -= Double(steps)
            }
            return
        }
        guard scrollPoint != nil || !pressed else { return }
        let scale = event.hasPreciseScrollingDeltas ? 1.0 : 32.0
        let dx = event.scrollingDeltaX * scale
        let dy = event.scrollingDeltaY * scale
        guard dx != 0 || dy != 0 else { return }
        var p = scrollPoint ?? convert(event.locationInWindow, from: nil)
        if scrollPoint == nil { contact(p); scrollPoint = p }
        p.x += dx
        p.y += dy
        contact(p)
        if !bounds.insetBy(dx: 4, dy: 4).contains(p) { cancelTouch(); return }
        scrollPoint = p
        scrollEnd?.cancel()
        scrollEnd = Task { [weak self] in
            do { try await Task.sleep(for: .milliseconds(90)) } catch { return }
            self?.cancelTouch()
        }
    }
}

// The guest can keep its old scanout after a mode request. Match the VZ view
// to the actual frames so its internal aspect fit adds no bars.
@MainActor
private final class Canvas: NSView {
    let display = VZVirtualMachineView()
    var scanout: CGSize = .zero { didSet { needsLayout = true } }
    var backingChanged: () -> Void = {}
    override func viewDidChangeBackingProperties() {
        super.viewDidChangeBackingProperties()
        backingChanged()
    }
    override func layout() {
        super.layout()
        guard scanout.width > 0, scanout.height > 0 else { return }
        let plane = CGRect(origin: .zero, size: scanout)
        if bounds != plane { bounds = plane }
        display.frame = plane
    }
}

@MainActor
final class DesktopController: NSViewController {
    nonisolated static let minimumSize = CGSize(width: 360, height: 408)
    private let canvas = Canvas()
    var display: VZVirtualMachineView { canvas.display }
    private let touch = TouchSurface()
    private let label = NSTextField(labelWithString: "正在启动 OpenHarmony…")
    private let machine: Machine?
    init(machine: Machine? = nil) {
        self.machine = machine
        super.init(nibName: nil, bundle: nil)
    }
    @available(*, unavailable)
    required init?(coder: NSCoder) { nil }

    override func loadView() {
        let root = HAPDropView(frame: NSRect(origin: .zero, size: Self.minimumSize))
        root.registerForDraggedTypes([.fileURL])
        root.accept = { [weak self] in self?.install($0) ?? false }
        root.wantsLayer = true
        root.layer?.backgroundColor = NSColor.black.cgColor
        view = root
        let bar = NSStackView(views: [
            button("返回", icon: "chevron.left", id: "back", action: #selector(back)),
            button("桌面", icon: "house", id: "home", action: #selector(home)),
            button("Ghostty", icon: "terminal", id: "terminal", action: #selector(terminal))
        ])
        bar.orientation = .horizontal
        bar.distribution = .fillEqually
        bar.spacing = 8
        let footer = NSVisualEffectView()
        footer.material = .windowBackground
        footer.blendingMode = .withinWindow
        footer.addSubview(bar)
        label.font = .preferredFont(forTextStyle: .body)
        label.textColor = .white
        label.alignment = .center
        label.maximumNumberOfLines = 5
        label.lineBreakMode = .byWordWrapping
        label.setAccessibilityIdentifier("desktop.status")
        canvas.addSubview(display)
        [canvas, touch, label, footer].forEach { root.addSubview($0) }
        for element in [canvas, touch, label, footer, bar] { element.translatesAutoresizingMaskIntoConstraints = false }
        display.automaticallyReconfiguresDisplay = false
        NSLayoutConstraint.activate([
            footer.bottomAnchor.constraint(equalTo: root.bottomAnchor),
            footer.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            footer.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            footer.heightAnchor.constraint(equalToConstant: 48),
            bar.centerYAnchor.constraint(equalTo: footer.centerYAnchor),
            bar.leadingAnchor.constraint(equalTo: footer.leadingAnchor, constant: 10),
            bar.trailingAnchor.constraint(equalTo: footer.trailingAnchor, constant: -10),
            canvas.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            canvas.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            canvas.topAnchor.constraint(equalTo: root.topAnchor),
            canvas.bottomAnchor.constraint(equalTo: footer.topAnchor),
            touch.leadingAnchor.constraint(equalTo: canvas.leadingAnchor),
            touch.topAnchor.constraint(equalTo: canvas.topAnchor),
            touch.widthAnchor.constraint(equalTo: canvas.widthAnchor),
            touch.heightAnchor.constraint(equalTo: canvas.heightAnchor),
            label.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 20),
            label.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -20),
            label.centerYAnchor.constraint(equalTo: touch.centerYAnchor)
        ])
        canvas.backingChanged = { [weak self] in self?.scheduleResize() }
        machine?.onScanout = { [weak canvas] size in canvas?.scanout = size }
        touch.terminal = machine?.terminal
        machine?.terminal.focus = { [weak touch] in
            guard let touch else { return }
            touch.window?.makeFirstResponder(touch)
        }
        touch.send = { [weak self] in self?.machine?.send($0) }
        touch.hover = { [weak self] in self?.machine?.move($0) }
        machine?.onStatus = { [weak self] value in
            self?.label.stringValue = value ?? ""
            self?.label.isHidden = value == nil
            if value == nil { self?.view.window?.subtitle = "" }
        }
    }

    private(set) var installing = false
    @objc func chooseHAP() {
        guard let window = view.window, !installing else { return }
        let panel = NSOpenPanel()
        panel.title = "安装到 OpenHarmony"
        panel.prompt = "安装"
        panel.allowedContentTypes = [UTType(filenameExtension: "hap") ?? .data]
        panel.beginSheetModal(for: window) { [weak self] response in
            if response == .OK, let file = panel.url { _ = self?.install(file) }
        }
    }

    private func install(_ file: URL) -> Bool {
        guard let window = view.window, !installing else { return false }
        guard let installer = machine?.installer else {
            window.subtitle = "请等待桌面启动后再安装"
            return false
        }
        installing = true
        window.subtitle = "正在安装 \(file.lastPathComponent)…"
        Task {
            defer { installing = false }
            do {
                let message = try await installer.install(file)
                window.subtitle = message
            } catch {
                window.subtitle = ""
                let alert = NSAlert()
                alert.messageText = file.lastPathComponent
                alert.informativeText = error.localizedDescription
                await alert.beginSheetModal(for: window)
            }
        }
        return true
    }

    private var pendingResize: Task<Void, Never>?
    private var previous: Viewport?
    var viewport: Viewport {
        #if OHVZ_GPU
        Viewport(touch.bounds.size, scale: view.window?.backingScaleFactor ?? 1, metal: true)
        #else
        Viewport(touch.bounds.size, scale: view.window?.backingScaleFactor ?? 1)
        #endif
    }

    override func viewDidLayout() {
        super.viewDidLayout()
        scheduleResize()
    }

    private func scheduleResize() {
        guard touch.bounds.width > 0, touch.bounds.height > 0, previous != viewport else { return }
        previous = viewport
        touch.cancelTouch()
        guard pendingResize == nil else { return }
        pendingResize = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(100))
            guard let self else { return }
            self.pendingResize = nil
            self.machine?.resize(self.viewport)
        }
    }

    private func button(_ title: String, icon: String, id: String, action: Selector) -> NSButton {
        let b = NSButton(title: title, target: self, action: action)
        b.image = NSImage(systemSymbolName: icon, accessibilityDescription: nil)
        b.imagePosition = .imageLeading
        b.bezelStyle = .rounded
        b.controlSize = .large
        b.setAccessibilityLabel(title)
        b.setAccessibilityIdentifier("desktop." + id)
        return b
    }
    @objc func zoomIn() { machine?.terminal.send("K 61 1") }
    @objc func zoomOut() { machine?.terminal.send("K 45 1") }
    @objc func resetZoom() { machine?.terminal.send("K 48 1") }
    @objc func copySelection() { machine?.terminal.copy() }
    @objc func pasteText() { machine?.terminal.paste() }
    @objc func back() { machine?.send(Desktop.back) }
    @objc func systemHome() { machine?.send(Desktop.systemHome) }
    @objc func home() { machine?.send(Desktop.home) }
    @objc func terminal() { machine?.send(Desktop.terminal) }
    @objc func capture() { machine?.send(Desktop.capture) }
}

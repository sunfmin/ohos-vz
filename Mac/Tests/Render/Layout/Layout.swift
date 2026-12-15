// agent-xcode skeleton 38, 2770285834e36cef: agent-xcode upgrade rewrites this file while the hash matches the rest of it; delete this line to keep your edits.
import AgentXcodeRenderTesting
import CoreGraphics
import Testing

/// What `agent-xcode help render` holds of every screen's layout, from the frames of what it
/// says: each element inside the window, no two overlapping, and each control at least
/// `minimumControl` points both ways (44 on iOS; nil on macOS, whose controls keep the system's
/// sizes). A screen that `scrolls` vertically may hold elements above or below the window, never
/// beside it.
func expectLaidOut(
    _ rendered: Rendered, in size: CGSize, controls: [String], minimumControl: CGFloat?,
    scrolls: Bool = false, sourceLocation: SourceLocation = #_sourceLocation
) {
    let window = CGRect(
        x: 0, y: scrolls ? -CGFloat.greatestFiniteMagnitude / 2 : 0, width: size.width,
        height: scrolls ? CGFloat.greatestFiniteMagnitude : size.height)
    for element in rendered.elements {
        #expect(
            window.contains(element.frame.integral.insetBy(dx: 1, dy: 1)),
            "「\(element.text)」 at \(element.frame) is outside the window \(window)",
            sourceLocation: sourceLocation)
    }
    for (index, one) in rendered.elements.enumerated() {
        for other in rendered.elements.dropFirst(index + 1) {
            let shared = one.frame.intersection(other.frame)
            #expect(
                shared.isNull || shared.width < 1 || shared.height < 1,
                "「\(one.text)」 \(one.frame) overlaps 「\(other.text)」 \(other.frame)",
                sourceLocation: sourceLocation)
        }
    }
    for control in controls {
        let frames = rendered.frames(of: control)
        #expect(frames.isEmpty == false, "no 「\(control)」 on screen", sourceLocation: sourceLocation)
        guard let minimum = minimumControl else { continue }
        for frame in frames {
            #expect(
                frame.width >= minimum && frame.height >= minimum,
                "「\(control)」 is \(frame.size), under \(minimum)×\(minimum) pt",
                sourceLocation: sourceLocation)
        }
    }
}

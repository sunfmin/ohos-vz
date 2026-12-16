// Track native buffers shared between Oniro's CPU producers and GLES compositor.
// The kernel also requests uploads from system RAM for GPU-rendered scanouts.
// Those uploads would replace a finished frame with stale bytes.
public struct VirglSurfaces {
    private struct Context {
        var views = [UInt32: UInt32]()
        var surfaces = [UInt32: UInt32]()
        var target: UInt32?
    }

    private var contexts = [UInt32: Context]()
    private var native = Set<UInt32>()
    private var rendered = Set<UInt32>()
    public private(set) var scalingPass: (source: UInt32, target: UInt32)?

    public init() {}

    public mutating func create(_ id: UInt32) { native.insert(id) }
    public mutating func destroyContext(_ id: UInt32) { contexts[id] = nil }
    public mutating func release(_ id: UInt32) {
        guard native.remove(id) != nil else { return }
        rendered.remove(id)
        for key in contexts.keys {
            guard var context = contexts[key] else { continue }
            context.views = context.views.filter { $0.value != id }
            context.surfaces = context.surfaces.filter { $0.value != id }
            if context.target == id { context.target = nil }
            contexts[key] = context
        }
    }

    public func isRendered(_ id: UInt32) -> Bool { rendered.contains(id) }

    // SUBMIT_3D contains a list of virgl_protocol.h commands, each with a
    // one-word header. Validate all lengths before changing resource ownership.
    public mutating func uploads(for words: [UInt32], willWrite: (UInt32) -> Void = { _ in }) -> Set<UInt32>? {
        scalingPass = nil
        guard words.count >= 8, words[6] == (words.count - 8) * 4 else { return nil }
        var offset = 8
        while offset < words.count {
            offset += 1 + Int(words[offset] >> 16)
        }
        guard offset == words.count else { return nil }

        var uploads = Set<UInt32>()
        var sampled: UInt32?
        var singlePass = true
        let id = words[4]
        var state = contexts.removeValue(forKey: id) ?? Context()
        offset = 8
        while offset < words.count {
            let header = words[offset]
            let count = Int(header >> 16)
            let object = (header >> 8) & 255
            let op = header & 255
            let data = offset + 1
            offset = data + count
            switch op {
            case 1 where count >= 2: // CREATE_OBJECT
                let handle = words[data], resource = words[data + 1]
                let tracked = native.contains(resource) ? resource : nil
                if object == 6 { state.views[handle] = tracked }
                if object == 8 { state.surfaces[handle] = tracked }
            case 3 where count >= 1: // DESTROY_OBJECT
                if object == 6 { state.views[words[data]] = nil }
                if object == 8 { state.surfaces[words[data]] = nil }
            case 5 where count >= 2: // SET_FRAMEBUFFER_STATE, first color buffer
                state.target = count > 2 ? state.surfaces[words[data + 2]] : nil
            case 7, 8: // CLEAR or DRAW_VBO
                // Oniro submits the final scale as one non-indexed triangle strip.
                // Never replay one draw from a multi-layer frame.
                if singlePass, op == 8, count == 12, offset == words.count,
                   words[data] == 0, words[data + 1] == 4, words[data + 2] == 5,
                   words[data + 3] == 0, words[data + 4] == 1,
                   let source = sampled, rendered.contains(source),
                   let target = state.target, target != source {
                    scalingPass = (source, target)
                }
                singlePass = false
                if let target = state.target {
                    willWrite(target)
                    rendered.insert(target)
                }
            case 10 where count >= 3: // SET_SAMPLER_VIEWS
                if count == 3, words[data] == 1, words[data + 1] == 0, sampled == nil {
                    sampled = state.views[words[data + 2]]
                } else {
                    singlePass = false
                }
                for handle in words[(data + 2)..<offset] {
                    if let buffer = state.views[handle], !rendered.contains(buffer) {
                        uploads.insert(buffer)
                    }
                }
            case 16 where count >= 4, 17 where count >= 1: // BLIT or RESOURCE_COPY_REGION
                singlePass = false
                let dest = words[data + (op == 16 ? 3 : 0)]
                if native.contains(dest) {
                    willWrite(dest)
                    rendered.insert(dest)
                }
            default: break
            }
        }
        contexts[id] = state
        return uploads
    }
}

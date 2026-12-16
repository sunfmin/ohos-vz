import Testing
@testable import OpenHarmonyKit

private func submit(_ commands: [UInt32], context: UInt32 = 1) -> [UInt32] {
    [0x207, 0, 0, 0, context, 0, UInt32(commands.count * 4), 0] + commands
}

@Test func nativeBufferIsUploadedUntilTheGPUWritesIt() {
    var owners = VirglSurfaces()
    owners.create(92)
    let sample: [UInt32] = [0x3000a, 0, 0, 7]
    let draw: [UInt32] = [0x20801, 6, 92, 0x30005, 1, 0, 6, 0x8]
    #expect(owners.uploads(for: submit([0x20601, 7, 92] + sample)) == [92])
    #expect(owners.uploads(for: submit(sample, context: 2)) == [])
    #expect(owners.uploads(for: submit(draw + [0x30005])) == nil)
    #expect(owners.isRendered(92) == false)
    #expect(owners.uploads(for: submit(draw + sample)) == [])
    #expect(owners.isRendered(92))
    owners.release(92)
    owners.create(92)
    #expect(owners.isRendered(92) == false)
    #expect(owners.uploads(for: submit(sample)) == [])
}

@Test func reusedContextHasNoStaleTextureBindings() {
    var owners = VirglSurfaces()
    owners.create(42)
    #expect(owners.uploads(for: submit([0x20601, 8, 42])) == [])
    owners.destroyContext(1)
    #expect(owners.uploads(for: submit([0x3000a, 0, 0, 8])) == [])
    #expect(owners.uploads(for: []) == nil)
}

@Test func onlyASingleCompositorQuadCanBeRepeatedAtWindowResolution() {
    var owners = VirglSurfaces()
    owners.create(42)
    owners.create(43)
    let buffers: [UInt32] = [0x20801, 4, 42, 0x20801, 5, 43, 0x20601, 6, 42]
    let quad: [UInt32] = [0xc0008, 0, 4, 5, 0, 1, 0, 0, 0, 0, 0, 3, 0]
    let copy: [UInt32] = [0x3000a, 1, 0, 6, 0x30005, 1, 0, 5] + quad
    _ = owners.uploads(for: submit(buffers + copy))
    #expect(owners.scalingPass == nil)
    _ = owners.uploads(for: submit([0x30005, 1, 0, 4, 7]))
    var changed = [UInt32]()
    _ = owners.uploads(for: submit(copy), willWrite: { changed.append($0) })
    #expect(changed == [43])
    _ = owners.uploads(for: submit([0x10011, 42, 0x30005]), willWrite: { changed.append($0) })
    #expect(changed == [43])
    _ = owners.uploads(for: submit(copy))
    #expect(owners.scalingPass?.source == 42)
    #expect(owners.scalingPass?.target == 43)
    for other in [copy + quad, [7] + copy, copy + [0x30005], quad] {
        _ = owners.uploads(for: submit(other))
        #expect(owners.scalingPass == nil)
    }
    owners.release(42)
    _ = owners.uploads(for: submit(copy))
    #expect(owners.scalingPass == nil)
}

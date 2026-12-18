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

@Test func blitAndCopyMarkNativeDestinationRenderedAndDisableScalingPass() {
    var owners = VirglSurfaces()
    owners.create(50)
    owners.create(51)
    owners.create(52)
    var written = [UInt32]()

    // RESOURCE_COPY_REGION (op 17, dest at data+0) marks native dest rendered and skips non-native.
    let copyToNative: [UInt32] = [0x10011, 50]
    let copyToUnknown: [UInt32] = [0x10011, 99]
    #expect(owners.uploads(for: submit(copyToNative + copyToUnknown), willWrite: { written.append($0) }) == [])
    #expect(written == [50])
    #expect(owners.isRendered(50))
    #expect(owners.isRendered(99) == false)

    // Sampling 50 now does not request a stale CPU upload.
    #expect(owners.uploads(for: submit([0x20601, 1, 50, 0x3000a, 1, 0, 1])) == [])

    // BLIT (op 16, count >= 4, dest at data+3) marks native dest rendered and disables singlePass.
    let bind: [UInt32] = [0x20801, 2, 52, 0x20601, 3, 50]
    let blitTo51: [UInt32] = [0x40010, 0, 0, 0, 51]
    let quad: [UInt32] = [0xc0008, 0, 4, 5, 0, 1, 0, 0, 0, 0, 0, 3, 0]
    let scaleAfterBlit: [UInt32] = bind + blitTo51 + [0x3000a, 1, 0, 3, 0x30005, 1, 0, 2] + quad
    written.removeAll()
    #expect(owners.uploads(for: submit(scaleAfterBlit), willWrite: { written.append($0) }) == [])
    #expect(written == [51, 52])
    #expect(owners.isRendered(51))
    #expect(owners.scalingPass == nil)
}

@Test func destroyedViewsAndSurfacesDoNotBindOldResources() {
    var owners = VirglSurfaces()
    owners.create(70)
    owners.create(71)

    // Create view handle 1 -> 70 and surface handle 2 -> 71, then destroy both via DESTROY_OBJECT (op 3).
    let setup: [UInt32] = [0x20601, 1, 70, 0x20801, 2, 71]
    #expect(owners.uploads(for: submit(setup)) == [])

    let destroyAndUse: [UInt32] = [
        0x10603, 1,             // DESTROY_OBJECT sampler view 1
        0x10803, 2,             // DESTROY_OBJECT surface 2
        0x3000a, 1, 0, 1,       // SET_SAMPLER_VIEWS using destroyed view 1
        0x30005, 1, 0, 2,       // SET_FRAMEBUFFER_STATE using destroyed surface 2
        0x8                     // DRAW_VBO
    ]
    var written = [UInt32]()
    #expect(owners.uploads(for: submit(destroyAndUse), willWrite: { written.append($0) }) == [])
    #expect(written.isEmpty)
    #expect(owners.isRendered(71) == false)
}

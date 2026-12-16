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

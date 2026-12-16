import Foundation
import Metal

// A synchronous, offscreen consumer for the device test. Convert the guest's
// XRGB or RGBA pixels to opaque BGRA. Guest EGL still uses its own renderer.
final class MetalScanout {
    private let commands: MTLCommandQueue
    private let output: MTLBuffer
    private let pipeline: MTLComputePipelineState
    private let size: MTLSize
    private let onFrame: (MTLBuffer, Int, Double) -> Void
    private var frames = 0
    enum Failure: Error { case missingResources }

    init(device: MTLDevice, width: Int, height: Int, onFrame: @escaping (MTLBuffer, Int, Double) -> Void)
        throws
    {
        let code = """
            #include <metal_stdlib>
            using namespace metal;
            kernel void present(device const uchar4 *src [[buffer(0)]], device uchar4 *out [[buffer(1)]],
                           constant uint4 &layout [[buffer(2)]], uint2 p [[thread_position_in_grid]]) {
                uchar4 v = src[p.y*layout.x+p.x];
                if (layout.z == 67 || layout.z == 134) v = v.bgra;
                v.a = 255;
                out[p.y*layout.y+p.x] = v;
            }
            """
        let library = try device.makeLibrary(source: code, options: nil)
        guard let function = library.makeFunction(name: "present"),
            let commands = device.makeCommandQueue(),
            let output = device.makeBuffer(length: width * height * 4, options: .storageModeShared)
        else { throw Failure.missingResources }
        self.pipeline = try device.makeComputePipelineState(function: function)
        self.commands = commands
        self.output = output
        self.size = MTLSize(width: width, height: height, depth: 1)
        self.onFrame = onFrame
    }

    func present(_ pixels: MTLBuffer, stride: Int, format: UInt32) -> Bool {
        guard let cmd = commands.makeCommandBuffer(), let encoder = cmd.makeComputeCommandEncoder() else {
            return false
        }
        encoder.setComputePipelineState(pipeline)
        encoder.setBuffer(pixels, offset: 0, index: 0)
        encoder.setBuffer(output, offset: 0, index: 1)
        var info = SIMD4<UInt32>(UInt32(stride), UInt32(size.width), format, 0)
        encoder.setBytes(&info, length: 16, index: 2)
        encoder.dispatchThreads(size, threadsPerThreadgroup: MTLSize(width: 16, height: 16, depth: 1))
        encoder.endEncoding()
        cmd.commit()
        cmd.waitUntilCompleted()
        guard cmd.status == .completed else { return false }
        frames += 1
        onFrame(output, frames, cmd.gpuEndTime - cmd.gpuStartTime)
        return true
    }
}

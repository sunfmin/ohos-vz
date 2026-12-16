# Local Metal build

This Apple silicon variant runs a trusted Oniro guest on macOS 27.2 or later.
It replaces the VZ display with a custom virtio GPU. The guest uses Mesa virgl
for GLES, the host runs virglrenderer and ANGLE Metal and a shared EGL context
presents the scanout to AppKit. CPU-written native surfaces need a texture
upload. The renderer processes guest commands in the host app. Use a private
development image. The standard Mac target keeps its VZ display.

## Build

Supply a local directory containing signed arm64 ANGLE libEGL.dylib and
libGLESv2.dylib with the Metal backend. From the repository root run
`Mac/Metal/build.sh "$angle"`. It verifies the pinned Homebrew virglrenderer
1.3.0 bottle and builds `Mac/.build/Metal/OpenHarmony GPU.app`. The second
argument can point at a cached bottle. Keep this build local.

Follow [guest setup](../README.md#prepare-the-guest) using a separate disk.
For this variant put the listed files under
`~/Library/Application Support/com.sunfmin.openharmony.gpu/`. Never share
writable disks between VMs. When switching a disposable guest from llvmpipe,
save `/data/service/el0/render_service/shader_cache` under a new name in
that guest and power it off before switching. Old ES 3.2 shaders can leave
the ES 3.0 desktop black. A fresh image has no such cache.

## Check

Launch the executable with `--frame-times` to log completed EGL swaps in
monotonic nanoseconds. These measure submission to the window. Check Calculator
digits, a CPU-written surface in Ghostty and repeated resizes back to the
original size. On a guest with Clock, switch to Timer, then back to Home.
Check that both still render without GPU command errors. ANGLE backends that
lack border clamping sample the nearest edge texel for this effect.
The guest retains its initial DRM timing. The ArkUI desktop and
the Metal layer resize on a 64-pixel grid. When Oniro scales a complete frame
to the boot mode in one draw, the host repeats that draw at the new size.
It uses the result only for a matching scanout. Other passes and frames in
transition use the normal DRM buffer, so some text can still be resampled.

From the repository root run
`Mac/Tests/Metal/bench.sh "$target" "$native" "$angle" --software`
against a test VM. It compares the same ARM64 loop and offscreen GLES workload
on both sides, checks the integer checksum and two pixel samples and reports
medians. The optional software pass can take tens of seconds. These timings
exclude frame presentation and input latency.

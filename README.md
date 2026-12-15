# ohos-vz

Boot OpenHarmony's arm64 Linux kernel (7.0 release, linux-6.6) on Apple Silicon with
Apple's Virtualization.framework, and measure how close to native it runs.

```sh
scripts/build-kernel.sh      # Apple container: clone + build kernel -> out/Image, out/busybox
scripts/build-launcher.sh    # swift: .build/release/ohvz, signed with com.apple.security.virtualization
zig cc -O2 -target aarch64-linux-musl -static bench/bench.c -o out/bench-linux
zig cc -O2 -target aarch64-macos bench/bench.c -o out/bench-macos
scripts/build-initramfs.sh   # busybox + bench -> out/initramfs.cpio.gz
scripts/run.sh               # shell in the guest; scripts/run.sh bench to benchmark
```

The kernel source lives in the volume `ohos-vz-kernel` (an Apple `container` volume) because the tree has
file names that differ only in case, which a default (case-insensitive) APFS volume breaks.

Userspace is busybox only for now; OpenHarmony's own init/samgr are not here yet.

# ohos-vz

Run OpenHarmony 7.0 (kernel and userspace) on Apple Silicon with Apple's
Virtualization.framework, no QEMU. See [Mac/README.md](Mac/README.md) for the
AppKit desktop host.

```sh
scripts/build-launcher.sh   # .build/release/ohvz, signed with com.apple.security.virtualization
scripts/fetch-oniro.sh      # prebuilt OpenHarmony 7.0 arm64 images (Eclipse Oniro, Apache-2.0)
scripts/run-ohos.sh         # boots to a root shell on the console; `exit` does not power off
```

`scripts/run-ohos.sh` boots Oniro's `emulator_arm64` images over virtio console
(`hvc0`), pads writable raw images to whole 512-byte sectors, and supports
`EXTRA_DISK=file` as read-only `/dev/block/vde` (used by `demo/` and `bench/`).
Use `scripts/crash-hunt.sh` for repeated fresh-VM runs, or
`scripts/build-kernel.sh` to build a plain defconfig kernel in an Apple
`container`.

## Autonomous device cold boot

For host-free OpenHarmony startup (no HDC, host proxy, or root console input),
build `vendor-autonomous.img` with `Mac/Guest/boot/prepare_vendor.py`, enable
`ohdev-bootd enable-autonomous`, and verify with `ohdev-doctor --require-autonomous`
or `scripts/verify-autonomous-boot.py` (using `ohvz --no-console-input --no-net`).
See [Mac/docs/adr/0011-autonomous-device-cold-boot.md](Mac/docs/adr/0011-autonomous-device-cold-boot.md).

## hdc from the Mac

Because VZ NAT has no host-to-guest route, `scripts/up.sh` boots the VM, runs
the guest reverse tunnel (`tools/revtun.c`) with `tools/revtun_host.py`, and
connects `hdc` to `127.0.0.1:58555`. Use `scripts/hdc.sh` to run guest commands
and `scripts/down.sh` to stop it all.

## Memory speed (4K guest pages on a 16K host)

Oniro's kernel has no transparent huge pages, so TLB reach dominates large-array
workloads under 4K guest pages; enable hugetlb (`echo 600 > /proc/sys/vm/nr_hugepages`
and `BENCH_HUGE=1`) to eliminate the slowdown. Recorded runs live in
`bench/results-hugetlb-2026-12-15.txt`.

# ohos-vz

Run OpenHarmony 7.0 (kernel and userspace) on Apple Silicon with Apple's
Virtualization.framework, no QEMU.

```sh
scripts/build-launcher.sh   # .build/release/ohvz, signed with com.apple.security.virtualization
scripts/fetch-oniro.sh      # prebuilt OpenHarmony 7.0 arm64 images (Eclipse Oniro, Apache-2.0), ~900 MB
scripts/run-ohos.sh         # boots to a root shell on the console in ~3 s; `exit` does not power off
```

The images are Oniro's `emulator_arm64` build; `run-ohos.sh` uses the same kernel
command line as Oniro's QEMU `run.sh`, with the virtio console (`hvc0`) instead of
PL011. `EXTRA_DISK=file` attaches one more read-only raw disk as `/dev/block/vde`
(how `demo/` and `bench/` get into the guest: a padded tar, `tar -xf /dev/block/vde`).

Known: VZ needs raw images sized in whole 512-byte sectors (run-ohos.sh pads the
writable copies); a stdin EOF on the serial port used to stop the VM (ohvz now
feeds the guest from its own pipe); "Internal Virtualization error" stops on this host were not VZ:
the host's memguard daemon (`/Library/LaunchDaemons/orca-studio.memguard.plist`,
every 10 s) kills the largest user process once total memory use passes 60 GB,
and the VM's XPC process (2–3 GB) is the largest. Its log
(`/var/root/.memguard/log`) has one kill line per stop. `scripts/crash-hunt.sh`
runs one benchmark test repeatedly on a fresh VM.

`scripts/build-kernel.sh` builds a plain defconfig kernel from OpenHarmony's
kernel_linux_6.6 in an Apple `container` (source in a case-sensitive volume);
it is not needed for the Oniro images.

## Autonomous device cold boot

For host-free OpenHarmony startup (no HDC, host proxy, or root console input),
build `vendor-autonomous.img` with `Mac/Guest/boot/prepare_vendor.py`, enable
`ohdev-bootd enable-autonomous`, and verify with `ohdev-doctor --require-autonomous`
or `scripts/verify-autonomous-boot.py` (which uses `ohvz --no-console-input` and
`--no-net`). See `Mac/docs/adr/0009-autonomous-device-cold-boot.md` for the
board-support boundary, reproducible image provisioning, and rollback to the
Mac VM path.

## hdc from the Mac

The VZ NAT network has no route from the host into the guest, so the guest dials
out: `scripts/up.sh` boots the VM, starts `tools/revtun` in the guest and
`tools/revtun_host.py` on the host, then connects the SDK's hdc to
`127.0.0.1:58555`. Use `scripts/hdc.sh shell …`; `scripts/down.sh` stops it all.

## Memory speed (4K guest pages on a 16K host)

`bench/results-hugetlb-2026-12-15.txt`: sieve(20M) 0.11–0.28 s with 4K pages,
0.038–0.044 s with 2 MB hugetlb pages (host native: 0.039 s). The slowdown is TLB
reach, and huge pages remove it (`echo 600 > /proc/sys/vm/nr_hugepages`,
`BENCH_HUGE=1`). The Oniro kernel has no THP.

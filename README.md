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
feeds the guest from its own pipe); one unexplained "Internal Virtualization error"
stop is still open.

`scripts/build-kernel.sh` builds a plain defconfig kernel from OpenHarmony's
kernel_linux_6.6 in an Apple `container` (source in a case-sensitive volume);
it is not needed for the Oniro images.

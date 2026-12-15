#!/bin/sh
# Pack rootfs/ + busybox + the benchmark into out/initramfs.cpio.gz.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d)
mkdir -p "$t/bin"
cp rootfs/init "$t/init"
cp out/busybox "$t/bin/busybox"
cp out/bench-linux "$t/bin/bench"
(cd "$t" && find . | cpio -o -H newc 2>/dev/null) | gzip -9 > out/initramfs.cpio.gz
rm -rf "$t"
ls -l out/initramfs.cpio.gz

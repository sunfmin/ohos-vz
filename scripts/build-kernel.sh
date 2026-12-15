#!/bin/sh
# Build OpenHarmony's arm64 Linux kernel for Virtualization.framework.
# Source lives in a docker volume (case-sensitive ext4); out/Image lands in the repo.
set -eu
cd "$(dirname "$0")/.."
REF=${OH_REF:-OpenHarmony-v7.0-Release}
docker build -q -t ohos-vz-builder scripts >/dev/null
docker run --rm -v ohos-vz-kernel:/src -v "$PWD/out:/out" -e REF="$REF" ohos-vz-builder sh -euc '
  cd /src
  [ -d linux/.git ] || git clone --depth 1 -b "$REF" https://gitcode.com/openharmony/kernel_linux_6.6.git linux
  cd linux
  git log -1 --format="kernel %h %ci" | tee /out/kernel-version.txt
  make defconfig >/dev/null
  # Everything the VZ devices need is built in, not modules.
  ./scripts/config -e VIRTIO -e VIRTIO_PCI -e VIRTIO_CONSOLE -e HVC_DRIVER \
    -e VIRTIO_BLK -e VIRTIO_NET -e VIRTIO_BALLOON -e HW_RANDOM_VIRTIO \
    -e FUSE_FS -e VIRTIO_FS -e BLK_DEV_INITRD -e DEVTMPFS -e DEVTMPFS_MOUNT
  make olddefconfig >/dev/null
  s=$(date +%s); make -j"$(nproc)" Image > /out/kernel-build.log 2>&1 || { tail -40 /out/kernel-build.log; exit 1; }; echo "kernel build $(( $(date +%s)-s ))s"
  cp arch/arm64/boot/Image /out/Image
  ls -l /out/Image
  cp /bin/busybox /out/busybox
'

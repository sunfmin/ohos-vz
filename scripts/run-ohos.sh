  # VZ only accepts raw images that are a whole number of 512-byte sectors.
  n=$(stat -f %z "$vm/$f"); r=$(( (n + 511) / 512 * 512 ))
  [ "$n" -eq "$r" ] || dd if=/dev/null of="$vm/$f" bs=1 count=0 seek="$r" 2>/dev/null
#!/bin/sh
# Boot OpenHarmony 7.0 (Oniro emulator_arm64 build) with Virtualization.framework.
# Images come from build/oniro/img (scripts/fetch-oniro.sh). The guest writes
# updater.img and userdata.img, so they are APFS clones in build/oniro/vm;
# delete that directory to start from factory state.
set -eu
cd "$(dirname "$0")/.."
img=build/oniro/img/images
vm=build/oniro/vm
mkdir -p "$vm"
for f in updater.img userdata.img; do
  [ -f "$vm/$f" ] || cp -c "$img/$f" "$vm/$f"
  # VZ only accepts raw images that are a whole number of 512-byte sectors.
  n=$(stat -f %z "$vm/$f"); r=$(( (n + 511) / 512 * 512 ))
  [ "$n" -eq "$r" ] || dd if=/dev/null of="$vm/$f" bs=1 count=0 seek="$r" 2>/dev/null
done
# /data is resized by the guest at boot; growing the file is enough.
size=$(( ${DATA_GB:-8} * 1024 * 1024 * 1024 ))
[ "$(stat -f %z "$vm/userdata.img")" -ge "$size" ] || dd if=/dev/null of="$vm/userdata.img" bs=1 count=0 seek="$size" 2>/dev/null

# Same kernel command line as Oniro's run.sh, with the virtio console (hvc0)
# in place of the PL011 serial port that VZ does not have.
# Disks: vda=updater(misc) vdb=system vdc=vendor vdd=userdata.
exec .build/release/ohvz --kernel "$img/Image" --initrd "$img/ramdisk.img" \
  --disk "$vm/updater.img" --disk-ro "$img/system.img" --disk-ro "$img/vendor.img" --disk "$vm/userdata.img" ${EXTRA_DISK:+--disk-ro "$EXTRA_DISK"} \
  --cpus "${CPUS:-4}" --mem "${MEM:-4096}" \
  --cmdline "ip=dhcp loglevel=${LOGLEVEL:-4} console=hvc0 panic=5 init=init root=/dev/ram0 rw ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000 ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"

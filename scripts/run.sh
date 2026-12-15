#!/bin/sh
# Boot out/Image + out/initramfs.cpio.gz with Virtualization.framework.
#   scripts/run.sh                 interactive shell (Ctrl-A is not special; type `poweroff -f` to exit)
#   scripts/run.sh bench           run the benchmark and power off
set -eu
cd "$(dirname "$0")/.."
extra=""
[ $# -gt 0 ] && extra="ohvz.run=$1"
exec .build/release/ohvz --kernel out/Image --initrd out/initramfs.cpio.gz \
  --share "$PWD" --cpus "${CPUS:-4}" --mem "${MEM:-2048}" \
  --cmdline "console=hvc0 rdinit=/init quiet $extra"

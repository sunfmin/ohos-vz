#!/bin/bash
# From the repository root, run Mac/Tests/VirtioGPU/run.sh on Apple silicon
# with macOS 27, Xcode 27 and the existing extracted Oniro image.
set -euo pipefail
cd "$(dirname "$0")/../../.."
mkdir -p Mac/.build
work=$(mktemp -d Mac/.build/scanout.XXXXXXXX)
# Only these test-owned files are disposable. Keep the source images read-only.
trap 'rm -f "$work"/{updater.img,userdata.img,scanout}; rmdir "$work"' EXIT
swiftc -swift-version 6 -target arm64-apple-macosx27.0 \
    Mac/Tests/VirtioGPU/*.swift Mac/Packages/OpenHarmonyKit/Sources/OpenHarmonyKit/Desktop.swift \
    -o "$work/scanout"
codesign -f -s - --entitlements ohvz.entitlements "$work/scanout"
if otool -L "$work/scanout" | grep -Ei 'UTM\.app|qemu|virglrenderer|spice'; then
    echo 'Unexpected emulator dependency' >&2
    exit 1
fi
for image in updater userdata; do
    cp -c "build/oniro/img/images/$image.img" "$work/"
    # VZ requires whole sectors. Extend only the disposable clones.
    size=$(stat -f %z "$work/$image.img")
    truncate -s "$(( (size + 511) / 512 * 512 ))" "$work/$image.img"
done
"$work/scanout" "$work"

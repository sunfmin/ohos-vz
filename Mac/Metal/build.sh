#!/bin/bash
# Local macOS 27.2+ Apple silicon build for a trusted development VM only.
# Usage: build.sh /path/to/ANGLE/lib [/path/to/cached/virglrenderer-bottle]
# Supply signed arm64 ANGLE dylibs with the Metal backend. No credentials required.
set -euo pipefail
cd "$(dirname "$0")/.."
angle=${1:?directory with ANGLE libEGL.dylib and libGLESv2.dylib required}
for name in EGL GLESv2; do codesign --verify --strict "$angle/lib$name.dylib"; done
work="$PWD/.build/Metal"
mkdir -p "$work"
sha=66b8d1919b5b787dea68a3c7671ecdfaef2c89b877c776ab7032ca41d1b06dc1
archive=${2:-"$work/$sha.tar.gz"}
if [[ ! -e "$archive" ]]; then
    curl --fail --location --max-time 30 -H 'Authorization: Bearer QQ==' \
        "https://ghcr.io/v2/homebrew/core/virglrenderer/blobs/sha256:$sha" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
printf '%s  %s\n' "$sha" "$archive" | shasum -a 256 -c -
tar -xf "$archive" -C "$work"
virgl="$work/virglrenderer/1.3.0"
include="$virgl/include/virgl"
lib=libvirglrenderer.1.dylib
cp -f "$virgl/lib/$lib" "$work/$lib"
chmod u+w "$work/$lib"
codesign --remove-signature "$work/$lib"
install_name_tool -id "@rpath/$lib" -change '@@HOMEBREW_PREFIX@@/opt/libepoxy/lib/libepoxy.0.dylib' \
    @loader_path/libOhGL.dylib "$work/$lib"
# Generate the dispatch slots from the pinned renderer's actual imports.
nm -um "$virgl/lib/$lib" | sed -nE 's/^.*_epoxy_(gl[A-Z][[:alnum:]_]+) .*/ENTRY(\1)/p' >"$work/entries.inc"
test -s "$work/entries.inc"
clang -arch arm64 -mmacosx-version-min=27.2 -O2 -Wall -Werror -I"$include" -I"$work" \
    -dynamiclib -install_name @rpath/libOhGL.dylib -compatibility_version 1.0.0 \
    -current_version 1.0.0 Metal/Renderer.c -o "$work/libOhGL.dylib" -Wl,-undefined,dynamic_lookup
for file in "$work/"{libOhGL,libvirglrenderer.1}.dylib; do codesign -f -s - "$file"; done
xcodegen generate --quiet
xcodebuild -quiet -project OpenHarmony.xcodeproj -scheme OpenHarmonyMac -configuration Release \
    -derivedDataPath .build/Metal/DerivedData -clonedSourcePackagesDirPath .build/gate/packages -destination 'platform=macOS,arch=arm64' \
    CODE_SIGNING_ALLOWED=NO PRODUCT_BUNDLE_IDENTIFIER=com.sunfmin.openharmony.gpu \
    MACOSX_DEPLOYMENT_TARGET=27.2 SWIFT_ACTIVE_COMPILATION_CONDITIONS=OHVZ_GPU \
    "SWIFT_OBJC_BRIDGING_HEADER=$PWD/Metal/Renderer.h" "HEADER_SEARCH_PATHS=$include" \
    "LIBRARY_SEARCH_PATHS=$work" "OTHER_LDFLAGS=-lOhGL -lvirglrenderer.1" build
app="$work/OpenHarmony GPU.app"
ditto ".build/Metal/DerivedData/Build/Products/Release/OpenHarmonyMac.app" "$app"
frameworks="$app/Contents/Frameworks"
mkdir -p "$frameworks"
cp "$work/"{libOhGL,libvirglrenderer.1}.dylib "$angle/"{libEGL,libGLESv2}.dylib "$frameworks/"
cp "$virgl/COPYING" "$app/Contents/Resources/virglrenderer-license.txt"
codesign --force --sign - --entitlements ../ohvz.entitlements "$app"
codesign --verify --deep --strict "$app"
echo "$app"

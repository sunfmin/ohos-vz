# OpenHarmony desktop on Apple silicon

AppKit host running an ARM64 Oniro development image in Virtualization.framework,
with pointer/touch forwarding, drag-and-drop HAP installation, adaptive Home,
and embedded Ghostty. See [Metal/README.md](Metal/README.md) for the local virtio-GPU
variant, [GLOSSARY.md](GLOSSARY.md) for terms, and `docs/adr/` for architecture decisions.

## Build and test

On macOS 15 or later, run from `Mac/` with Xcode and XcodeGen installed:

```sh
./gate.sh
xcodegen generate
xcodebuild -project OpenHarmony.xcodeproj -scheme OpenHarmonyMac -configuration Release \
  -derivedDataPath .build/gate/macOS -destination 'platform=macOS,arch=arm64' \
  CODE_SIGN_IDENTITY=- CODE_SIGN_STYLE=Manual build
codesign --force --sign - --entitlements ../ohvz.entitlements \
  .build/gate/macOS/Build/Products/Release/OpenHarmonyMac.app
```

## Prepare the guest

This development host requires a trusted emulator disk with a root serial
console, a private NAT address, TCP HDC, and `/dev/uinput`. Keep it on a
private network; no images, root filesystems, or credentials ship in Git.

With a writable guest running (`$target` = HDC target, `$native` = OpenHarmony
SDK native dir), build and install the guest input helper from `Mac/`:

```sh
mkdir -p .build/guest
hdc=../build/sdk/toolchains/hdc
"$hdc" -t "$target" file recv /system/lib64/libdm.z.so .build/guest/libdm.z.so
"$hdc" -t "$target" file recv /system/lib64/platformsdk/libmmi-client.z.so .build/guest/libmmi-client.z.so
Guest/build.sh "$native" .build/guest/libdm.z.so .build/guest/libmmi-client.z.so .build/guest/ohvz-desktop
"$hdc" -t "$target" shell 'mkdir -p /data/tools'
"$hdc" -t "$target" file send .build/guest/ohvz-desktop /data/tools/ohvz-desktop
"$hdc" -t "$target" shell 'chmod 700 /data/tools/ohvz-desktop'
```

After a clean shutdown, place private copies of `Image`, `ramdisk.img`,
`system.img`, `vendor.img`, `updater.img`, and `userdata.img` plus `hdc` and
`libusb_shared.dylib` from the SDK toolchains directory under
`~/Library/Application Support/com.sunfmin.openharmony/` (mode `0700`). Never
share writable images with a running VM.

## Audio, Home, and Ghostty

- **Audio**: run `uv run --offline --no-project python Guest/Audio/prepare.py "$native"`
  from `Mac/` and place the built `vendor-audio.img` beside `vendor.img`; verify
  playback with `Tests/Audio/replay.sh`.
- **Adaptive Home**: prepare and install the launcher HAP from `Mac/`:

```sh
uv run --offline --no-project python Guest/Launcher/prepare.py "$target"
(cd .build/launcher && hvigorw --mode module -p product=default \
  -p module=entry@default -p buildMode=debug assembleHap --no-daemon)
"$hdc" -t "$target" install -r .build/launcher/entry/build/default/outputs/default/entry-default-unsigned.hap
```

- **Ghostty**: prepare an ARM64 Alpine userland at `/data/tools/ghostty` with
  `Guest/ghostty` scripts, build the static bridge with
  `zig cc -target aarch64-linux-musl -static -O2 Guest/ghostty/bridge.c -o .build/guest/bridge`,
  then build and install `Guest/Terminal` with `ohpm install`, Hvigor, and HDC.

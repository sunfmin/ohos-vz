# OpenHarmony desktop on Apple silicon

The AppKit window runs an ARM64 Oniro development image in Virtualization.framework.
Drag any edge. The guest changes its logical resolution while the physical
virtio scanout stays fixed. The host draws the arrow, forwards its position
to OpenHarmony and maps clicks, drags and scrolling to one touchscreen contact.
Right click goes back. Use ⌘1 for Home, ⌘2 for Ghostty and ⌘[ for Back.

## Build and test

On macOS 15 or later, run these commands from Mac with Xcode and XcodeGen installed.

```sh
./gate.sh
xcodegen generate
xcodebuild -project OpenHarmony.xcodeproj -scheme OpenHarmonyMac -configuration Release \
  -derivedDataPath .build/gate/macOS -destination 'platform=macOS,arch=arm64' \
  CODE_SIGN_IDENTITY=- CODE_SIGN_STYLE=Manual build
codesign --force --sign - --entitlements ../ohvz.entitlements \
  .build/gate/macOS/Build/Products/Release/OpenHarmonyMac.app
```

The gate checks the host package and renders light and dark windows without booting a VM.
For a live check, resize across portrait and landscape, open Calculator and try Ghostty.
Compare the guest's `snapshot_display` dimensions and `hidumper -s 3101 -a '-c'`
cursor coordinates with the window content excluding its title and footer.
For an automated check, copy Guest/check-pointer.sh to an idle test VM and run it
with sh. It checks two aspect ratios across an idle period and restores the viewport.

## Prepare the guest

This is a development build. It needs a trusted emulator disk with a root serial
console, a private 192.168.x.x NAT address, TCP HDC on 55555 and /dev/uinput.
It boots with four virtual CPUs and 4 GiB RAM. Keep this debug guest on a private
network. No images, terminal root filesystem or account credentials ship in Git.

Prepare a separate writable guest using the repository's Oniro boot tooling.
While that guest is running, set the shell variables `target` to its HDC target and
`native` to the OpenHarmony SDK native directory. Run from Mac.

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

The helper links against platform APIs in the tested image. Rebuild and check their
signatures when changing images. At boot the app uses HDC to start the helper
after checking the serial session ID. Interactive events travel over the VM console.

After a clean shutdown, place private copies of Image, ramdisk.img, system.img,
vendor.img, updater.img and the prepared userdata.img under
`~/Library/Application Support/com.sunfmin.openharmony/` (mode 0700).
Copy hdc and libusb_shared.dylib from the same SDK toolchains directory there too.
Never share writable images with a running VM. The desktop writes directly to its
own updater and userdata images.

## Optional Ghostty integration

Build Guest/Terminal with DevEco Studio (SDK 26) and install the entry HAP on
the development guest. This ArkUI app displays a real Ghostty session and
sends text or shortcut keys to it. It requires a separately prepared ARM64
Alpine userland at /data/tools/ghostty, with Ghostty, Xvnc, Openbox, D-Bus,
Mesa software rendering, X11, Imlib2 with PNG support, xclip, xdotool,
xauth, xset, mcookie, fonts and their dependencies.

Place start and enter from Guest/ghostty in that directory. Put launch,
startghost, talk and a musl build of frames.c linked against X11 and Imlib2 in
its root subdirectory. The mount points include dev, proc, sys, tmp, run and oh.
The private mount namespace exposes the guest filesystem to the terminal.
Xvnc uses a local socket with TCP disabled. The terminal picture is 720 × 1080
and fits inside the ArkUI window. Type in its command field and press Return.
This terminal runs a privileged shell inside the development guest. Use only
trusted software and keep credentials out of shared images.

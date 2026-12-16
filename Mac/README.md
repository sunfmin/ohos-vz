# OpenHarmony desktop on Apple silicon

The AppKit window runs an ARM64 Oniro development image in Virtualization.framework.
Drag any edge. At boot, the virtio display uses the window's backing pixels
within a 3840-pixel edge and a 4K pixel budget. On resize the host requests a
new virtio mode and updates the guest's logical resolution. This Oniro image
keeps the boot mode. The [Metal build](Metal/README.md) can present the final
compositor pass at the new resolution. With the standard VZ display, reopen
the window at its new size for the sharpest text. The host draws the arrow, forwards its position
to OpenHarmony and maps clicks, drags and scrolling to one touchscreen contact.
Right click goes back. Swipe up from the bottom edge or use ⌘1 for Home.
Use ⌘2 for Ghostty, ⌘3 for the original
system launcher and ⌘[ for Back. The adaptive home screen is an ArkUI app.
It keeps all 14 entries from the tested image accessible at 2× density.
The original SceneBoard launcher retains its portrait layout in landscape.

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
after checking the serial session ID. If HDC cannot connect directly, the app
offers a single loopback connection via macOS nc to the same guest. Interactive
events travel over the VM consoles. The host sends the Mac time zone during
boot. When the input helper exits, the guest replaces its FIFO and restarts
the helper. The host restores the current viewport and discards stale input.

After a clean shutdown, place private copies of Image, ramdisk.img, system.img,
vendor.img, updater.img and the prepared userdata.img under
`~/Library/Application Support/com.sunfmin.openharmony/` (mode 0700).
Copy hdc and libusb_shared.dylib from the same SDK toolchains directory there too.
Never share writable images with a running VM. The desktop writes directly to its
own updater and userdata images.

## Mac speakers and microphone

For the Oniro v7.0.5 image, run from Mac with the same SDK as above.

```sh
uv run --offline --no-project python Guest/Audio/prepare.py "$native"
```

Copy `.build/vendor-audio.img` alongside the VM's original `vendor.img`.
The builder checks the original image digest before installing the two HDI
adapters into a copy. The VM uses that copy read-only at the next boot.
Move the copy aside while stopped to return to the original image.

The guest mixer sends 44.1 kHz stereo PCM to the Mac's default output.
Pair Bluetooth devices with macOS and select the output in Control Center.
Select the input separately in Sound settings. For microphone access, choose
设备 → 启用麦克风 each session, allow macOS access and grant the guest app
its own recording permission. The Mac opens input only during guest reads.
Turning the menu item off returns silence. Input is mono on both channels.

After `./gate.sh`, run `Tests/Audio/replay.sh` on a Mac with an output device.
It sends three bursts of digital silence through the playback port and checks
that Core Audio returns every buffer across idle stops and restarts.

## Installing an app

After boot, drop one trusted local entry `.hap` onto the window or choose
设备 → 安装 HAP… (⌘O). The guest package manager checks the package. Dropping
the same bundle again requests an update. The installer refuses to replace
preinstalled apps, Home or Ghostty. It requests no extra permissions.

Use the current adaptive Home on this development image (user 100). The Mac
publishes one tile per bundle in Home's private storage and brings Home forward
after a successful install with a visible main ability. Standard PNG icons
under `resources/base/media` are supported. Other apps show an initial.
Packages installed or removed outside the window do not sync automatically.
The Mac does not rebuild Home or need DevEco Studio for each drop.

## Adaptive home

After installing Ghostty, prepare the launcher from Mac against the same
guest. The build reads its installed HAPs and wallpaper into the ignored
.build directory. The catalog in Guest/Launcher/prepare.py targets this
Oniro image. It also includes Huawei's [ToDoList](https://gitcode.com/HarmonyOS_Codelabs/ToDoList)
and [HealthyLife](https://gitcode.com/HarmonyOS_Codelabs/HealthyLife) samples when
installed, plus Clock on images that provision it. Rebuild to change these
built-in entries. Ordinary drops use the runtime tiles above.
Use the same DevEco Studio SDK and Hvigor as the terminal.

```sh
uv run --offline --no-project python Guest/Launcher/prepare.py "$target"
(cd .build/launcher && hvigorw --mode module -p product=default \
  -p module=entry@default -p buildMode=debug assembleHap --no-daemon)
"$hdc" -t "$target" install -r .build/launcher/entry/build/default/outputs/default/entry-default-unsigned.hap
```

Check Home at 720×720, 792×1550 and 3240×1994 with density 2.
Verify that all 14 base targets and any optional entries are reachable, then
open Calculator, go Home and open Ghostty. Without the launcher installed,
the guest helper falls back to the system Home key.

On a test guest, drop a new entry HAP with Home already visible. Launch
its tile, update with the same file, then reboot and verify exactly one
working tile remains. Check a malformed file leaves Home unchanged.

## Live Ghostty

Open Ghostty from the launcher or with ⌘2. Type directly into the terminal.
Tap the terminal for the guest keyboard. The terminal resizes above it.
Use the keyboard's down arrow to dismiss it and tap again to reopen it.
Use ⌘= to enlarge the type, ⌘− to shrink it and ⌘0 to reset it.
Drag to select, use ⌘C to copy the X primary selection, ⌘V to paste plain text,
and Control-C to interrupt a process. Clipboard transfers are user-initiated
and limited to 64 KiB. Scroll to browse history. Returning Home disconnects
the page from the input port and leaves the shell running.

The ArkTS page presents an XComponent. Its C++ renderer receives changed
rectangles over a private Unix socket using RFB 3.8 and presents them to
a native window. ExtendedDesktopSize changes the actual terminal geometry.
The second virtio console carries key, scroll and clipboard messages while
the page is visible. It never evaluates input as a host or guest script.

Prepare an ARM64 Alpine userland at /data/tools/ghostty in the guest with
Ghostty, Xvnc, Openbox, X11, D-Bus, Mesa software rendering, xclip, xauth,
xset, mcookie, BusyBox applets, fonts and their dependencies. Include xdotool
to minimize the hidden X11 window while its shell keeps running. Mount points
include dev, proc, sys, tmp, run and oh. Build the bridge from Mac with

```sh
zig cc -target aarch64-linux-musl -static -O2 Guest/ghostty/bridge.c -o .build/guest/bridge
```

Install start and enter from Guest/ghostty in the Alpine directory. Put
launch, startghost, talk and the executable bridge in its root subdirectory.
Build Guest/Terminal using DevEco Studio SDK 26 with the matching native SDK.
Run `ohpm install` in Guest/Terminal to resolve the local native type definitions,
then build the entry HAP with Hvigor and install it with HDC on the guest.
Start the Mac host with the updated disk. The scripts wait for the ArkUI
application files directory before launching Xvnc. TCP is disabled.
The terminal runs a privileged shell in a private mount namespace with
access to the guest filesystem. Only use trusted software. Account files
and machine-specific network settings must stay outside Git.

To check a new image, type a short command with a correction, confirm
that the shell receives it on Return, select the output and copy it, and
paste non-ASCII text. Print enough lines to scroll, resize from portrait
to landscape and verify the PTY changes rows and columns. Check that
Home restores ordinary desktop input and reopening retains shell state.
With no host keyboard, tap the prompt, type `pwx`, backspace, type `d` and
press Return. Repeat in portrait. Check that dragging to select leaves the
keyboard hidden and that a background command finishes across app switches.

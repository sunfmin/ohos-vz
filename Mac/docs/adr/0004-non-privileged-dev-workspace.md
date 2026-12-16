# Isolate device development in a non-privileged Linux workspace

The existing Ghostty terminal enters `/oh` as `uid=0` with the OpenHarmony root filesystem, `/dev/hvc*` host serial consoles, and `/data` mounted read-write. Running project builds, tests, or future local agents in that shell exposes host control ports, system partitions, and unrelated app data.

## Decision

- Deliver a reproducible, uninstallable non-privileged Linux developer workspace under `/data/dev` on OpenHarmony (`Mac/Guest/devspace/`), separate from the debug root shell (`/root/talk`, `hdc shell`, and `hvc0`).
- Isolate each project with a static ARM64 musl launcher (`ohdev-enter`) that enters a private mount namespace (plus PID namespace for non-interactive commands), constructs a read-only `tmpfs` rootfs, bind-mounts read-only base userland (`/bin`, `/lib`, `/usr`, `/etc/ssl`) by reusing `/data/tools/ghostty` (falling back to a standalone runtime base on bare images), and bind-mounts read-only Git (`/opt/dev`), Zig (`/opt/zig`), and local read-only sources (`/sources`).
- Mount a private `/dev` containing only `null`, `zero`, `full`, `random`, `urandom`, `tty`, `pts` (`newinstance`), `shm`, and `fd`/`stdin`/`stdout`/`stderr` symlinks; host serial consoles (`hvc*`), `uinput`, `ohvz-*` FIFOs, `/oh`, `/system`, `/vendor`, and `/data` are absent.
- Assign each project a persistent unique non-root UID/GID in `50001..59999` (disjoint from OpenHarmony system UIDs `0..10000` and user-100 app UIDs `20010000+`), enforce `0700` ownership on `/data/dev/projects/<name>/{workspace,home}`, mount only the selected project's directories into `/workspace` and `/home/dev`, close file descriptors `>= 3`, clear all capability sets, set `PR_SET_NO_NEW_PRIVS`, and pass a whitelisted environment.
- Route Ghostty through `Mac/Guest/ghostty/session`, which invokes `ohdev-enter --host-root /oh --shell` when `/oh/data/dev/runtime/enabled` exists and falls back to `/root/talk` otherwise, keeping Ghostty's ArkUI surface, IME soft keyboard, RFB portrait/landscape resize, and minimize/activate background behavior unchanged.
- Keep `/data/dev/runtime` strictly separate from `/data/dev/projects` so `ohdev uninstall` removes the runtime and reverts Ghostty to `/root/talk` without deleting repositories or uncommitted edits.

## Considered Options

- **Reuse the existing Ghostty root debug shell**: zero setup cost, but exposes `uid=0`, `/dev/hvc*`, `/oh`, and every project to all build and test commands.
- **Layer Git and Zig directly into `/data/tools/ghostty`**: couples runtime uninstall to the display userland and complicates clean rollback.
- **Require overlayfs**: unavailable on the Oniro 6.6.101 emulator kernel (`/proc/filesystems` has no `overlay`), so read-only `tmpfs` + two-step `MS_BIND`/`MS_REMOUNT|MS_RDONLY` mounts are used instead.

## Limits and Measurements

Measured on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 images (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM) through `factorium worker exclusive`:

- `python3 Mac/Guest/devspace/prepare.py build`: 7.96s cold, produces 370 MiB sector-padded bundle tar reusing `/data/tools/ghostty` (`git 2.56.1`, `zig 0.16.0`, static `ohdev-enter`, read-only `zig-math.git`); `--standalone-base` builds in 7.42s (389 MiB).
- On-device install from read-only block device (`tar -xf /dev/block/vde` + `install.sh`): 1.72s on Ghostty desktop image (boot 2.12s).
- Full offline local workflow inside `uid=50001(dev-default)` (`git clone /sources/zig-math.git`, initial `zig build test`, break `add()`, observe test failure, fix + add `subtract()`, pass `zig build test`, `git commit`, `git diff`, `git log`): 10.36s total; repeatable after reboot with no attached bundle disk or Mac proxy (reboot 2.29s).
- Offline guest suite (`./Mac/Tests/Guest/run.sh`): compiles and runs `devspace_test.c` (name/UID/device/meta/env/symlink containment policy) and packaging/shell syntax checks without a VM.

## Consequences

Subsequent device-side build, preview, and AI execution features invoke `ohdev exec <project> -- <cmd>` instead of running commands in the root debug shell. Disabling (`ohdev disable`) or uninstalling (`ohdev uninstall`) removes the dev runtime and restores Ghostty's `/root/talk` entry while preserving `/data/dev/projects`.

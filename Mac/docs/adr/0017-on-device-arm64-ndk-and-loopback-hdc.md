# Optional on-device ARM64 NDK and loopback hdc

After on-device pure-ArkUI builds (`Mac/docs/adr/0015-on-device-arkui-hap-toolchain.md`), C++ NAPI modules lacked an ARM64 NDK in `ohdev`, and `hvc0`/Ghostty (`fTokenId=0`) lacked OpenHarmony's `shell` AccessToken to run `bm`/`aa` without Mac HDC.

## Decision

- Cross-compile static `aarch64-linux-musl` OpenHarmony 7.0 `hdc` (`Mac/Guest/devspace/build_ohsdk_hdc.py`) from pinned `developtools_hdc`, `bounds_checking_function`, and `lz4` (`OpenHarmony-v7.0-Release`) with a TCP-only libusb stub, staged at `/data/dev/runtime/ohsdk/bin/hdc` and `/data/tools/hdc`.
- Auto-route `bm`/`aa` in `Mac/Guest/devspace/ohhap` via loopback `hdc` (`127.0.0.1:18710` -> `127.0.0.1:55555` `hdcd`) when direct `bm` fails AccessToken checks, preserving AccessToken, BMS signature, and protected-bundle checks.
- Add `--with-ndk` to `Mac/Guest/devspace/prepare_ohsdk.py` pairing Alpine aarch64 Clang/LLD/LLVM 21, CMake, and Ninja with API 26 `native/sysroot`, `libc++`, `compiler-rt`, `ohos.toolchain.cmake`, `Platform/OHOS.cmake`, and a `libssp_nonshared.a` stub; extend `ohdev-enter` `LD_LIBRARY_PATH` and `ohhap doctor`.
- Keep `panda_guard` and desktop IDE `previewer` unbundled (ArkUI runs natively on device) and use Oniro 7.0's built-in `/system/bin/ark_aot_compiler` for AOT.

## Considered Options

- **Loosen BMS signature or AccessToken checks**: rejected; breaks platform security.
- **Keep Mac HDC proxy for `bm`**: fails when disconnected (`--no-net`).
- **Build LLVM/Maple host `ark_aot_compiler`**: redundant with `/system/bin/ark_aot_compiler`.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM, `ohvz --no-net`, zero Mac network/HDC; VM, not hardware):

- Static ARM64 `hdc` `Ver: 3.2.0f` (5.9 MiB) builds in 8.5s; `prepare_ohsdk.py build --with-ndk` builds a 1.2 GiB tar.
- `scripts/verify-ohsdk-optional.py` (76.7s full / 46.0s reused): `AArch64` ELF + rc 0 in `ohdev` (`uid=50002`) for `hdc`, `clang`/`clang++` 21.1.8, `ld.lld` 21.1.8, `llvm-ar`, `cmake` 4.5.1, `ninja` 1.13.2; CMake+Ninja NAPI `libohoslab_napi.so` (221,976 B, `DT_NEEDED` `libace_napi.z.so`, `libhilog_ndk.z.so`, `libc++_shared.so`, `libc.so`); `/system/bin/ark_aot_compiler` `.abc` -> 12,400 B `.an` + 496 B `.ai` (rc 0).
- Ghostty chroot (`unshare -m sh /data/tools/ghostty/enter -> /oh`, `fTokenId=0`, `--no-net`): direct `bm` blocked; `ohhap build` (`v1.0.1`), `try` (`v1.0.2`), `rollback` (`v1.0.1`), `bm dump -n`, unsigned-HAP/protected-bundle rejection, and undo pass via loopback `hdc`.
- `./Mac/Tests/Guest/run.sh`: verifies NDK wrappers, ARM64 ELF checks, and loopback `hdc` routing offline.

## Consequences

`ohhap uninstall-app` and `ohhap uninstall-toolchain` stop loopback `hdc` and remove `/data/dev/runtime/ohsdk` and `/data/tools/hdc` while keeping `/data/dev/projects` and protected bundles. Autonomous mode (`Mac/docs/adr/0011-autonomous-device-cold-boot.md`) disables `hdcd`.

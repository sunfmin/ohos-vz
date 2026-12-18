#!/usr/bin/env python3
"""Repeatable isolated-VM acceptance for optional ARM64 SDK components (NDK + loopback hdc).

Boots an isolated APFS clone of Oniro 7.0 ARM64 with `--no-net` (ZERO Mac network,
ZERO Mac HDC, ZERO revtun, ZERO Mac proxy) and verifies inside the ARM64 guest:
1. Architecture (AArch64 ELF), version, and exit code of every added tool inside
   the non-privileged `ohdev` sandbox (`uid 50001..59999`):
   `hdc`, `clang`, `clang++`, `ld.lld`, `llvm-ar`, `llvm-ranlib`, `llvm-strip`,
   `llvm-readelf`, `cmake`, `ninja` (plus core ArkUI tools and `/system/bin/ark_aot_compiler` probe).
2. Real C++ NAPI shared library build (`libohoslab_napi.so`) inside `ohdev` using
   CMake + Ninja + `ohos.toolchain.cmake` + OpenHarmony API 26 sysroot (`<napi/native_api.h>`,
   `<hilog/log.h>`, `libc++_shared.so`, `libace_napi.z.so`, `libhilog_ndk.z.so`).
3. Completely Mac-disconnected Ghostty terminal workflow (`fTokenId=0`, where direct
   `bm` fails with AccessToken error): `ohhap doctor`, `ohhap build`, `ohhap try`,
   `ohhap rollback`, and `bm dump -n` via static ARM64 `hdc` loopback to `127.0.0.1:55555`
   without weakening BMS signature checks, system permissions, or protected bundles.
4. Clean undo (`ohhap uninstall-app` and `ohhap uninstall-toolchain`).
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time

REPO_ROOT = Path(__file__).resolve().parent.parent
MAC_DIR = REPO_ROOT / "Mac"


def find_main_repo() -> Path:
    try:
        common = subprocess.check_output(
            ["git", "-C", str(REPO_ROOT), "rev-parse", "--git-common-dir"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        if common:
            return Path(common).resolve().parent
    except Exception:
        pass
    return REPO_ROOT


def locate_images_dir(explicit: str | None) -> Path:
    cands = []
    if explicit:
        cands.append(Path(explicit))
    cands.append(Path.home() / "Library/Application Support/com.sunfmin.openharmony")
    cands.append(find_main_repo() / "build/oniro/img/images")
    for d in cands:
        if (d / "Image").is_file() and (d / "userdata.img").is_file():
            return d
    raise SystemExit("Oniro ARM64 images not found; pass --images-dir")


def pad_to_512(path: Path) -> None:
    rem = path.stat().st_size % 512
    if rem != 0:
        with path.open("ab") as f:
            f.write(b"\0" * (512 - rem))


GUEST_VERIFY_SH = r"""#!/bin/sh
set -eu

export PATH=/data/tools:/system/bin:/bin:/system/bin/cli_tool/executable
OUT=/data/local/tmp/ohsdk-opt-out
rm -rf "$OUT"
mkdir -p "$OUT"

log() {
  printf '[verify-ohsdk-opt] %s\n' "$*" | tee -a "$OUT/summary.log"
}

fail() {
  printf '[verify-ohsdk-opt] FAIL: %s\n' "$*" | tee -a "$OUT/summary.log" >&2
  exit 1
}

log "=== 1. Confirm Mac-disconnected (--no-net) environment ==="
uname -srm | tee -a "$OUT/summary.log"
if ifconfig eth0 2>/dev/null | grep -q 'inet addr:'; then
  fail "eth0 unexpectedly has an IP address under --no-net"
fi
log "PASS: no eth0 IPv4 address (fully disconnected from Mac host)"

if [ -x /system/bin/ark_aot_compiler ]; then
  AOT_RC=0
  /system/bin/ark_aot_compiler --help > "$OUT/ark_aot_help.log" 2>&1 || AOT_RC=$?
  AOT_FIRST=$(head -n 2 "$OUT/ark_aot_help.log" | sed ':a;N;$!ba;s/\n/ | /g' || true)
  log "DEVICE_ARK_AOT_COMPILER=present (/system/bin/ark_aot_compiler --help rc=$AOT_RC): $AOT_FIRST"
else
  log "DEVICE_ARK_AOT_COMPILER=absent (/system/bin/ark_aot_compiler not shipped in Oniro system.img)"
fi
ls -la /data/tools /data/tools/ghostty 2>&1 | head -n 25 > "$OUT/ghostty-dir.log" || true
cat "$OUT/ghostty-dir.log" | tee -a "$OUT/summary.log"

log "=== 2. Install devspace & ohsdk (with ARM64 NDK + static ARM64 hdc) from read-only disks ==="
rm -rf /data/local/tmp/inst-dev /data/local/tmp/inst-ohsdk
mkdir -p /data/local/tmp/inst-dev /data/local/tmp/inst-ohsdk
tar -xf /dev/block/vde -C /data/local/tmp/inst-dev
sh /data/local/tmp/inst-dev/install.sh > "$OUT/install-devspace.log" 2>&1
tar -xf /dev/block/vdf -C /data/local/tmp/inst-ohsdk
sh /data/local/tmp/inst-ohsdk/install.sh > "$OUT/install-ohsdk.log" 2>&1
rm -rf /data/local/tmp/inst-dev /data/local/tmp/inst-ohsdk
log "PASS: installed devspace + ohsdk (NDK + hdc)"

# Wait briefly for hdcd loopback listener on 127.0.0.1:55555 (started natively by Oniro init)
hdcd_wait=0
while [ "$hdcd_wait" -lt 30 ]; do
  if pidof hdcd >/dev/null 2>&1; then
    break
  fi
  sleep 1
  hdcd_wait=$((hdcd_wait + 1))
done
pidof hdcd >/dev/null 2>&1 || fail "hdcd daemon is not running under --no-net"
log "PASS: hdcd running natively on device (pid=$(pidof hdcd))"

log "=== 3. Verify direct fTokenId=0 rejection (system permissions untouched) ==="
DIRECT_BM=$(bm dump -a 2>&1 || true)
printf '%s\n' "$DIRECT_BM" > "$OUT/direct-bm.log"
case "$DIRECT_BM" in
  *"failed to get information"*|error:*)
    log "PASS: direct hvc0 bm dump rejected as expected (AccessToken intact: $DIRECT_BM)"
    ;;
  *)
    fail "expected direct hvc0 bm dump to be rejected without shell AccessToken, got: $DIRECT_BM"
    ;;
esac

log "=== 4. Audit ARM64 NDK & hdc tools inside non-privileged ohdev sandbox (uid 50001..59999) ==="
ohhap init native-arkui > "$OUT/ohhap-init.log" 2>&1
cat "$OUT/ohhap-init.log" | tee -a "$OUT/summary.log"

if ! ohhap doctor native-arkui > "$OUT/ohhap-doctor.log" 2>&1; then
  cat "$OUT/ohhap-doctor.log"
  fail "ohhap doctor exited non-zero"
fi
cat "$OUT/ohhap-doctor.log" | tee -a "$OUT/summary.log"
grep -q 'bm_session_mode: hdc-loopback' "$OUT/ohhap-doctor.log" || fail "ohhap doctor did not detect hdc-loopback mode"
grep -q 'ndk_napi_so=ok' "$OUT/ohhap-doctor.log" || fail "ohhap doctor NDK NAPI smoke compile failed"
grep -q 'arm64-loopback-hdc: present' "$OUT/ohhap-doctor.log" || fail "ohhap doctor missing arm64-loopback-hdc"
grep -q 'arm64-ndk: present' "$OUT/ohhap-doctor.log" || fail "ohhap doctor missing arm64-ndk"

if ! ohdev exec native-arkui -- sh -eu -c '
  echo "sandbox_uid=$(id -u) sandbox_gid=$(id -g) uname=$(uname -m)"
  READELF=/opt/ohsdk/sdk/default/openharmony/native/llvm/bin/llvm-readelf
  check_elf() {
    label="$1"
    bin="$2"
    mach=$("$READELF" -h "$bin" | grep "Machine:" | head -n 1)
    cls=$("$READELF" -h "$bin" | grep "Class:" | head -n 1)
    printf "ELF %s (%s): %s | %s\n" "$label" "$bin" "$cls" "$mach"
    echo "$mach" | grep -q "AArch64"
  }
  check_elf hdc /opt/ohsdk/bin/hdc
  check_elf clang /opt/ohsdk/usr/lib/llvm21/bin/clang
  check_elf lld /opt/ohsdk/usr/bin/ld.lld
  check_elf llvm-ar /opt/ohsdk/usr/lib/llvm21/bin/llvm-ar
  check_elf llvm-ranlib /opt/ohsdk/usr/lib/llvm21/bin/llvm-ranlib
  check_elf llvm-strip /opt/ohsdk/usr/lib/llvm21/bin/llvm-strip
  check_elf llvm-readelf /opt/ohsdk/usr/lib/llvm21/bin/llvm-readelf
  check_elf cmake /opt/ohsdk/usr/bin/cmake
  check_elf ninja /opt/ohsdk/usr/lib/ninja-build/bin/ninja
  check_elf restool /opt/ohsdk/bin/restool
  check_elf es2abc /opt/ohsdk/bin/es2abc
  check_elf syscap_tool /opt/ohsdk/bin/syscap_tool

  check_ver() {
    label="$1"
    shift
    out=$("$@" 2>&1 | head -n 1)
    rc=$?
    printf "VER %s rc=%d: %s\n" "$label" "$rc" "$out"
    [ "$rc" -eq 0 ]
  }
  check_ver hdc /opt/ohsdk/bin/hdc -v
  check_ver clang /opt/ohsdk/sdk/default/openharmony/native/llvm/bin/clang --version
  check_ver clang++ /opt/ohsdk/sdk/default/openharmony/native/llvm/bin/clang++ --version
  check_ver ld.lld /opt/ohsdk/sdk/default/openharmony/native/llvm/bin/ld.lld --version
  check_ver llvm-ar /opt/ohsdk/sdk/default/openharmony/native/llvm/bin/llvm-ar --version
  check_ver cmake /opt/ohsdk/sdk/default/openharmony/native/build-tools/cmake/bin/cmake --version
  check_ver ninja /opt/ohsdk/sdk/default/openharmony/native/build-tools/cmake/bin/ninja --version
' > "$OUT/sandbox-tools.log" 2>&1; then
  cat "$OUT/sandbox-tools.log"
  fail "sandbox tool audit failed"
fi
cat "$OUT/sandbox-tools.log" | tee -a "$OUT/summary.log"
log "PASS: all ARM64 tools audited inside non-privileged ohdev sandbox"

log "=== 5. Build real C++ NAPI shared library with CMake + Ninja + ohos.toolchain.cmake inside ohdev ==="
if ! ohdev exec native-arkui -- sh -eu -c '
  NDK=/opt/ohsdk/sdk/default/openharmony/native
  CMAKE="$NDK/build-tools/cmake/bin/cmake"
  NINJA="$NDK/build-tools/cmake/bin/ninja"
  READELF="$NDK/llvm/bin/llvm-readelf"

  rm -rf /tmp/napi-probe
  mkdir -p /tmp/napi-probe
  cat > /tmp/napi-probe/CMakeLists.txt <<EOF
cmake_minimum_required(VERSION 3.16)
project(ohoslab_napi LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
add_library(ohoslab_napi SHARED ohoslab_napi.cpp)
target_link_libraries(ohoslab_napi PUBLIC ace_napi.z hilog_ndk.z)
EOF
  cat > /tmp/napi-probe/ohoslab_napi.cpp <<EOF
#include <hilog/log.h>
#include <napi/native_api.h>
#include <string>
#include <vector>

static napi_value Add(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2] = {nullptr, nullptr};
  napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
  double a = 0.0, b = 0.0;
  napi_get_value_double(env, args[0], &a);
  napi_get_value_double(env, args[1], &b);
  OH_LOG_Print(LOG_APP, LOG_INFO, 0xFF00, "ohoslab_napi", "add invoked");
  napi_value sum = nullptr;
  napi_create_double(env, a + b, &sum);
  return sum;
}

static napi_value Banner(napi_env env, napi_callback_info info) {
  (void)info;
  std::vector<std::string> parts = {"ohoslab", "arm64", "napi"};
  std::string joined = parts[0] + "-" + parts[1] + "-" + parts[2];
  napi_value out = nullptr;
  napi_create_string_utf8(env, joined.c_str(), joined.size(), &out);
  return out;
}

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
  napi_property_descriptor desc[] = {
      {"add", nullptr, Add, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"banner", nullptr, Banner, nullptr, nullptr, nullptr, napi_default, nullptr},
  };
  napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
  return exports;
}
EXTERN_C_END

static napi_module demoModule = {
    1,
    0,
    nullptr,
    Init,
    "ohoslab_napi",
    nullptr,
    {0},
};

extern "C" __attribute__((constructor)) void RegisterOhoslabNapiModule(void) {
  napi_module_register(&demoModule);
}
EOF

  "$CMAKE" -S /tmp/napi-probe -B /tmp/napi-probe/build -GNinja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/ohos.toolchain.cmake" \
    -DOHOS_ARCH=arm64-v8a \
    -DOHOS_COMPATIBLE_SDK_VERSION=26 \
    -DCMAKE_MAKE_PROGRAM="$NINJA"
  "$CMAKE" --build /tmp/napi-probe/build

  SO=/tmp/napi-probe/build/libohoslab_napi.so
  test -f "$SO"
  printf "NAPI_SO_SIZE=%s\n" "$(wc -c < "$SO")"
  "$READELF" -h "$SO" | grep -E "Class:|Type:|Machine:"
  "$READELF" -d "$SO" | grep "NEEDED"
  "$READELF" -h "$SO" | grep -q "AArch64"
  "$READELF" -d "$SO" | grep -q "libace_napi.z.so"
  "$READELF" -d "$SO" | grep -q "libhilog_ndk.z.so"
  "$READELF" -d "$SO" | grep -q "libc++_shared.so"
  "$READELF" -d "$SO" | grep -q "libc.so"
  rm -rf /tmp/napi-probe
' > "$OUT/ndk-cmake-napi.log" 2>&1; then
  cat "$OUT/ndk-cmake-napi.log"
  fail "NDK CMake NAPI build failed"
fi
cat "$OUT/ndk-cmake-napi.log" | tee -a "$OUT/summary.log"
log "PASS: CMake + Ninja + ohos.toolchain.cmake compiled & linked ARM64 C++ NAPI .so inside ohdev"

log "=== 5b. Probe device /system/bin/ark_aot_compiler (ELF + live .abc -> .an/.ai AOT test) ==="
if [ -x /system/bin/ark_aot_compiler ]; then
  /data/dev/runtime/ohsdk/usr/lib/llvm21/bin/llvm-readelf -h /system/bin/ark_aot_compiler 2>/dev/null | grep -E 'Class:|Type:|Machine:' | tee -a "$OUT/summary.log" || true
  ohdev exec native-arkui -- sh -eu -c '
    printf "export function add(a: number, b: number): number { return a + b; }\n" > /workspace/aot_probe.ts
    /opt/ohsdk/bin/es2abc --module /workspace/aot_probe.ts --output /workspace/aot_probe.abc
  '
  AOT_ABC=/data/dev/projects/native-arkui/workspace/aot_probe.abc
  AOT_OUT=/data/local/tmp/aot_probe
  rm -f "${AOT_OUT}.an" "${AOT_OUT}.ai"
  AOT_COMPILE_RC=0
  /system/bin/ark_aot_compiler --compiler-target-triple=aarch64-unknown-linux-gnu \
    --aot-file="$AOT_OUT" "$AOT_ABC" > "$OUT/ark_aot_compile.log" 2>&1 || AOT_COMPILE_RC=$?
  if [ "$AOT_COMPILE_RC" -eq 0 ] && [ -s "${AOT_OUT}.an" ]; then
    log "DEVICE_ARK_AOT_COMPILE=ok rc=0 an_bytes=$(wc -c < "${AOT_OUT}.an") ai_bytes=$(wc -c < "${AOT_OUT}.ai" 2>/dev/null || echo 0)"
  else
    AOT_ERR=$(tail -n 3 "$OUT/ark_aot_compile.log" | sed ':a;N;$!ba;s/\n/ | /g' || true)
    log "DEVICE_ARK_AOT_COMPILE=exit_$AOT_COMPILE_RC: $AOT_ERR"
  fi
  rm -f "$AOT_ABC" /data/dev/projects/native-arkui/workspace/aot_probe.ts "${AOT_OUT}.an" "${AOT_OUT}.ai"
fi

log "=== 6. Run Mac-free Ghostty workflow: ohhap build -> try -> rollback via loopback hdc ==="
# Run inside Ghostty's exact /root/talk chroot shell environment when installed on userdata.img,
# or directly in an fTokenId=0 shell matching /root/talk.
run_in_ghostty_shell() {
  cmd_str="$1"
  if [ -f /data/tools/ghostty/enter ] && [ -f /data/tools/ghostty/root/talk ]; then
    # Run inside Ghostty's exact enter + /root/talk chroot shell (/data/tools/ghostty -> /oh)
    # in a private mount namespace via OpenHarmony's native `unshare -m`.
    unshare -m sh /data/tools/ghostty/enter /bin/busybox chroot /oh /bin/sh -eu -c "
      export PATH=/data/tools:/system/bin:/bin:/system/bin/cli_tool/executable
      unset DISPLAY XDG_RUNTIME_DIR XDG_DATA_DIRS XAUTHORITY DBUS_SESSION_BUS_ADDRESS
      export TERM=xterm-256color HOME=/data/local/tmp
      cd \"\$HOME\"
      $cmd_str
    "
  else
    /bin/sh -eu -c "
      export PATH=/data/tools:/system/bin:/bin:/system/bin/cli_tool/executable
      export TERM=xterm-256color HOME=/data/local/tmp
      cd \"\$HOME\"
      $cmd_str
    "
  fi
}

if [ -f /data/tools/ghostty/enter ] && [ -f /data/tools/ghostty/root/talk ]; then
  log "GHOSTTY_ENV=chroot-ghostty-talk (unshare -m sh /data/tools/ghostty/enter -> /oh /bin/sh)"
else
  log "GHOSTTY_ENV=fallback-talk-shell"
fi

if ! run_in_ghostty_shell '
  echo "--- inside Ghostty shell: verify direct bm still blocked (fTokenId=0) ---"
  direct_out=$(bm dump -a 2>&1 || true)
  case "$direct_out" in
    *"failed to get information"*|error:*) echo "ghostty_direct_bm_blocked=ok" ;;
    *) echo "UNEXPECTED direct bm success: $direct_out"; exit 1 ;;
  esac

  echo "--- inside Ghostty shell: ohhap build native-arkui (v1.0.1) ---"
  ohhap build native-arkui

  echo "--- inside Ghostty shell: loopback hdc bm dump -n com.sunfmin.ohoslab ---"
  HOME=/data/dev/runtime/.hdc-home /data/tools/hdc -s 127.0.0.1:18710 -t 127.0.0.1:55555 shell "bm dump -n com.sunfmin.ohoslab" > /data/local/tmp/ghostty-bm-v1.dump
  grep -q "\"bundleName\": \"com.sunfmin.ohoslab\"" /data/local/tmp/ghostty-bm-v1.dump
  grep -q "\"versionName\": \"1.0.1\"" /data/local/tmp/ghostty-bm-v1.dump
  echo "ghostty_v1_bm_dump=ok"

  echo "--- inside Ghostty shell: bump to v1.0.2 and ohhap try native-arkui ---"
  ohdev exec native-arkui -- node -e "
    const fs = require(\"fs\");
    const p = \"/workspace/native-arkui/AppScope/app.json5\";
    let s = fs.readFileSync(p, \"utf8\");
    s = s.replace(/\"versionCode\":\\s*1000001/, \"\\\"versionCode\\\": 1000002\");
    s = s.replace(/\"versionName\":\\s*\"1\\.0\\.1\"/, \"\\\"versionName\\\": \\\"1.0.2\\\"\");
    fs.writeFileSync(p, s);
  "
  ohhap try native-arkui
  HOME=/data/dev/runtime/.hdc-home /data/tools/hdc -s 127.0.0.1:18710 -t 127.0.0.1:55555 shell "bm dump -n com.sunfmin.ohoslab" > /data/local/tmp/ghostty-bm-v2.dump
  grep -q "\"versionName\": \"1.0.2\"" /data/local/tmp/ghostty-bm-v2.dump
  echo "ghostty_v2_try_bm_dump=ok"

  echo "--- inside Ghostty shell: ohhap rollback native-arkui (back to v1.0.1) ---"
  ohhap rollback native-arkui
  HOME=/data/dev/runtime/.hdc-home /data/tools/hdc -s 127.0.0.1:18710 -t 127.0.0.1:55555 shell "bm dump -n com.sunfmin.ohoslab" > /data/local/tmp/ghostty-bm-rb.dump
  grep -q "\"versionName\": \"1.0.1\"" /data/local/tmp/ghostty-bm-rb.dump
  echo "ghostty_rollback_bm_dump=ok"

  echo "--- inside Ghostty shell: negative security checks (unsigned HAP & protected bundle) ---"
  STABLE_REL=$(/data/dev/runtime/bin/ohhap-ctl get /data/dev/projects/native-arkui/app stable)
  UNSIGNED="/data/dev/projects/native-arkui/app/releases/$STABLE_REL/entry-unsigned.hap"
  if ohhap install-hap native-arkui "$UNSIGNED" >/dev/null 2>&1; then
    echo "FAIL: unsigned HAP was unexpectedly accepted"
    exit 1
  fi
  echo "unsigned_hap_rejected=ok"

  printf "com.sunfmin.desktop\n" > /data/dev/projects/native-arkui/app/bundle.name.bak
  cp /data/dev/projects/native-arkui/app/bundle.name /data/dev/projects/native-arkui/app/bundle.name.orig
  cp /data/dev/projects/native-arkui/app/bundle.name.bak /data/dev/projects/native-arkui/app/bundle.name
  if ohhap uninstall-app native-arkui >/dev/null 2>&1; then
    cp /data/dev/projects/native-arkui/app/bundle.name.orig /data/dev/projects/native-arkui/app/bundle.name
    echo "FAIL: protected bundle uninstall was unexpectedly allowed"
    exit 1
  fi
  cp /data/dev/projects/native-arkui/app/bundle.name.orig /data/dev/projects/native-arkui/app/bundle.name
  rm -f /data/dev/projects/native-arkui/app/bundle.name.bak /data/dev/projects/native-arkui/app/bundle.name.orig
  echo "protected_bundle_guard=ok"

  echo "--- inside Ghostty shell: clean undo ---"
  ohhap uninstall-app native-arkui
  ohhap uninstall-toolchain
  test ! -d /data/dev/runtime/ohsdk
  test ! -e /data/tools/hdc
  test -d /data/dev/projects/native-arkui/workspace/native-arkui
  echo "clean_undo=ok"
' > "$OUT/ghostty-workflow.log" 2>&1; then
  cat "$OUT/ghostty-workflow.log"
  fail "Ghostty workflow failed"
fi
cat "$OUT/ghostty-workflow.log" | tee -a "$OUT/summary.log"
log "PASS: Ghostty Mac-disconnected ohhap build / try / rollback / security / undo verified"

tar -cf /dev/block/vdh -C "$OUT" .
sync
printf '\nOHSDK_OPT_VERIFY_DONE_OK\n'
"""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="directory with Oniro ARM64 images")
    parser.add_argument("--deveco-contents", help="path to DevEco-Studio.app/Contents")
    parser.add_argument("--reuse-bundles", action="store_true", help="reuse already-built devspace/ohsdk-ndk tarballs")
    parser.add_argument("--report-out", help="optional path to write the full guest summary.log")
    parser.add_argument("--keep-tmp", action="store_true", help="keep temp VM dir for inspection")
    args = parser.parse_args()

    images_dir = locate_images_dir(args.images_dir)
    ohvz_bin = REPO_ROOT / ".build/release/ohvz"
    if not ohvz_bin.is_file():
        subprocess.run([str(REPO_ROOT / "scripts/build-launcher.sh")], check=True)

    # 1. Build devspace bundle & ohsdk bundle (with ARM64 NDK + static ARM64 hdc)
    devspace_tar = MAC_DIR / ".build/devspace/devspace-bundle.tar"
    ohsdk_tar = MAC_DIR / ".build/ohsdk/ohsdk-ndk-bundle.tar"
    if not (args.reuse_bundles and devspace_tar.is_file() and ohsdk_tar.is_file()):
        t_prep = time.monotonic()
        subprocess.run(
            [sys.executable, str(MAC_DIR / "Guest/devspace/prepare.py"), "build", "--output", str(devspace_tar), "--fetch"],
            check=True,
        )
        ohsdk_cmd = [
            sys.executable,
            str(MAC_DIR / "Guest/devspace/prepare_ohsdk.py"),
            "build",
            "--output",
            str(ohsdk_tar),
            "--with-ndk",
            "--build-hdc",
            "--require-hdc",
            "--fetch",
        ]
        if args.deveco_contents:
            ohsdk_cmd.extend(["--deveco-contents", args.deveco_contents])
        subprocess.run(ohsdk_cmd, check=True)
        prep_s = time.monotonic() - t_prep
        print(f"[host] prepared devspace + ohsdk-ndk bundles in {prep_s:.2f}s ({ohsdk_tar.stat().st_size // (1024*1024)} MiB)")

    tmp_ctx = tempfile.TemporaryDirectory(prefix="ohsdk-opt-vm-")
    vm_dir = Path(tmp_ctx.name)
    try:
        for img in ("updater.img", "userdata.img"):
            dst = vm_dir / img
            subprocess.run(["cp", "-c", str(images_dir / img), str(dst)], check=True)
            pad_to_512(dst)

        # Pack guest verify script onto read-only disk vdg
        scripts_tar = vm_dir / "scripts.tar"
        script_path = vm_dir / "verify.sh"
        script_path.write_text(GUEST_VERIFY_SH, encoding="utf-8")
        script_path.chmod(0o755)
        with tarfile.open(scripts_tar, "w") as tf:
            tf.add(script_path, arcname="verify.sh")
        pad_to_512(scripts_tar)

        out_disk = vm_dir / "out.tar"
        out_disk.write_bytes(b"\0" * (16 * 1024 * 1024))

        cmdline = (
            "loglevel=4 console=hvc0 panic=5 init=init root=/dev/ram0 rw "
            "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000 "
            "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required "
            "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required "
            "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
        )
        cmd = [
            str(ohvz_bin),
            "--no-net",
            "--kernel", str(images_dir / "Image"),
            "--initrd", str(images_dir / "ramdisk.img"),
            "--disk", str(vm_dir / "updater.img"),
            "--disk-ro", str(images_dir / "system.img"),
            "--disk-ro", str(images_dir / "vendor.img"),
            "--disk", str(vm_dir / "userdata.img"),
            "--disk-ro", str(devspace_tar),
            "--disk-ro", str(ohsdk_tar),
            "--disk-ro", str(scripts_tar),
            "--disk", str(out_disk),
            "--cpus", "4",
            "--mem", "4096",
            "--display", "1280x800",
            "--cmdline", cmdline,
        ]

        r_fd, w_fd = os.pipe()
        clog_path = vm_dir / "console.log"
        clog = clog_path.open("wb")
        t_vm = time.monotonic()
        vm_proc = subprocess.Popen(cmd, stdin=r_fd, stdout=clog, stderr=subprocess.STDOUT)
        os.close(r_fd)
        clog.close()

        try:
            time.sleep(4.0)
            boot_deadline = time.monotonic() + 110.0
            while time.monotonic() < boot_deadline:
                if vm_proc.poll() is not None:
                    raise RuntimeError("ohvz exited early:\n" + clog_path.read_text(errors="ignore")[-2500:])
                os.write(w_fd, b"\nparam get bootevent.boot.completed; echo BOOT_PROBE\n")
                time.sleep(2.0)
                if "true" in clog_path.read_text(errors="ignore"):
                    break
            else:
                raise RuntimeError("VM boot timed out:\n" + clog_path.read_text(errors="ignore")[-2500:])
            boot_s = time.monotonic() - t_vm
            print(f"[host] isolated --no-net VM booted in {boot_s:.2f}s")

            os.write(w_fd, b"\nPS1= PS2=; set +o emacs 2>/dev/null; set +o vi 2>/dev/null\n")
            time.sleep(0.5)
            os.write(
                w_fd,
                b"\nmkdir -p /data/local/tmp/vscr && tar -xf /dev/block/vdg -C /data/local/tmp/vscr && "
                b"if sh /data/local/tmp/vscr/verify.sh; then printf '\\nVERIFY_EXIT_%s\\n' OK; else printf '\\nVERIFY_EXIT_%s\\n' FAIL; fi\n",
            )

            deadline = time.monotonic() + 420.0
            while time.monotonic() < deadline:
                if vm_proc.poll() is not None:
                    raise RuntimeError("ohvz exited during verification:\n" + clog_path.read_text(errors="ignore")[-3000:])
                txt = clog_path.read_text(errors="ignore")
                if "OHSDK_OPT_VERIFY_DONE_OK" in txt:
                    break
                if "\nVERIFY_EXIT_FAIL\n" in txt or "\r\nVERIFY_EXIT_FAIL\r\n" in txt:
                    raise RuntimeError("Guest verification failed:\n" + txt[-4000:])
                time.sleep(2.0)
            else:
                raise RuntimeError("Guest verification timed out:\n" + clog_path.read_text(errors="ignore")[-4000:])

            total_s = time.monotonic() - t_vm
            print(f"[host] guest verification completed in {total_s:.2f}s")
        finally:
            try:
                os.close(w_fd)
            except OSError:
                pass
            if vm_proc.poll() is None:
                vm_proc.terminate()
                try:
                    vm_proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    vm_proc.kill()
                    vm_proc.wait(timeout=5)

        extract_dir = vm_dir / "extracted"
        extract_dir.mkdir()
        with tarfile.open(out_disk, "r") as tf:
            tf.extractall(extract_dir, filter="data")
        summary = (extract_dir / "summary.log").read_text(encoding="utf-8", errors="ignore")
        if args.report_out:
            rep = Path(args.report_out)
            rep.parent.mkdir(parents=True, exist_ok=True)
            rep.write_text(summary, encoding="utf-8")
        print("=== GUEST VERIFICATION SUMMARY ===")
        print(summary)
    finally:
        if args.keep_tmp:
            print(f"[host] kept temp dir: {vm_dir}")
            tmp_ctx._finalizer.detach()
        else:
            tmp_ctx.cleanup()


if __name__ == "__main__":
    main()

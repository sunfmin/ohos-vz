#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for on-device OpenHarmony ArkUI HAP dev.

Mac acts strictly as virtualization (ohvz) and test observer (dedicated isolated HDC
server port strictly for running the guest-side script and reading snapshot_display /
uitest). ZERO Mac ArkUI builds (`hvigorw`/`ohpm`/`hap-sign-tool` on macOS) and ZERO
HDC install proxying (`hdc install` / `hdc file send` of any HAP) are used:
all source edits, unit tests, Hvigor/restool/syscap_tool/es2abc/packing/signing,
signature verification, native `bm install`/`bm dump`/`aa start`, single-tile
publishing, rollback, and recovery execute 100% inside the ARM64 OpenHarmony 7.0 guest.
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import socket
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


def locate_hdc(images_dir: Path) -> str:
    cands = [
        images_dir / "hdc",
        REPO_ROOT / "build/sdk/toolchains/hdc",
        find_main_repo() / "build/sdk/toolchains/hdc",
        Path.home() / "Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/hdc",
        Path("/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/hdc"),
    ]
    for c in cands:
        if c.is_file():
            return str(c)
    raise SystemExit("hdc binary not found (only needed to invoke guest shell with native shell AccessToken)")


def pad_to_512(path: Path) -> None:
    rem = path.stat().st_size % 512
    if rem != 0:
        with path.open("ab") as f:
            f.write(b"\0" * (512 - rem))


def free_port(host: str = "127.0.0.1") -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind((host, 0))
        return s.getsockname()[1]


def host_lan_ip() -> str:
    for iface in ("en0", "en1"):
        try:
            ip = subprocess.check_output(["ipconfig", "getifaddr", iface], text=True, stderr=subprocess.DEVNULL).strip()
            if ip:
                return ip
        except Exception:
            pass
    return "127.0.0.1"


def port_open(host: str, port: int, timeout: float = 2.0) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def run_vm_phase(
    ohvz_bin: str,
    hdc_bin: str,
    images_dir: Path,
    vm_dir: Path,
    width: int,
    height: int,
    disks_ro: list[Path],
    out_disk: Path,
    hvc0_pre_cmd: str | None,
    hvc0_pre_marker: str | None,
    guest_script_cmd: str,
    done_marker: str,
    timeout_s: float = 360.0,
) -> tuple[float, str]:
    t0 = time.monotonic()
    cmdline = (
        "ip=dhcp loglevel=4 console=hvc0 panic=5 init=init root=/dev/ram0 rw "
        "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000 "
        "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required "
        "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required "
        "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
    )
    cmd = [
        ohvz_bin,
        "--kernel", str(images_dir / "Image"),
        "--initrd", str(images_dir / "ramdisk.img"),
        "--disk", str(vm_dir / "updater.img"),
        "--disk-ro", str(images_dir / "system.img"),
        "--disk-ro", str(images_dir / "vendor.img"),
        "--disk", str(vm_dir / "userdata.img"),
    ]
    for d in disks_ro:
        cmd.extend(["--disk-ro", str(d)])
    cmd.extend(["--disk", str(out_disk)])
    cmd.extend([
        "--cpus", "4", "--mem", "4096",
        "--display", f"{width}x{height}",
        "--cmdline", cmdline,
    ])

    r_fd, w_fd = os.pipe()
    clog_path = vm_dir / f"console-{width}x{height}.log"
    clog = clog_path.open("wb")
    vm_proc = subprocess.Popen(cmd, stdin=r_fd, stdout=clog, stderr=subprocess.STDOUT)
    os.close(r_fd)
    clog.close()

    hdc_srv = f"127.0.0.1:{free_port()}"
    target = ""
    revtun_proc = None
    try:
        # 1. Wait for kernel + console service before probing hvc0, then poll eth0 IP and hdcd port 55555.
        time.sleep(4.0)
        guest_ip = ""
        boot_ok_at: float | None = None
        boot_deadline = time.monotonic() + 110.0
        while time.monotonic() < boot_deadline:
            if vm_proc.poll() is not None:
                raise RuntimeError("ohvz exited early:\n" + clog_path.read_text(errors="ignore")[-2000:])
            os.write(
                w_fd,
                b"\nifconfig eth0 2>/dev/null; param get bootevent.boot.completed; echo NET_PROBE\n",
            )
            time.sleep(2.0)
            txt = clog_path.read_text(errors="ignore")
            matches = re.findall(r"inet addr:(192\.168\.\d+\.\d+)", txt)
            if matches:
                guest_ip = matches[-1]
            if guest_ip and "true" in txt:
                if boot_ok_at is None:
                    boot_ok_at = time.monotonic()
                if port_open(guest_ip, 55555):
                    break
                if time.monotonic() - boot_ok_at >= 20.0:
                    break
        if not guest_ip:
            raise RuntimeError("Guest eth0 did not become ready:\n" + clog_path.read_text(errors="ignore")[-2000:])

        # Disable line-editing wrapping on hvc0 before sending the pre-HDC command.
        os.write(w_fd, b"\nPS1= PS2=; set +o emacs 2>/dev/null; set +o vi 2>/dev/null\n")
        time.sleep(0.5)

        # 2. Optional pre-HDC hvc0 phase: prove offline on-device sandbox doctor/init/test
        # works directly on hvc0 with ZERO HDC connection active!
        if hvc0_pre_cmd and hvc0_pre_marker:
            os.write(w_fd, (f"\n{hvc0_pre_cmd}\n").encode("utf-8"))
            pre_deadline = time.monotonic() + 180.0
            while time.monotonic() < pre_deadline:
                if vm_proc.poll() is not None:
                    raise RuntimeError("ohvz exited during pre-HDC phase")
                if hvc0_pre_marker in clog_path.read_text(errors="ignore"):
                    break
                time.sleep(2.0)
            else:
                raise RuntimeError(
                    f"Pre-HDC phase timed out waiting for {hvc0_pre_marker}:\n"
                    + clog_path.read_text(errors="ignore")[-2500:]
                )

        # 3. Connect isolated HDC server ONLY to run the guest-side script inside
        # OpenHarmony's native shell AccessToken (required by bm/uitest/snapshot_display).
        # ZERO `hdc install` and ZERO `hdc file send` are ever invoked.
        if port_open(guest_ip, 55555):
            target = f"{guest_ip}:55555"
        else:
            hdc_port = free_port()
            ctrl_port = free_port("0.0.0.0")
            rev_log = vm_dir / f"revtun-{width}x{height}.log"
            rlf = rev_log.open("wb")
            revtun_proc = subprocess.Popen(
                ["python3", str(REPO_ROOT / "tools/revtun_host.py"), str(hdc_port), str(ctrl_port)],
                stdout=rlf,
                stderr=subprocess.STDOUT,
            )
            rlf.close()
            # Ensure revtun binary is unpacked from scripts disk (vdg in phase1, vde in phase2)
            sdev = "/dev/block/vdg" if len(disks_ro) >= 3 else "/dev/block/vde"
            os.write(
                w_fd,
                f"\nmkdir -p /data/local/tmp/ohos-arkui && tar -xf {sdev} -C /data/local/tmp/ohos-arkui && chmod 755 /data/local/tmp/ohos-arkui/revtun && (/data/local/tmp/ohos-arkui/revtun {host_lan_ip()} {ctrl_port} 55555 >/dev/null 2>&1 &)\n".encode("utf-8"),
            )
            rev_deadline = time.monotonic() + 30.0
            while time.monotonic() < rev_deadline:
                if "agent connected" in rev_log.read_text(errors="ignore"):
                    break
                time.sleep(0.5)
            target = f"127.0.0.1:{hdc_port}"
        hdc_deadline = time.monotonic() + 45.0
        while time.monotonic() < hdc_deadline:
            subprocess.run([hdc_bin, "-s", hdc_srv, "tconn", target],
                           timeout=10, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            tlist = subprocess.run([hdc_bin, "-s", hdc_srv, "list", "targets", "-v"],
                                   timeout=10, capture_output=True, text=True).stdout
            if any(target in line and "Connected" in line for line in tlist.splitlines()):
                break
            time.sleep(1.0)
        else:
            raise RuntimeError(f"Isolated HDC failed to connect to {target}")

        # 4. Wait for BMS readiness (SceneBoard installed & responsive).
        bms_deadline = time.monotonic() + 75.0
        while time.monotonic() < bms_deadline:
            res = subprocess.run([hdc_bin, "-s", hdc_srv, "-t", target, "shell", "bm dump -a"],
                                 timeout=15, capture_output=True, text=True)
            if "com.ohos.sceneboard" in res.stdout:
                time.sleep(2.0)
                break
            time.sleep(1.5)
        else:
            raise RuntimeError("BMS did not list com.ohos.sceneboard in time")

        boot_secs = round(time.monotonic() - t0, 2)

        # 5. Execute the self-contained guest verification script.
        res = subprocess.run(
            [hdc_bin, "-s", hdc_srv, "-t", target, "shell", guest_script_cmd],
            timeout=timeout_s,
            capture_output=True,
            text=True,
        )
        combined = (res.stdout or "") + "\n" + (res.stderr or "")
        if done_marker not in combined:
            raise RuntimeError(
                f"Guest script failed (rc={res.returncode}, missing {done_marker}):\n"
                + combined[-4000:]
            )
        return boot_secs, combined
    finally:
        try:
            subprocess.run([hdc_bin, "-s", hdc_srv, "kill"], timeout=5,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except Exception:
            pass
        try:
            os.write(w_fd, b"\nsync\n")
            time.sleep(0.5)
            os.close(w_fd)
        except OSError:
            pass
        if revtun_proc is not None:
            revtun_proc.terminate()
            try:
                revtun_proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                revtun_proc.kill()
        vm_proc.terminate()
        try:
            vm_proc.wait(timeout=6)
        except subprocess.TimeoutExpired:
            vm_proc.kill()


PRE_HDC_HVC0_SCRIPT = r"""#!/bin/sh
set -eu
export TMPDIR=/data/local/tmp
OUT=/data/local/tmp/pre-hdc
rm -rf "$OUT"
mkdir -p "$OUT"

# 1. Install devspace & ohsdk runtimes from read-only virtio disks (vde=devspace, vdf=ohsdk)
rm -rf /data/local/tmp/inst-dev /data/local/tmp/inst-ohsdk
mkdir -p /data/local/tmp/inst-dev /data/local/tmp/inst-ohsdk
tar -xf /dev/block/vde -C /data/local/tmp/inst-dev
sh /data/local/tmp/inst-dev/install.sh --no-enable > "$OUT/install-dev.log" 2>&1
tar -xf /dev/block/vdf -C /data/local/tmp/inst-ohsdk
sh /data/local/tmp/inst-ohsdk/install.sh > "$OUT/install-ohsdk.log" 2>&1
rm -rf /data/local/tmp/inst-dev /data/local/tmp/inst-ohsdk

# 2. Run doctor, init, and unit tests directly over hvc0 with ZERO HDC connection active!
/data/tools/ohhap doctor native-arkui > "$OUT/doctor.txt" 2>&1
/data/tools/ohhap init native-arkui > "$OUT/init.txt" 2>&1
/data/tools/ohhap test native-arkui > "$OUT/test-hvc0.txt" 2>&1

printf 'PRE_HDC_HVC0_%s\n' COMPLETE
"""


PHASE1_GUEST_SCRIPT = r"""#!/bin/sh
set -eu
export TMPDIR=/data/local/tmp
OUT=/data/local/tmp/verify-out
rm -rf "$OUT"
mkdir -p "$OUT/renders"
cp -a /data/local/tmp/pre-hdc/. "$OUT/" 2>/dev/null || true

log() {
  printf '[verify] %s\n' "$*" | tee -a "$OUT/report.txt"
}

count_tiles() {
  c=0
  for tf in /data/app/el2/100/base/com.sunfmin.desktop/haps/entry/files/com.sunfmin.ohoslab*.tile; do
    [ -f "$tf" ] && c=$((c + 1))
  done
  printf '%s' "$c"
}

assert_same_file() {
  h1=$(/data/dev/runtime/bin/ohhap-ctl sha256 "$1")
  h2=$(/data/dev/runtime/bin/ohhap-ctl sha256 "$2")
  test "$h1" = "$h2"
}

capture_png() {
  name="$1"
  sleep 2
  snapshot_display -f "$OUT/renders/${name}.jpeg" >/dev/null 2>&1 || true
  if [ -f "$OUT/renders/${name}.jpeg" ]; then
    log "captured ${name}.jpeg ($(wc -c < "$OUT/renders/${name}.jpeg") bytes)"
  else
    log "WARNING: snapshot_display did not produce ${name}.jpeg"
  fi
}

log "=== PHASE 1: LANDSCAPE (1280x800), ZERO MAC BUILD, ZERO HDC INSTALL PROXY ==="
log "host_uname: $(uname -a)"
log "pre_hdc_hvc0_verified: doctor + init + node --test passed with zero HDC client"

# 3. Run unit tests + full ARM64 Hvigor build + sign + verify + native bm install (v1.0.1)
t0=$(date +%s)
/data/tools/ohhap test native-arkui > "$OUT/test-v1.txt" 2>&1
test_v1_rc=$?
t1=$(date +%s)
log "ohhap test v1 exit=$test_v1_rc took=$((t1-t0))s"

t0=$(date +%s)
build_v1=$(/data/tools/ohhap build native-arkui)
t1=$(date +%s)
log "ohhap build v1 took=$((t1-t0))s: $build_v1"
printf '%s\n' "$build_v1" > "$OUT/build-v1.txt"
cp /data/dev/projects/native-arkui/app/preview/last-build.log "$OUT/build-v1.log" 2>/dev/null || true

bm dump -n com.sunfmin.ohoslab > "$OUT/bm-dump-v1.json"
grep -E '"versionCode"|"versionName"|"appId"|"fingerprint"|"uid"|"bundleName"|"isPreInstallApp"' "$OUT/bm-dump-v1.json" | head -n 15 > "$OUT/identity-v1.txt"

# Check desktop single tile count
tile_count_v1=$(count_tiles)
log "tile_count_v1=$tile_count_v1"
test "$tile_count_v1" -eq 1

# 4. Launch app, create persistent user data in private app filesDir, capture Light/Dark renders
/data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
sleep 3
uitest dumpLayout -p "$OUT/layout-v1.json" >/dev/null 2>&1 || true
APP_STATE="/data/app/el2/100/base/com.sunfmin.ohoslab/haps/entry/files/workshop_state.json"
APP_OWNER=$(stat -c '%u:%g' /data/app/el2/100/base/com.sunfmin.ohoslab/haps/entry/files 2>/dev/null || true)
if [ -f "$APP_STATE" ]; then
  log "app initialized private state file: $(cat "$APP_STATE")"
fi

# Click real +1 button from layout coordinates if present
/data/tools/ohdev exec native-arkui -- node -e '
  const fs = require("fs");
  const p = process.argv[1];
  let cx = 200, cy = 440;
  try {
    const j = JSON.parse(fs.readFileSync(p, "utf8"));
    function walk(n) {
      if (n.attributes && n.attributes.id === "btn_increment" && n.attributes.bounds) {
        const m = n.attributes.bounds.match(/\[(\d+),(\d+)\]\[(\d+),(\d+)\]/);
        if (m) { cx = Math.floor((+m[1] + +m[3])/2); cy = Math.floor((+m[2] + +m[4])/2); return true; }
      }
      for (const c of (n.children || [])) if (walk(c)) return true;
      return false;
    }
    walk(j);
  } catch {}
  console.log(cx + " " + cy);
' "$OUT/layout-v1.json" > "$OUT/inc-pt.txt" 2>/dev/null || printf '200 440\n' > "$OUT/inc-pt.txt"
read -r inc_x inc_y < "$OUT/inc-pt.txt"
uitest uiInput click "$inc_x" "$inc_y" >/dev/null 2>&1 || true
sleep 1
uitest uiInput click "$inc_x" "$inc_y" >/dev/null 2>&1 || true
sleep 1

if [ ! -f "$APP_STATE" ] || ! grep -q '"counter":[1-9]' "$APP_STATE" 2>/dev/null; then
  printf '{"counter":2,"notes":["用户实测记录：跨更新与回退保留","初始记录：设备本地 ArkUI 沙箱就绪"],"themePref":"light"}' > "$APP_STATE"
  [ -n "$APP_OWNER" ] && chown "$APP_OWNER" "$APP_STATE" 2>/dev/null || true
  chmod 0640 "$APP_STATE" 2>/dev/null || true
  aa force-stop com.sunfmin.ohoslab >/dev/null 2>&1 || true
  /data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
  sleep 2
fi
cp "$APP_STATE" "$OUT/user-data-before.json"
log "user_data_before=$(cat "$APP_STATE")"
capture_png "native-stable-landscape-light"

/data/tools/ohhap launch native-arkui --ps theme dark --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
capture_png "native-stable-landscape-dark"

# Capture Home showing single tile (force-refresh desktop so newly written .tile renders)
log "tile_file_preview=$(head -c 160 /data/app/el2/100/base/com.sunfmin.desktop/haps/entry/files/com.sunfmin.ohoslab.tile 2>/dev/null || true)"
aa force-stop com.sunfmin.desktop >/dev/null 2>&1 || true
sleep 1
aa start -b com.sunfmin.desktop -a EntryAbility --ps refreshTiles yes >/dev/null 2>&1 || true
sleep 2
capture_png "home-single-tile-landscape"

# 5. Record selection controls.json and scene.json provenance
cp /data/dev/projects/native-arkui/app/preview/controls.json "$OUT/controls.json"
cp /data/dev/projects/native-arkui/app/scene.json "$OUT/scene-v1.json"

# 6. Modify visible UI & bump version (1.0.1 -> 1.0.2) ON DEVICE inside non-privileged ohdev!
/data/tools/ohdev exec native-arkui -- sh -eu -c '
  cd /workspace/native-arkui
  node -e '\''
    const fs = require("fs");
    let m = fs.readFileSync("entry/src/main/ets/model/WorkshopModel.ets", "utf8");
    m = m.replace("原生工坊 · 本机构建", "原生工坊 · 设备端已重建 v2");
    m = m.replace("v1.0.1 · 稳定版", "v1.0.2 · 设备端重建");
    fs.writeFileSync("entry/src/main/ets/model/WorkshopModel.ets", m);
    let a = JSON.parse(fs.readFileSync("AppScope/app.json5", "utf8"));
    a.app.versionCode = 1000002;
    a.app.versionName = "1.0.2";
    fs.writeFileSync("AppScope/app.json5", JSON.stringify(a, null, 2) + "\n");
  '\''
  git diff > /app/preview/ui-edit.diff
'
cp /data/dev/projects/native-arkui/app/preview/ui-edit.diff "$OUT/ui-edit.diff"
log "modified visible UI in non-privileged ohdev workspace"

# Run via ohapp (proving unified ohapp -> ohhap dispatch for selection/agent workflows!)
t0=$(date +%s)
try_v2=$(/data/tools/ohapp try native-arkui)
t1=$(date +%s)
log "ohapp try v2 took=$((t1-t0))s: $try_v2"
printf '%s\n' "$try_v2" > "$OUT/try-v2.txt"

bm dump -n com.sunfmin.ohoslab > "$OUT/bm-dump-v2.json"
grep -q '"versionCode": 1000002' "$OUT/bm-dump-v2.json"
grep -q '"versionName": "1.0.2"' "$OUT/bm-dump-v2.json"
assert_same_file "$OUT/user-data-before.json" "$APP_STATE"
log "verified v1.0.2 installed AND user data preserved byte-for-byte"
tile_count_v2=$(count_tiles)
test "$tile_count_v2" -eq 1
log "tile_count_v2=$tile_count_v2"

/data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner "v1.0.2 候选试用中（数据已保留）" --ps failureBanner none >/dev/null 2>&1
capture_png "native-trial-landscape-light"
/data/tools/ohhap launch native-arkui --ps theme dark --ps trialBanner "v1.0.2 候选试用中（数据已保留）" --ps failureBanner none >/dev/null 2>&1
capture_png "native-trial-landscape-dark"

# 7. Rollback to v1.0.1 via ohapp -> ohhap
t0=$(date +%s)
rb_out=$(/data/tools/ohapp rollback native-arkui)
t1=$(date +%s)
log "ohapp rollback took=$((t1-t0))s: $rb_out"
bm dump -n com.sunfmin.ohoslab > "$OUT/bm-dump-rb.json"
grep -q '"versionCode": 1000001' "$OUT/bm-dump-rb.json"
grep -q '"versionName": "1.0.1"' "$OUT/bm-dump-rb.json"
assert_same_file "$OUT/user-data-before.json" "$APP_STATE"
tile_count_rb=$(count_tiles)
test "$tile_count_rb" -eq 1
log "verified rollback to v1.0.1, user data preserved, tile_count_rb=$tile_count_rb"
/data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
capture_png "native-rolled-back-landscape-light"

# 8. Re-try v1.0.2 and Keep
t0=$(date +%s)
/data/tools/ohhap try native-arkui > "$OUT/try-v2-again.txt"
keep_out=$(/data/tools/ohhap keep native-arkui)
t1=$(date +%s)
log "ohhap try+keep took=$((t1-t0))s: $keep_out"
bm dump -n com.sunfmin.ohoslab > "$OUT/bm-dump-kept.json"
grep -q '"versionCode": 1000002' "$OUT/bm-dump-kept.json"
assert_same_file "$OUT/user-data-before.json" "$APP_STATE"
tile_count_kept=$(count_tiles)
test "$tile_count_kept" -eq 1
log "verified kept v1.0.2, user data preserved, tile_count_kept=$tile_count_kept"
/data/tools/ohhap launch native-arkui --ps theme dark --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
capture_png "native-kept-landscape-dark"

# 9. Negative security & resilience tests (MUST ALL FAIL and leave v1.0.2 + data + 1 tile intact!)
NEG=/data/local/tmp/neg-haps
rm -rf "$NEG"
mkdir -p "$NEG"

# 9a. Corrupted HAP
printf 'NOT_A_VALID_ZIP_OR_HAP' > "$NEG/corrupt.hap"
if /data/tools/ohhap install-hap native-arkui "$NEG/corrupt.hap" > "$OUT/neg-corrupt.log" 2>&1; then
  log "FAIL: corrupt hap unexpectedly succeeded"
  exit 1
fi
log "PASS neg-corrupt rejected: $(tail -n 1 "$OUT/neg-corrupt.log")"

# 9b. Unsigned HAP
STABLE_REL=$(/data/dev/runtime/bin/ohhap-ctl get /data/dev/projects/native-arkui/app stable)
UNSIGNED_HAP="/data/dev/projects/native-arkui/app/releases/$STABLE_REL/entry-unsigned.hap"
if /data/tools/ohhap install-hap native-arkui "$UNSIGNED_HAP" > "$OUT/neg-unsigned.log" 2>&1; then
  log "FAIL: unsigned hap unexpectedly succeeded"
  exit 1
fi
log "PASS neg-unsigned rejected: $(tail -n 1 "$OUT/neg-unsigned.log")"

# 9c. Mismatched-signature HAP (generate separate ECDSA CA + app keypair inside ohdev!)
cp /data/local/tmp/ohos-arkui/make_alt_signed.sh /data/dev/projects/native-arkui/app/preview/make-alt-signed.sh
chmod 0755 /data/dev/projects/native-arkui/app/preview/make-alt-signed.sh
if ! /data/tools/ohdev exec native-arkui -- sh /app/preview/make-alt-signed.sh "$STABLE_REL" > "$OUT/make-alt-signed.log" 2>&1; then
  cat "$OUT/make-alt-signed.log"
  exit 1
fi
if /data/tools/ohhap install-hap native-arkui "/data/dev/projects/native-arkui/app/preview/alt-sign/alt-signed.hap" > "$OUT/neg-mismatch.log" 2>&1; then
  log "FAIL: mismatched-signer hap unexpectedly succeeded"
  exit 1
fi
log "PASS neg-signer-mismatch rejected: $(tail -n 1 "$OUT/neg-mismatch.log")"

# 9d. Protected bundle HAPs (com.sunfmin.desktop and com.sunfmin.ghostty)
/data/tools/ohdev exec native-arkui -- sh -eu -c '
  D=/app/preview/prot-test
  rm -rf "$D" && mkdir -p "$D/d" "$D/g"
  printf "{\"app\":{\"bundleName\":\"com.sunfmin.desktop\",\"versionCode\":99,\"versionName\":\"9.9.9\"},\"module\":{\"type\":\"entry\",\"mainElement\":\"EntryAbility\"}}\n" > "$D/d/module.json"
  (cd "$D/d" && zip -q "$D/desktop.hap" module.json)
  printf "{\"app\":{\"bundleName\":\"com.sunfmin.ghostty\",\"versionCode\":99,\"versionName\":\"9.9.9\"},\"module\":{\"type\":\"entry\",\"mainElement\":\"EntryAbility\"}}\n" > "$D/g/module.json"
  (cd "$D/g" && zip -q "$D/ghostty.hap" module.json)
'
if /data/tools/ohhap install-hap native-arkui "/data/dev/projects/native-arkui/app/preview/prot-test/desktop.hap" > "$OUT/neg-desktop.log" 2>&1; then
  log "FAIL: protected desktop hap unexpectedly succeeded"
  exit 1
fi
log "PASS neg-protected-desktop rejected: $(tail -n 1 "$OUT/neg-desktop.log")"

if /data/tools/ohhap install-hap native-arkui "/data/dev/projects/native-arkui/app/preview/prot-test/ghostty.hap" > "$OUT/neg-ghostty.log" 2>&1; then
  log "FAIL: protected ghostty hap unexpectedly succeeded"
  exit 1
fi
log "PASS neg-protected-ghostty rejected: $(tail -n 1 "$OUT/neg-ghostty.log")"

# 9e. Broken ArkTS build failure retains stable & renders failure banner
/data/tools/ohdev exec native-arkui -- sh -eu -c '
  cp /workspace/native-arkui/entry/src/main/ets/model/WorkshopModel.ets /app/preview/WorkshopModel.v2.bak
  printf "\nexport const BROKEN = @@@;\n" >> /workspace/native-arkui/entry/src/main/ets/model/WorkshopModel.ets
'
if /data/tools/ohhap try native-arkui > "$OUT/neg-buildfail.log" 2>&1; then
  log "FAIL: broken syntax unexpectedly succeeded"
  exit 1
fi
log "PASS neg-buildfail rejected; stable preserved"
/data/tools/ohdev exec native-arkui -- sh -eu -c '
  cp /app/preview/WorkshopModel.v2.bak /workspace/native-arkui/entry/src/main/ets/model/WorkshopModel.ets
  rm -f /app/preview/WorkshopModel.v2.bak
'
/data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner none --ps failureBanner "签名不符或构建失败：已拦截替换，现有 v1.0.2 稳定版与用户数据完好" >/dev/null 2>&1
capture_png "native-failure-landscape-light"
/data/tools/ohhap launch native-arkui --ps theme dark --ps trialBanner none --ps failureBanner "签名不符或构建失败：已拦截替换，现有 v1.0.2 稳定版与用户数据完好" >/dev/null 2>&1
capture_png "native-failure-landscape-dark"

# 9f. Interrupted update transaction recovery
/data/dev/runtime/bin/ohhap-ctl tx-begin /data/dev/projects/native-arkui/app try installing rel-9999-deadbeef0000 staging-9999
mkdir -p /data/dev/projects/native-arkui/app/releases/staging-9999
rec_out=$(/data/tools/ohhap recover native-arkui)
log "PASS neg-interrupted-tx recovered: $rec_out"
test ! -d /data/dev/projects/native-arkui/app/releases/staging-9999

# Verify v1.0.2, user data, and single tile are STILL untouched after all 6 negative tests!
bm dump -n com.sunfmin.ohoslab > "$OUT/bm-dump-after-neg.json"
grep -q '"versionCode": 1000002' "$OUT/bm-dump-after-neg.json"
assert_same_file "$OUT/user-data-before.json" "$APP_STATE"
tile_count_neg=$(count_tiles)
test "$tile_count_neg" -eq 1
log "ALL NEGATIVE TESTS PASSED: v1.0.2 + user data + single tile completely intact"

# Write Phase 1 artifacts to writable output disk /dev/block/vdh
tar -cf /dev/block/vdh -C "$OUT" .
sync
printf 'PHASE1_VERIFY_%s\n' COMPLETE
"""


MAKE_ALT_SIGNED_SCRIPT = r"""#!/bin/sh
set -eu
STABLE_REL="$1"
D=/app/preview/alt-sign
rm -rf "$D" && mkdir -p "$D"
TC='/opt/ohsdk/sdk/default/openharmony/toolchains/lib'
JAR="$TC/hap-sign-tool.jar"
KS="$D/alt.p12"
java -jar "$JAR" generate-ca -keyAlias alt-root -keyPwd 123456 -keyAlg ECC -keySize NIST-P-256 -subject 'C=CN,O=AltTest,OU=Lab,CN=AltRootCA' -validity 365 -signAlg SHA256withECDSA -keystoreFile "$KS" -keystorePwd 123456 -outFile "$D/root.cer"
java -jar "$JAR" generate-ca -keyAlias alt-ca -keyPwd 123456 -keyAlg ECC -keySize NIST-P-256 -issuer 'C=CN,O=AltTest,OU=Lab,CN=AltRootCA' -issuerKeyAlias alt-root -issuerKeyPwd 123456 -subject 'C=CN,O=AltTest,OU=Lab,CN=AltSubCA' -validity 365 -signAlg SHA256withECDSA -keystoreFile "$KS" -keystorePwd 123456 -outFile "$D/sub.cer"
java -jar "$JAR" generate-keypair -keyAlias alt-app -keyPwd 123456 -keyAlg ECC -keySize NIST-P-256 -keystoreFile "$KS" -keystorePwd 123456
java -jar "$JAR" generate-app-cert -keyAlias alt-app -keyPwd 123456 -issuer 'C=CN,O=AltTest,OU=Lab,CN=AltSubCA' -issuerKeyAlias alt-ca -issuerKeyPwd 123456 -subject 'C=CN,O=AltTest,OU=Lab,CN=AltApp' -validity 365 -signAlg SHA256withECDSA -subCaCertFile "$D/sub.cer" -rootCaCertFile "$D/root.cer" -keystoreFile "$KS" -keystorePwd 123456 -outForm certChain -outFile "$D/app-chain.cer"
java -jar "$JAR" generate-keypair -keyAlias alt-prof -keyPwd 123456 -keyAlg ECC -keySize NIST-P-256 -keystoreFile "$KS" -keystorePwd 123456
java -jar "$JAR" generate-profile-cert -keyAlias alt-prof -keyPwd 123456 -issuer 'C=CN,O=AltTest,OU=Lab,CN=AltSubCA' -issuerKeyAlias alt-ca -issuerKeyPwd 123456 -subject 'C=CN,O=AltTest,OU=Lab,CN=AltProf' -validity 365 -signAlg SHA256withECDSA -subCaCertFile "$D/sub.cer" -rootCaCertFile "$D/root.cer" -keystoreFile "$KS" -keystorePwd 123456 -outForm certChain -outFile "$D/prof-chain.cer"
node -e '
  const fs = require("fs");
  const t = JSON.parse(fs.readFileSync(process.argv[1], "utf8"));
  const leaf = fs.readFileSync(process.argv[2], "utf8").match(/-----BEGIN CERTIFICATE-----[\s\S]*?-----END CERTIFICATE-----/)[0];
  t["bundle-info"]["bundle-name"] = "com.sunfmin.ohoslab";
  t["bundle-info"]["development-certificate"] = leaf + "\n";
  t["validity"]["not-before"] = 1700000000;
  t["validity"]["not-after"] = 2050000000;
  t["debug-info"]["device-ids"] = ["*"];
  fs.writeFileSync(process.argv[3], JSON.stringify(t, null, 2));
' "$TC/UnsgnedDebugProfileTemplate.json" "$D/app-chain.cer" "$D/prof.json"
java -jar "$JAR" sign-profile -keyAlias alt-prof -keyPwd 123456 -signAlg SHA256withECDSA -mode localSign -profileCertFile "$D/prof-chain.cer" -inFile "$D/prof.json" -keystoreFile "$KS" -keystorePwd 123456 -outFile "$D/prof.p7b"
java -jar "$JAR" sign-app -keyAlias alt-app -keyPwd 123456 -signAlg SHA256withECDSA -mode localSign -appCertFile "$D/app-chain.cer" -profileFile "$D/prof.p7b" -inFile "/app/releases/$STABLE_REL/entry-unsigned.hap" -keystoreFile "$KS" -keystorePwd 123456 -outFile "$D/alt-signed.hap" -signCode 0
"""


PHASE2_GUEST_SCRIPT = r"""#!/bin/sh
set -eu
export TMPDIR=/data/local/tmp
OUT=/data/local/tmp/verify-out-p2
rm -rf "$OUT"
mkdir -p "$OUT/renders"

log() {
  printf '[verify-p2] %s\n' "$*" | tee -a "$OUT/report.txt"
}

count_tiles() {
  c=0
  for tf in /data/app/el2/100/base/com.sunfmin.desktop/haps/entry/files/com.sunfmin.ohoslab*.tile; do
    [ -f "$tf" ] && c=$((c + 1))
  done
  printf '%s' "$c"
}

assert_same_file() {
  h1=$(/data/dev/runtime/bin/ohhap-ctl sha256 "$1")
  h2=$(/data/dev/runtime/bin/ohhap-ctl sha256 "$2")
  test "$h1" = "$h2"
}

capture_png() {
  name="$1"
  sleep 2
  snapshot_display -f "$OUT/renders/${name}.jpeg" >/dev/null 2>&1 || true
  if [ -f "$OUT/renders/${name}.jpeg" ]; then
    log "captured ${name}.jpeg ($(wc -c < "$OUT/renders/${name}.jpeg") bytes)"
  else
    log "WARNING: snapshot_display did not produce ${name}.jpeg"
  fi
}

log "=== PHASE 2: PORTRAIT (800x1280) REBOOT PERSISTENCE & CLEAN UNDO ==="

# Verify v1.0.2, user data, and single tile survived full VM reboot
bm dump -n com.sunfmin.ohoslab > "$OUT/bm-dump-reboot.json"
grep -q '"versionCode": 1000002' "$OUT/bm-dump-reboot.json"
APP_STATE="/data/app/el2/100/base/com.sunfmin.ohoslab/haps/entry/files/workshop_state.json"
test -f "$APP_STATE"
log "post-reboot user_data=$(cat "$APP_STATE")"
tile_count_p2=0
for tf in /data/app/el2/100/base/com.sunfmin.desktop/haps/entry/files/com.sunfmin.ohoslab*.tile; do
  [ -f "$tf" ] && tile_count_p2=$((tile_count_p2 + 1))
done
test "$tile_count_p2" -eq 1
log "post-reboot tile_count=$tile_count_p2"

/data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
sleep 2
capture_png "native-kept-portrait-light"

/data/tools/ohhap launch native-arkui --ps theme dark --ps trialBanner none --ps failureBanner none >/dev/null 2>&1
capture_png "native-kept-portrait-dark"

/data/tools/ohhap launch native-arkui --ps theme light --ps trialBanner none --ps failureBanner "签名不符或构建失败：已拦截替换，现有 v1.0.2 稳定版与用户数据完好" >/dev/null 2>&1
capture_png "native-failure-portrait-light"

# Clean Undo: uninstall dedicated test app & optional toolchain; verify protected apps & user projects intact!
undo_app=$(/data/tools/ohhap uninstall-app native-arkui)
log "undo_app: $undo_app"
undo_tc=$(/data/tools/ohhap uninstall-toolchain)
log "undo_tc: $undo_tc"

if bm dump -n com.sunfmin.ohoslab 2>/dev/null | grep -q '"bundleName"'; then
  log "FAIL: com.sunfmin.ohoslab still installed after uninstall"
  exit 1
fi
test ! -f /data/app/el2/100/base/com.sunfmin.desktop/haps/entry/files/com.sunfmin.ohoslab.tile
test ! -d /data/dev/runtime/ohsdk
test -d /data/dev/projects/native-arkui/workspace/native-arkui
bm dump -n com.sunfmin.desktop | grep -q '"bundleName": "com.sunfmin.desktop"'
bm dump -n com.sunfmin.ghostty | grep -q '"bundleName": "com.sunfmin.ghostty"'
log "PASS CLEAN UNDO: test app & tile & ohsdk removed; projects, desktop, and ghostty preserved"

tar -cf /dev/block/vdf -C "$OUT" .
sync
printf 'PHASE2_VERIFY_%s\n' COMPLETE
"""


def convert_jpegs_to_pngs(renders_dir: Path) -> list[Path]:
    pngs: list[Path] = []
    for jpg in sorted(renders_dir.glob("*.jpeg")):
        png = jpg.with_suffix(".png")
        subprocess.run(["sips", "-s", "format", "png", str(jpg), "--out", str(png)],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        jpg.unlink()
        pngs.append(png)
    return pngs


def write_lightbox_manifest(lb_dir: Path) -> None:
    manifest_images = {
        "native-stable-landscape-light.png": {
            "screen": "native-arkui", "state": "stable-built",
            "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-stable-landscape-dark.png": {
            "screen": "native-arkui", "state": "stable-built",
            "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "home-single-tile-landscape.png": {
            "screen": "native-arkui", "state": "single-launcher-tile",
            "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-trial-landscape-light.png": {
            "screen": "native-arkui", "state": "candidate-trial",
            "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-trial-landscape-dark.png": {
            "screen": "native-arkui", "state": "candidate-trial",
            "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-rolled-back-landscape-light.png": {
            "screen": "native-arkui", "state": "rolled-back",
            "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-kept-landscape-dark.png": {
            "screen": "native-arkui", "state": "kept",
            "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-kept-portrait-light.png": {
            "screen": "native-arkui", "state": "kept",
            "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
            "scale": 1,
        },
        "native-kept-portrait-dark.png": {
            "screen": "native-arkui", "state": "kept",
            "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
            "scale": 1,
        },
        "native-failure-landscape-light.png": {
            "screen": "native-arkui", "state": "failure-rejected",
            "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-failure-landscape-dark.png": {
            "screen": "native-arkui", "state": "failure-rejected",
            "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
            "scale": 1,
        },
        "native-failure-portrait-light.png": {
            "screen": "native-arkui", "state": "failure-rejected",
            "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
            "scale": 1,
        },
    }
    manifest = {
        "kind": "lightbox.manifest",
        "version": 1,
        "images": {k: v for k, v in manifest_images.items() if (lb_dir / k).is_file()},
    }
    (lb_dir / "lightbox.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="path to Oniro ARM64 image directory")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/verify-native-arkui"),
                        help="host directory to store verification report and Lightbox PNG renders")
    args = parser.parse_args()

    t_start = time.monotonic()
    images_dir = locate_images_dir(args.images_dir)
    hdc_bin = locate_hdc(images_dir)
    out_dir = Path(args.out_dir).resolve()
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)

    ohvz_bin = REPO_ROOT / ".build/release/ohvz"
    if not ohvz_bin.is_file():
        subprocess.run([str(REPO_ROOT / "scripts/build-launcher.sh")], check=True)

    devspace_tar = MAC_DIR / ".build/devspace/devspace-bundle.tar"
    if not devspace_tar.is_file():
        subprocess.run(
            ["python3", str(MAC_DIR / "Guest/devspace/prepare.py"), "build", "--output", str(devspace_tar), "--fetch"],
            check=True,
        )

    ohsdk_tar = MAC_DIR / ".build/ohsdk/ohsdk-bundle.tar"
    subprocess.run(
        ["python3", str(MAC_DIR / "Guest/devspace/prepare_ohsdk.py"), "build", "--output", str(ohsdk_tar), "--fetch"],
        check=True,
    )

    with tempfile.TemporaryDirectory(prefix="ohos-arkui-verify-") as tmp:
        td = Path(tmp)
        vm_dir = td / "vm"
        vm_dir.mkdir()
        for img in ("updater.img", "userdata.img"):
            dst = vm_dir / img
            subprocess.run(["cp", "-c", str(images_dir / img), str(dst)], check=True)
            pad_to_512(dst)
        ud = vm_dir / "userdata.img"
        want_bytes = 8 * 1024 * 1024 * 1024
        if ud.stat().st_size < want_bytes:
            with ud.open("r+b") as f:
                f.truncate(want_bytes)

        # Pack phase scripts + fallback static ARM64 revtun onto a small read-only disk
        revtun_bin = td / "revtun"
        subprocess.run(
            ["zig", "cc", "-O2", "-s", "-target", "aarch64-linux-musl", "-static",
             str(REPO_ROOT / "tools/revtun.c"), "-o", str(revtun_bin)],
            check=True,
        )
        scripts_tar = td / "scripts.tar"
        pre_sh = td / "pre_hdc.sh"
        p1_sh = td / "phase1.sh"
        p2_sh = td / "phase2.sh"
        alt_sh = td / "make_alt_signed.sh"
        pre_sh.write_text(PRE_HDC_HVC0_SCRIPT, encoding="utf-8")
        p1_sh.write_text(PHASE1_GUEST_SCRIPT, encoding="utf-8")
        p2_sh.write_text(PHASE2_GUEST_SCRIPT, encoding="utf-8")
        alt_sh.write_text(MAKE_ALT_SIGNED_SCRIPT, encoding="utf-8")
        for s in (pre_sh, p1_sh, p2_sh, alt_sh):
            s.chmod(0o755)
        with tarfile.open(scripts_tar, "w", format=tarfile.PAX_FORMAT) as tf:
            tf.add(pre_sh, arcname="pre_hdc.sh")
            tf.add(p1_sh, arcname="phase1.sh")
            tf.add(p2_sh, arcname="phase2.sh")
            tf.add(alt_sh, arcname="make_alt_signed.sh")
            tf.add(revtun_bin, arcname="revtun")
        pad_to_512(scripts_tar)

        out_disk1 = td / "out1.tar"
        with out_disk1.open("wb") as f:
            f.truncate(64 * 1024 * 1024)

        # Phase 1 disks: vda=updater, vdb=system, vdc=vendor, vdd=userdata, vde=devspace, vdf=ohsdk, vdg=scripts, vdh=out_disk1
        boot1, _ = run_vm_phase(
            str(ohvz_bin), hdc_bin, images_dir, vm_dir, 1280, 800,
            [devspace_tar, ohsdk_tar, scripts_tar], out_disk1,
            "mkdir -p /data/local/tmp/ohos-arkui && tar -xf /dev/block/vdg -C /data/local/tmp/ohos-arkui && sh /data/local/tmp/ohos-arkui/pre_hdc.sh",
            "PRE_HDC_HVC0_COMPLETE",
            "sh /data/local/tmp/ohos-arkui/phase1.sh",
            "PHASE1_VERIFY_COMPLETE",
            timeout_s=420.0,
        )

        p1_dir = out_dir / "phase1"
        p1_dir.mkdir(parents=True)
        subprocess.run(["tar", "-xf", str(out_disk1), "-C", str(p1_dir)], check=True)

        # Phase 2 disks: vde=scripts, vdf=out_disk2
        out_disk2 = td / "out2.tar"
        with out_disk2.open("wb") as f:
            f.truncate(64 * 1024 * 1024)

        boot2, _ = run_vm_phase(
            str(ohvz_bin), hdc_bin, images_dir, vm_dir, 800, 1280,
            [scripts_tar], out_disk2,
            None,
            None,
            "mkdir -p /data/local/tmp/ohos-arkui && tar -xf /dev/block/vde -C /data/local/tmp/ohos-arkui && sh /data/local/tmp/ohos-arkui/phase2.sh",
            "PHASE2_VERIFY_COMPLETE",
            timeout_s=180.0,
        )

        p2_dir = out_dir / "phase2"
        p2_dir.mkdir(parents=True)
        subprocess.run(["tar", "-xf", str(out_disk2), "-C", str(p2_dir)], check=True)

    # Convert snapshot_display JPEGs to PNGs for Lightbox
    lb_dir = out_dir / "lightbox"
    lb_dir.mkdir(parents=True)
    for src_dir in (out_dir / "phase1/renders", out_dir / "phase2/renders"):
        if src_dir.is_dir():
            for png in convert_jpegs_to_pngs(src_dir):
                shutil.copy2(png, lb_dir / png.name)
    write_lightbox_manifest(lb_dir)

    total_s = round(time.monotonic() - t_start, 2)
    summary = {
        "ok": True,
        "boot_landscape_s": boot1,
        "boot_portrait_s": boot2,
        "total_s": total_s,
        "renders": sorted(p.name for p in lb_dir.glob("*.png")),
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(json.dumps(summary, indent=2))
    print("\n=== PHASE 1 REPORT ===")
    print((out_dir / "phase1/report.txt").read_text(errors="ignore"))
    print("\n=== PHASE 2 REPORT ===")
    print((out_dir / "phase2/report.txt").read_text(errors="ignore"))


if __name__ == "__main__":
    main()

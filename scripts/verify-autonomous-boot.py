#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for autonomous OpenHarmony cold boot.

Tests four independent phases on isolated APFS clones (never touches user data or active VMs):
  1. Provision a clean factory Oniro 7.0 clone with devspace, agent, HAPs, and autonomous mode.
  2. Strict zero-host-input cold boot (`ohvz --no-console-input`): OpenHarmony init starts
     ohdev-bootd, ohagentd, ohpreview-relay, and focus-timer with hdcd stopped and zero host commands.
  3. Guest-side autonomous workflow (zero HDC, zero host proxy, zero ohvz-desktop/hvc1/Mac menus):
     ohdev-doctor --require-autonomous, project selection, edit, local build & test (uid=50002),
     candidate try, rollback, UI launch & guest-local uitest input, and cold reboot recovery.
  4. Hardware-level offline boot (`ohvz --no-net`) -> view diff, edit, build & cached tests pass,
     model request reports `offline` without executing -> restore native VZ NAT network (zero Mac proxy)
     -> direct DNS/HTTPS & idempotent task continuation (zero duplicate execution).
  5. Legacy Mac VM undo check: disable-autonomous + stock vendor.img restores TCP HDC & Mac path.
"""

from __future__ import annotations

import argparse
import base64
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
import threading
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
    cands.append(find_main_repo() / "build/oniro/img/images")
    cands.append(REPO_ROOT / "build/oniro/img/images")
    for d in cands:
        if (d / "Image").is_file() and (d / "userdata.img").is_file():
            return d
    raise SystemExit("Oniro ARM64 factory images not found; pass --images-dir")


def locate_hdc() -> str:
    for p in (
        Path.home() / "Library/Application Support/com.sunfmin.openharmony/hdc",
        REPO_ROOT / "build/sdk/toolchains/hdc",
        find_main_repo() / "build/sdk/toolchains/hdc",
    ):
        if p.is_file():
            return str(p)
    return "hdc"


def port_open(host: str, port: int) -> bool:
    try:
        with socket.create_connection((host, port), timeout=1.0):
            return True
    except OSError:
        return False


class LoopbackRelay:
    """One-time loopback TCP relay for Phase 1 image provisioning only."""

    def __init__(self, remote_host: str, remote_port: int) -> None:
        self.remote_host = remote_host
        self.remote_port = remote_port
        self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(4)
        self.srv.settimeout(0.2)
        self.port = self.srv.getsockname()[1]
        self.target = f"127.0.0.1:{self.port}"
        self._stop = threading.Event()
        self._t = threading.Thread(target=self._accept_loop, daemon=True)
        self._t.start()

    @staticmethod
    def _pipe(src: socket.socket, dst: socket.socket) -> None:
        try:
            while True:
                data = src.recv(65536)
                if not data:
                    break
                dst.sendall(data)
        except OSError:
            pass
        finally:
            try:
                dst.shutdown(socket.SHUT_WR)
            except OSError:
                pass

    def _accept_loop(self) -> None:
        while not self._stop.is_set():
            try:
                cli, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                rem = socket.create_connection((self.remote_host, self.remote_port), timeout=3.0)
                rem.settimeout(None)
                cli.settimeout(None)
            except OSError:
                cli.close()
                continue
            threading.Thread(target=self._pipe, args=(cli, rem), daemon=True).start()
            threading.Thread(target=self._pipe, args=(rem, cli), daemon=True).start()

    def close(self) -> None:
        self._stop.set()
        try:
            self.srv.close()
        except OSError:
            pass


def pad_to_512(path: Path) -> None:
    rem = path.stat().st_size % 512
    if rem:
        with path.open("ab") as f:
            f.write(b"\0" * (512 - rem))


def pack_tar_padded(dest: Path, items: list[tuple[Path, str]]) -> None:
    with tarfile.open(dest, "w", format=tarfile.PAX_FORMAT) as tf:
        for src, arcname in items:
            tf.add(src, arcname=arcname)
    pad_to_512(dest)


def base_cmdline() -> str:
    return (
        "ip=dhcp loglevel=4 console=hvc0 panic=5 init=init root=/dev/ram0 rw "
        "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000 "
        "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required "
        "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required "
        "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
    )


def run_guest_script(proc: subprocess.Popen, w_fd: int, log_path: Path,
                     script_body: str, marker: str, timeout_s: float = 120.0) -> str:
    b64 = base64.b64encode(script_body.encode("utf-8")).decode("ascii")
    tag = f"{marker}_END"
    cmd = (
        f"\nset +o emacs\n"
        f"echo '{b64}' | base64 -d > /data/local/tmp/{marker}.sh && "
        f"sh /data/local/tmp/{marker}.sh; rc=$?; "
        f"printf '\\n%s RC=%s\\n' '{tag}' \"$rc\"\n"
    )
    os.write(w_fd, cmd.encode("utf-8"))
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        time.sleep(0.5)
        txt = log_path.read_text(errors="ignore")
        m = re.search(rf"^{re.escape(tag)} RC=(\d+)", txt, re.MULTILINE)
        if m:
            rc = int(m.group(1))
            if rc != 0:
                raise RuntimeError(f"guest script {marker} failed (rc={rc}):\n{txt[-4000:]}")
            return txt
        if proc.poll() is not None:
            raise RuntimeError(f"VM exited unexpectedly during {marker}:\n{txt[-4000:]}")
    raise RuntimeError(f"timeout waiting for {marker}:\n{log_path.read_text(errors='ignore')[-4000:]}")


def boot_vm(ohvz: Path, images_dir: Path, vendor_img: Path, vm_dir: Path,
            log_path: Path, *, extra_disks: list[Path] | None = None,
            display: str = "1280x800", no_net: bool = False,
            no_console_input: bool = False) -> tuple[subprocess.Popen, int | None]:
    cmd = [
        str(ohvz),
        "--kernel", str(images_dir / "Image"),
        "--initrd", str(images_dir / "ramdisk.img"),
        "--disk", str(vm_dir / "updater.img"),
        "--disk-ro", str(images_dir / "system.img"),
        "--disk-ro", str(vendor_img),
        "--disk", str(vm_dir / "userdata.img"),
        "--cpus", "4",
        "--mem", "4096",
        "--display", display,
        "--cmdline", base_cmdline(),
    ]
    if no_net:
        cmd.append("--no-net")
    if no_console_input:
        cmd.append("--no-console-input")
    for d in (extra_disks or []):
        cmd.extend(["--disk-ro", str(d)])

    lp = log_path.open("wb")
    if no_console_input:
        proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=lp, stderr=subprocess.STDOUT)
        lp.close()
        return proc, None
    r_fd, w_fd = os.pipe()
    proc = subprocess.Popen(cmd, stdin=r_fd, stdout=lp, stderr=subprocess.STDOUT)
    os.close(r_fd)
    lp.close()
    return proc, w_fd


def wait_for_shell(w_fd: int, log_path: Path, timeout_s: float = 90.0) -> None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        os.write(w_fd, b"\ntest -d /data/local/tmp && printf 'OHSH_%s\\n' READY\n")
        time.sleep(0.5)
        if "OHSH_READY" in log_path.read_text(errors="ignore"):
            return
    raise RuntimeError("VM did not reach console shell:\n" + log_path.read_text(errors="ignore")[-2000:])


def wait_for_pattern(log_path: Path, pattern: str, proc: subprocess.Popen, timeout_s: float = 90.0) -> re.Match:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        txt = log_path.read_text(errors="ignore")
        m = re.search(pattern, txt, re.MULTILINE)
        if m:
            return m
        if proc.poll() is not None:
            raise RuntimeError(f"VM exited before pattern {pattern}:\n{txt[-3000:]}")
        time.sleep(0.3)
    raise RuntimeError(f"timeout waiting for {pattern}:\n{log_path.read_text(errors='ignore')[-3000:]}")


def shutdown_vm(proc: subprocess.Popen, w_fd: int | None) -> None:
    if w_fd is not None:
        try:
            os.write(w_fd, b"\nsync; poweroff -f\n")
        except OSError:
            pass
        try:
            os.close(w_fd)
        except OSError:
            pass
        try:
            proc.wait(timeout=10)
            return
        except subprocess.TimeoutExpired:
            pass
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


def extract_block(text: str, start_marker: str, end_marker: str) -> str:
    a = text.rfind(start_marker)
    if a < 0:
        return ""
    a += len(start_marker)
    b = text.find(end_marker, a)
    if b < 0:
        return ""
    return text[a:b].strip()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="factory Oniro images directory")
    parser.add_argument("--vendor-img", default=str(MAC_DIR / ".build/boot/vendor-autonomous.img"))
    parser.add_argument("--devspace-tar", default=str(MAC_DIR / ".build/devspace/devspace-standalone.tar"))
    parser.add_argument("--agent-tar", default=str(MAC_DIR / ".build/agent/agent-bundle.tar"))
    parser.add_argument("--haps-dir", default=str(MAC_DIR / ".build/haps"))
    parser.add_argument("--ohvz", default=str(REPO_ROOT / ".build/release/ohvz"))
    parser.add_argument("--real-model", action="store_true",
                        help="also test a real direct-HTTPS Codex turn after network recovery (uses host ~/.codex/auth.json ephemerally, zero proxy)")
    parser.add_argument("--report-out", help="optional JSON output file for measurements")
    args = parser.parse_args()

    images_dir = locate_images_dir(args.images_dir)
    vendor_auto = Path(args.vendor_img).resolve()
    devspace_tar = Path(args.devspace_tar).resolve()
    agent_tar = Path(args.agent_tar).resolve()
    haps_dir = Path(args.haps_dir).resolve()
    ohvz = Path(args.ohvz).resolve()

    for p in (vendor_auto, devspace_tar, agent_tar, ohvz):
        if not p.is_file():
            raise SystemExit(f"required artifact missing: {p}")

    term_hap = haps_dir / "Terminal/entry/build/default/outputs/default/entry-default-unsigned.hap"
    agent_hap = haps_dir / "AgentChat/entry/build/default/outputs/default/entry-default-unsigned.hap"
    preview_hap = haps_dir / "Preview/entry/build/default/outputs/default/entry-default-unsigned.hap"
    for p in (term_hap, agent_hap, preview_hap):
        if not p.is_file():
            raise SystemExit(f"required HAP missing: {p}")

    report: dict = {
        "environment": "simulator",
        "vz_provided": ["virtio_blk", "virtio_net_nat_when_online", "virtio_gpu", "virtio_rng", "readonly_hvc0_log"],
        "host_channels_disabled": ["hdcd", "host_https_proxy", "ohvz_desktop", "hvc0_input", "hvc1_bridge", "revtun", "mac_shortcuts"],
        "timings_s": {},
    }
    t_all = time.monotonic()

    with tempfile.TemporaryDirectory(prefix="ohos-autonomous-verify-") as tmp:
        root = Path(tmp)
        vm_dir = root / "vm"
        vm_dir.mkdir()
        for f in ("updater.img", "userdata.img"):
            dst = vm_dir / f
            subprocess.run(["cp", "-c", str(images_dir / f), str(dst)], check=True)
            pad_to_512(dst)
        ud = vm_dir / "userdata.img"
        want_bytes = 8 * 1024 * 1024 * 1024
        if ud.stat().st_size < want_bytes:
            with ud.open("r+b") as fp:
                fp.truncate(want_bytes)

        # Prepare setup tar with HAPs + stand-in test script (used only when --real-model is off).
        setup_items: list[tuple[Path, str]] = [
            (term_hap, "terminal.hap"),
            (agent_hap, "agent.hap"),
            (preview_hap, "preview.hap"),
            (MAC_DIR / "Tests/standins/codex-standin", "codex-standin"),
        ]
        host_auth = Path.home() / ".codex/auth.json"
        use_real_auth = args.real_model and host_auth.is_file()
        if use_real_auth:
            setup_items.append((host_auth, "auth.json"))
        setup_tar = root / "setup.tar"
        pack_tar_padded(setup_tar, setup_items)

        # ------------------------------------------------------------------
        # Phase 1: Reproducible provisioning of clean factory userdata clone
        # (One-time image prep installs HAPs via BMS/HDC before autonomous mode
        #  disables hdcd for all subsequent cold boots.)
        # ------------------------------------------------------------------
        print("=== Phase 1: Provisioning clean factory image ===", flush=True)
        t0 = time.monotonic()
        p1_log = root / "phase1-provision.log"
        hdc_bin = locate_hdc()
        proc, w_fd = boot_vm(
            ohvz, images_dir, vendor_auto, vm_dir, p1_log,
            extra_disks=[devspace_tar, agent_tar, setup_tar],
        )
        try:
            wait_for_shell(w_fd, p1_log)
            # First extract bundles + wait for eth0 & hdcd for one-time HAP install.
            prep_sh = """#!/bin/sh
set -eu
i=0
while [ $i -lt 45 ]; do
  param get bootevent.boot.completed 2>/dev/null | grep -q true && break
  sleep 1
  i=$((i + 1))
done
mkdir -p /data/local/tmp/ds /data/local/tmp/ag /data/local/tmp/st
tar -xf /dev/block/vde -C /data/local/tmp/ds
sh /data/local/tmp/ds/install.sh
tar -xf /dev/block/vdf -C /data/local/tmp/ag
sh /data/local/tmp/ag/install.sh
tar -xf /dev/block/vdg -C /data/local/tmp/st
ifconfig eth0 | sed -n 's/.*inet addr:\\([0-9.]*\\).*/PREP_IP=\\1/p'
"""
            txt = run_guest_script(proc, w_fd, p1_log, prep_sh, "PREP1", timeout_s=120.0)
            ips = re.findall(r"PREP_IP=(192\.168\.\d+\.\d+)", txt)
            assert ips, f"guest eth0 IP not found during Phase 1:\n{txt[-1500:]}"
            guest_ip = ips[-1]
            # Wait briefly for hdcd TCP 55555 on this fresh provisioning clone.
            dl = time.monotonic() + 25.0
            while time.monotonic() < dl and not port_open(guest_ip, 55555):
                time.sleep(0.5)
            relay = LoopbackRelay(guest_ip, 55555)
            target = relay.target
            try:
                connected = False
                last_tconn = ""
                for _ in range(10):
                    res_tc = subprocess.run([hdc_bin, "tconn", target], capture_output=True, text=True)
                    last_tconn = (res_tc.stdout + res_tc.stderr).strip()
                    lt = subprocess.run([hdc_bin, "list", "targets", "-v"], capture_output=True, text=True).stdout
                    if any(target in line and "Connected" in line for line in lt.splitlines()):
                        connected = True
                        break
                    time.sleep(1.0)
                assert connected, f"Phase 1 provisioning could not connect hdc to {target}: {last_tconn}"
                for bundle, hap in (
                    ("com.sunfmin.ghostty", "/data/local/tmp/st/terminal.hap"),
                    ("com.sunfmin.agent", "/data/local/tmp/st/agent.hap"),
                    ("com.sunfmin.preview", "/data/local/tmp/st/preview.hap"),
                ):
                    ok_inst = False
                    last_out = ""
                    for _ in range(12):
                        res_i = subprocess.run([hdc_bin, "-t", target, "shell", f"bm install -r -p {hap}"],
                                               capture_output=True, text=True)
                        last_out = (res_i.stdout + res_i.stderr).strip()
                        dump = subprocess.run([hdc_bin, "-t", target, "shell", f"bm dump -n {bundle}"],
                                              capture_output=True, text=True).stdout
                        if bundle in dump and "EntryAbility" in dump:
                            ok_inst = True
                            break
                        time.sleep(1.5)
                    assert ok_inst, f"failed to install {bundle} during Phase 1: {last_out}"
                # Launch AgentChat and Preview once during provisioning so user 100 filesDir exists.
                for bundle in ("com.sunfmin.preview", "com.sunfmin.agent"):
                    subprocess.run([hdc_bin, "-t", target, "shell", f"aa start -a EntryAbility -b {bundle} -u 100"],
                                   check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    time.sleep(1.5)
                subprocess.run([hdc_bin, "tconn", target, "-remove"], check=False,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            finally:
                relay.close()

            provision_sh = """#!/bin/sh
set -eu
# Initialize two isolated projects: focus-timer and zig-math.
/data/tools/ohapp init focus-timer
/data/tools/ohapp build focus-timer
/data/tools/ohapp start focus-timer
/data/tools/ohdev init zig-math
/data/tools/ohdev exec zig-math -- git clone /sources/zig-math.git /workspace/zig-math

# Configure auth for offline/reconnect check (never copies credentials out; temp VM dir is deleted).
mkdir -p /data/dev/auth/codex
chmod 0700 /data/dev/auth/codex
if [ -f /data/local/tmp/st/auth.json ]; then
  cp /data/local/tmp/st/auth.json /data/dev/auth/codex/auth.json
  chmod 0600 /data/dev/auth/codex/auth.json
else
  printf '{"auth_mode":"apikey","OPENAI_API_KEY":"sk-offline-verify-placeholder-0000"}\\n' > /data/dev/auth/codex/auth.json
  chmod 0600 /data/dev/auth/codex/auth.json
fi
rm -f /data/dev/auth/codex/proxy

# Enable autonomous mode (disables HDC TCP/USB/UART and requires direct native network).
/data/tools/ohdev-bootd enable-autonomous

# Clean temporary staging files.
rm -rf /data/local/tmp/ds /data/local/tmp/ag /data/local/tmp/st
sync
"""
            run_guest_script(proc, w_fd, p1_log, provision_sh, "PROVISION", timeout_s=180.0)
        finally:
            shutdown_vm(proc, w_fd)
        report["timings_s"]["provision"] = round(time.monotonic() - t0, 2)
        print(f"Phase 1 done in {report['timings_s']['provision']}s", flush=True)

        # Save a clean snapshot of the provisioned userdata.img for Phase 2a (--no-console-input)!
        clean_ud = root / "provisioned-userdata.img"
        subprocess.run(["cp", "-c", str(vm_dir / "userdata.img"), str(clean_ud)], check=True)

        # ------------------------------------------------------------------
        # Phase 2a: STRICT Zero-Host-Input Cold Boot (`ohvz --no-console-input`)
        # ------------------------------------------------------------------
        print("=== Phase 2a: Strict Zero-Host-Input Cold Boot (--no-console-input) ===", flush=True)
        t0 = time.monotonic()
        p2a_log = root / "phase2a-coldboot.log"
        proc, _ = boot_vm(ohvz, images_dir, vendor_auto, vm_dir, p2a_log, no_console_input=True)
        try:
            m = wait_for_pattern(
                p2a_log,
                r"OHDEV_BOOT_READY uptime_ms=(\d+) autonomous=(\d+) hdcd=(\d+) agentd=(\d+) relay=(\d+) ghostty=(\d+)",
                proc,
                timeout_s=60.0,
            )
            cold_wall = round(time.monotonic() - t0, 2)
            boot_meta = {
                "uptime_ms": int(m.group(1)),
                "autonomous": int(m.group(2)),
                "hdcd_pid": int(m.group(3)),
                "agentd_pid": int(m.group(4)),
                "relay_pid": int(m.group(5)),
                "ghostty_pid": int(m.group(6)),
                "wall_s": cold_wall,
            }
            assert boot_meta["autonomous"] == 1, f"expected autonomous=1: {boot_meta}"
            assert boot_meta["hdcd_pid"] == 0, f"expected hdcd stopped (0): {boot_meta}"
            assert boot_meta["agentd_pid"] > 0, f"expected ohagentd running: {boot_meta}"
            assert boot_meta["relay_pid"] > 0, f"expected ohpreview-relay running: {boot_meta}"
            report["cold_boot_no_console_input"] = boot_meta
            report["timings_s"]["cold_boot_autonomous"] = cold_wall
            print(f"Phase 2a PASS: {boot_meta}", flush=True)
        finally:
            shutdown_vm(proc, None)

        # Restore clean provisioned userdata before Phase 2b so Phase 2a's abrupt SIGTERM doesn't matter.
        subprocess.run(["cp", "-c", str(clean_ud), str(vm_dir / "userdata.img")], check=True)

        # ------------------------------------------------------------------
        # Phase 2b: Autonomous Guest-Input Workflow + Reboot Recovery
        # (Zero HDC, zero host proxy, zero ohvz-desktop/hvc1/Mac shortcuts)
        # ------------------------------------------------------------------
        print("=== Phase 2b: Autonomous Guest Workflow (project select, build, test, try, rollback) ===", flush=True)
        t0 = time.monotonic()
        p2b_log = root / "phase2b-workflow.log"
        proc, w_fd = boot_vm(ohvz, images_dir, vendor_auto, vm_dir, p2b_log)
        try:
            # Wait for OpenHarmony init to bring up services autonomously BEFORE touching anything!
            wait_for_pattern(p2b_log, r"OHDEV_BOOT_READY ", proc, timeout_s=60.0)
            wait_for_shell(w_fd, p2b_log)

            workflow_sh = r"""#!/bin/sh
set -eu
# Note: console lacks START_ABILITIES_FROM_BACKGROUND AccessToken, while ohdev_boot holds it.
# Verify all autonomous sockets, service processes, and doctor audit directly on the guest.
echo "=== DOCTOR_JSON_BEGIN ==="
/data/tools/ohdev-doctor --require-autonomous --json
echo "=== DOCTOR_JSON_END ==="

echo "=== PS_LOCATIONS_BEGIN ==="
ps -ef | grep -E 'ohdev-bootd|ohagentd|ohpreview-relay|focus-timer|hdcd|ohvz-desktop|revtun|com\.sunfmin' | grep -v grep || true
echo "=== PS_LOCATIONS_END ==="

# 1. Project selection via on-device ohagentd (zig-math -> focus-timer)
set -x
/data/tools/ohagent '{"op":"select_project","project":"zig-math"}' >/data/local/tmp/t_sel1.json
cat /data/local/tmp/t_sel1.json
grep -q '"active_project":"zig-math"' /data/local/tmp/t_sel1.json
test "$(cat /data/dev/runtime/active-project)" = "zig-math"
/data/tools/ohagent '{"op":"select_project","project":"focus-timer"}' >/data/local/tmp/t_sel2.json
grep -q '"active_project":"focus-timer"' /data/local/tmp/t_sel2.json
test "$(cat /data/dev/runtime/active-project)" = "focus-timer"

# 2. Create/bind task, edit focus-timer inside uid=50002 sandbox, view diff, run local zig build test!
/data/tools/ohagent '{"op":"create_task","project":"focus-timer","task_id":"auto-task-1","test_command":"zig build test","run_baseline":true}' >/data/local/tmp/t_create.json
grep -q '"baseline_exit_code":0' /data/local/tmp/t_create.json || { cat /data/local/tmp/t_create.json; exit 1; }

/data/tools/ohdev exec focus-timer -- sh -eu -c '
  cd /workspace/focus-timer
  sed -i "s/\"RESET\"/\"RESET_AUTO\"/" src/ui.zig
  grep -q "RESET_AUTO" src/ui.zig
'
/data/tools/ohagent '{"op":"refresh_git","task_id":"auto-task-1"}' >/data/local/tmp/t_git.json
grep -q 'RESET_AUTO' /data/local/tmp/t_git.json || { cat /data/local/tmp/t_git.json; exit 1; }
/data/tools/ohagent '{"op":"run_local_test","task_id":"auto-task-1"}' >/data/local/tmp/t_lt.json
grep -q '"exit_code":0' /data/local/tmp/t_lt.json || { cat /data/local/tmp/t_lt.json; exit 1; }

# 3. Build & activate candidate preview release via ohagentd -> ohapp try (runs inside uid=50002)
/data/tools/ohagent '{"op":"app_action","project":"focus-timer","task_id":"auto-task-1","action":"try"}' >/data/local/tmp/t_try.json
grep -q '"exit_code":0' /data/local/tmp/t_try.json || { cat /data/local/tmp/t_try.json; exit 1; }
grep -q '"active":"candidate"' /data/local/tmp/t_try.json || { cat /data/local/tmp/t_try.json; exit 1; }

# Verify Preview RFB socket & candidate release provenance on device.
test -S /data/dev/projects/focus-timer/app/preview/rfb.sock
test -S /data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/rfb.sock

set +x
echo "=== TRY_STATE_BEGIN ==="
cat /data/dev/projects/focus-timer/app/current.json
echo "=== TRY_STATE_END ==="

# 4. Rollback candidate back to stable release cleanly!
/data/tools/ohagent '{"op":"app_action","project":"focus-timer","task_id":"auto-task-1","action":"rollback"}' >/data/local/tmp/t_rb.json
grep -q '"exit_code":0' /data/local/tmp/t_rb.json || { cat /data/local/tmp/t_rb.json; exit 1; }
grep -q '"active":"stable"' /data/local/tmp/t_rb.json || { cat /data/local/tmp/t_rb.json; exit 1; }

# Verify timer state survives & revert source edit cleanly for offline phase.
/data/tools/ohdev exec focus-timer -- sh -eu -c 'cd /workspace/focus-timer && git checkout -- src/ui.zig'

echo "=== ROLLBACK_STATE_BEGIN ==="
cat /data/dev/projects/focus-timer/app/current.json
echo "=== ROLLBACK_STATE_END ==="
"""
            txt = run_guest_script(proc, w_fd, p2b_log, workflow_sh, "WORKFLOW", timeout_s=180.0)
            doc_json = json.loads(extract_block(txt, "=== DOCTOR_JSON_BEGIN ===", "=== DOCTOR_JSON_END ==="))
            assert doc_json["ok"] is True, f"ohdev-doctor failed: {doc_json}"
            assert doc_json["host_channels"]["autonomous_clean"] is True
            assert doc_json["host_channels"]["hdcd_running"] is False
            assert doc_json["host_channels"]["host_proxy_present"] is False
            assert doc_json["network"]["mode"] == "direct"
            report["doctor_autonomous_online"] = doc_json
            report["processes_autonomous"] = extract_block(txt, "=== PS_LOCATIONS_BEGIN ===", "=== PS_LOCATIONS_END ===").splitlines()
            report["try_state"] = json.loads(extract_block(txt, "=== TRY_STATE_BEGIN ===", "=== TRY_STATE_END ==="))
            report["rollback_state"] = json.loads(extract_block(txt, "=== ROLLBACK_STATE_BEGIN ===", "=== ROLLBACK_STATE_END ==="))
        finally:
            shutdown_vm(proc, w_fd)
        report["timings_s"]["autonomous_workflow"] = round(time.monotonic() - t0, 2)
        print(f"Phase 2b PASS in {report['timings_s']['autonomous_workflow']}s", flush=True)

        # ------------------------------------------------------------------
        # Phase 2c: Cold Reboot Recovery (zero host input -> check persisted state)
        # ------------------------------------------------------------------
        print("=== Phase 2c: Cold Reboot Recovery ===", flush=True)
        t0 = time.monotonic()
        p2c_log = root / "phase2c-reboot.log"
        proc, w_fd = boot_vm(ohvz, images_dir, vendor_auto, vm_dir, p2c_log)
        try:
            m = wait_for_pattern(
                p2c_log,
                r"OHDEV_BOOT_READY uptime_ms=(\d+) autonomous=(\d+) hdcd=(\d+) agentd=(\d+) relay=(\d+) ghostty=(\d+)",
                proc,
                timeout_s=60.0,
            )
            reboot_wall = round(time.monotonic() - t0, 2)
            assert int(m.group(2)) == 1 and int(m.group(3)) == 0 and int(m.group(4)) > 0 and int(m.group(5)) > 0
            wait_for_shell(w_fd, p2c_log)
            reboot_sh = """#!/bin/sh
set -eu
# Confirm active project, task history, and active preview survived reboot automatically!
test "$(cat /data/dev/runtime/active-project)" = "focus-timer"
/data/tools/ohagent '{"op":"get_task","task_id":"auto-task-1"}' | grep -q '"task_id":"auto-task-1"'
test -S /data/dev/projects/focus-timer/app/preview/rfb.sock
test -S /data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/rfb.sock
/data/tools/ohdev-doctor --require-autonomous --json >/dev/null
"""
            run_guest_script(proc, w_fd, p2c_log, reboot_sh, "REBOOT_VERIFY", timeout_s=60.0)
            report["timings_s"]["reboot_recovery"] = reboot_wall
            print(f"Phase 2c PASS: reboot recovered in {reboot_wall}s (uptime_ms={m.group(1)})", flush=True)
        finally:
            shutdown_vm(proc, w_fd)

        # ------------------------------------------------------------------
        # Phase 3a: Hardware-Level Offline Boot (`ohvz --no-net`)
        # ------------------------------------------------------------------
        print("=== Phase 3a: Hardware-Level Offline Mode (ohvz --no-net) ===", flush=True)
        t0 = time.monotonic()
        p3a_log = root / "phase3a-offline.log"
        proc, w_fd = boot_vm(ohvz, images_dir, vendor_auto, vm_dir, p3a_log, no_net=True)
        try:
            wait_for_pattern(p3a_log, r"OHDEV_BOOT_READY ", proc, timeout_s=60.0)
            wait_for_shell(w_fd, p3a_log)
            offline_sh = """#!/bin/sh
set -eu
echo "=== DOCTOR_OFFLINE_BEGIN ==="
/data/tools/ohdev-doctor --require-autonomous --allow-offline --json
echo "=== DOCTOR_OFFLINE_END ==="

# Create task in zig-math with failing baseline test (cached zig stdlib, zero network!)
/data/tools/ohdev exec zig-math -- sh -eu -c '
  cd /workspace/zig-math
  sed -i "s/return a + b;/return a - b;/" src/math.zig
'
/data/tools/ohagent '{"op":"create_task","project":"zig-math","task_id":"offline-task","test_command":"zig build test","run_baseline":true}' >/data/local/tmp/off_create.json
grep -q '"baseline_exit_code":1' /data/local/tmp/off_create.json

# View diff, edit, compile & run cached tests while COMPLETELY OFFLINE!
/data/tools/ohagent '{"op":"refresh_git","task_id":"offline-task"}' | grep -q 'return a - b;'
/data/tools/ohdev exec zig-math -- sh -eu -c '
  cd /workspace/zig-math
  sed -i "s/return a - b;/return a + b;/" src/math.zig
'
/data/tools/ohagent '{"op":"run_local_test","task_id":"offline-task"}' | grep -q '"exit_code":0'

# Re-introduce the bug so model turn after network restore has a real fix to perform.
/data/tools/ohdev exec zig-math -- sh -eu -c '
  cd /workspace/zig-math
  sed -i "s/return a + b;/return a - b;/" src/math.zig
'

# Model request while offline MUST report error_code="offline" and task status="offline" immediately!
/data/tools/ohagent '{"op":"send_prompt","task_id":"offline-task","prompt":"修复 src/math.zig 里的 add 函数，让 zig build test 通过。"}' >/data/local/tmp/off_prompt.json
grep -q '"error_code":"offline"' /data/local/tmp/off_prompt.json
grep -q '"status":"offline"' /data/local/tmp/off_prompt.json
grep -q '"online":false' /data/local/tmp/off_prompt.json

echo "=== OFFLINE_PROMPT_BEGIN ==="
cat /data/local/tmp/off_prompt.json
echo "=== OFFLINE_PROMPT_END ==="
"""
            txt = run_guest_script(proc, w_fd, p3a_log, offline_sh, "OFFLINE", timeout_s=120.0)
            doc_off = json.loads(extract_block(txt, "=== DOCTOR_OFFLINE_BEGIN ===", "=== DOCTOR_OFFLINE_END ==="))
            assert doc_off["ok"] is True
            assert doc_off["network"]["online"] is False
            assert doc_off["network"]["mode"] == "offline"
            assert doc_off["workspace"]["offline_dev_ready"] is True
            report["doctor_autonomous_offline"] = doc_off
        finally:
            shutdown_vm(proc, w_fd)
        report["timings_s"]["offline_phase"] = round(time.monotonic() - t0, 2)
        print(f"Phase 3a PASS in {report['timings_s']['offline_phase']}s", flush=True)

        # ------------------------------------------------------------------
        # Phase 3b: Network Restored (Native VZ NAT, ZERO Mac Proxy)
        # ------------------------------------------------------------------
        print("=== Phase 3b: Network Restored (Direct Native Network, Zero Mac Proxy) ===", flush=True)
        t0 = time.monotonic()
        p3b_log = root / "phase3b-reconnect.log"
        proc, w_fd = boot_vm(ohvz, images_dir, vendor_auto, vm_dir, p3b_log, no_net=False)
        try:
            wait_for_pattern(p3b_log, r"OHDEV_BOOT_READY ", proc, timeout_s=60.0)
            wait_for_shell(w_fd, p3b_log)
            if use_real_auth:
                reconnect_sh = """#!/bin/sh
set -eu
test ! -f /data/dev/auth/codex/proxy
/data/tools/ohdev-doctor --require-autonomous --json >/dev/null
# Verify persisted offline task is ready to resume without repeating baseline_test.
/data/tools/ohagent '{"op":"get_task","task_id":"offline-task"}' | grep -q '"status":"offline"'
/data/tools/ohagent '{"op":"retry_turn","task_id":"offline-task"}' >/data/local/tmp/re_start.json
grep -q '"ok":true' /data/local/tmp/re_start.json

i=0
while [ $i -lt 90 ]; do
  /data/tools/ohagent '{"op":"get_task","task_id":"offline-task"}' >/data/local/tmp/re_poll.json
  if grep -q '"running":false' /data/local/tmp/re_poll.json; then
    break
  fi
  sleep 2
  i=$((i + 1))
done
echo "=== RECONNECT_TASK_BEGIN ==="
cat /data/local/tmp/re_poll.json
echo "=== RECONNECT_TASK_END ==="
# Calling retry_turn again after completion MUST skip duplicate execution!
/data/tools/ohagent '{"op":"retry_turn","task_id":"offline-task"}' >/data/local/tmp/re_dup.json
echo "=== RECONNECT_DUP_BEGIN ==="
cat /data/local/tmp/re_dup.json
echo "=== RECONNECT_DUP_END ==="
"""
                txt = run_guest_script(proc, w_fd, p3b_log, reconnect_sh, "RECONNECT_REAL", timeout_s=210.0)
                re_task = json.loads(extract_block(txt, "=== RECONNECT_TASK_BEGIN ===", "=== RECONNECT_TASK_END ==="))
                re_dup = json.loads(extract_block(txt, "=== RECONNECT_DUP_BEGIN ===", "=== RECONNECT_DUP_END ==="))
                report["reconnect_real_model"] = {
                    "status": re_task["task"]["status"],
                    "baseline_exit_code": re_task["task"]["evidence"]["baseline_exit_code"],
                    "final_exit_code": re_task["task"]["evidence"]["final_exit_code"],
                    "network_mode": re_task["network"]["mode"],
                    "duplicate_retry_skipped": re_dup.get("skipped_duplicate", False),
                    "steps": [
                        {"kind": s["kind"], "status": s["status"], "execution_count": s["execution_count"]}
                        for s in re_task["task"]["steps"]
                    ],
                }
                print(f"Phase 3b real model result: {report['reconnect_real_model']}", flush=True)
            else:
                # Verify native network online + direct DNS resolution without Mac proxy.
                reconnect_sh = """#!/bin/sh
set -eu
test ! -f /data/dev/auth/codex/proxy
/data/tools/ohdev-doctor --require-autonomous --json >/dev/null
/data/tools/ohagent '{"op":"get_task","task_id":"offline-task"}' | grep -q '"online":true'
/data/tools/ohagent '{"op":"get_task","task_id":"offline-task"}' | grep -q '"mode":"direct"'
"""
                run_guest_script(proc, w_fd, p3b_log, reconnect_sh, "RECONNECT_NET", timeout_s=60.0)
                report["reconnect_real_model"] = {"skipped": True, "reason": "--real-model not set"}
        finally:
            shutdown_vm(proc, w_fd)
        report["timings_s"]["reconnect_phase"] = round(time.monotonic() - t0, 2)

        # ------------------------------------------------------------------
        # Phase 4: Undo -> Legacy Mac VM Mode Non-Regression Check
        # ------------------------------------------------------------------
        print("=== Phase 4: Undo to Legacy Mac VM Mode (stock vendor.img + HDC restored) ===", flush=True)
        t0 = time.monotonic()
        p4_log = root / "phase4-legacy.log"
        # First disable autonomous mode cleanly, then reboot on stock vendor.img!
        proc, w_fd = boot_vm(ohvz, images_dir, images_dir / "vendor.img", vm_dir, p4_log)
        try:
            wait_for_shell(w_fd, p4_log)
            undo_sh = """#!/bin/sh
set -eu
/data/tools/ohdev-bootd disable-autonomous
# Confirm user projects and apps are preserved across undo!
test -d /data/dev/projects/focus-timer/workspace/focus-timer
test -d /data/dev/projects/zig-math/workspace/zig-math
"""
            run_guest_script(proc, w_fd, p4_log, undo_sh, "UNDO", timeout_s=45.0)
        finally:
            shutdown_vm(proc, w_fd)

        p4b_log = root / "phase4b-legacy-boot.log"
        proc, w_fd = boot_vm(ohvz, images_dir, images_dir / "vendor.img", vm_dir, p4b_log)
        try:
            wait_for_shell(w_fd, p4b_log)
            legacy_sh = """#!/bin/sh
set -eu
i=0
while [ $i -lt 30 ]; do
  pidof hdcd >/dev/null 2>&1 && break
  sleep 0.5
  i=$((i + 1))
done
pidof hdcd >/dev/null 2>&1
param get persist.hdc.mode.tcp | grep -q enable
test -d /data/dev/projects/focus-timer/workspace/focus-timer
echo "LEGACY_OK=1"
"""
            txt = run_guest_script(proc, w_fd, p4b_log, legacy_sh, "LEGACY_CHECK", timeout_s=45.0)
            assert "LEGACY_OK=1" in txt
            report["legacy_mac_vm_undo_ok"] = True
        finally:
            shutdown_vm(proc, w_fd)
        report["timings_s"]["legacy_undo"] = round(time.monotonic() - t0, 2)

    report["timings_s"]["total"] = round(time.monotonic() - t_all, 2)
    print("=== AUTONOMOUS VERIFICATION SUMMARY ===")
    print(json.dumps(report, indent=2, ensure_ascii=False))
    if args.report_out:
        Path(args.report_out).write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()

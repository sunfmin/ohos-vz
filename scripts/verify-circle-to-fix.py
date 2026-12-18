#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for circle-to-fix in-place trial.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest uiInput),
HTTPS proxy transport (hdc rport), and observation (snapshot_display / dumpLayout).
All project source, Git, Zig builds/tests, Codex execution, selection resolution,
and candidate trial/keep/rollback run inside the OpenHarmony guest (uid 50001..59999).
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import signal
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
    cands.append(find_main_repo() / "build/oniro/img/images")
    cands.append(REPO_ROOT / "build/oniro/img/images")
    cands.append(Path.home() / "Library/Application Support/com.sunfmin.openharmony")
    for d in cands:
        if (d / "Image").is_file() and (d / "userdata.img").is_file():
            return d
    raise SystemExit("Oniro ARM64 images not found; pass --images-dir")


def locate_hdc() -> str:
    for p in (
        Path.home() / "Library/Application Support/com.sunfmin.openharmony/hdc",
        REPO_ROOT / "build/sdk/toolchains/hdc",
        find_main_repo() / "build/sdk/toolchains/hdc",
    ):
        if p.is_file():
            return str(p)
    return "hdc"


def host_en0_ip() -> str:
    for iface in ("en0", "en1", "bridge100"):
        res = subprocess.run(["ipconfig", "getifaddr", iface], capture_output=True, text=True)
        if res.returncode == 0 and res.stdout.strip():
            return res.stdout.strip()
    return "127.0.0.1"


def port_open(host: str, port: int) -> bool:
    try:
        with socket.create_connection((host, port), timeout=1.0):
            return True
    except OSError:
        return False


def pad_to_512(path: Path) -> None:
    size = path.stat().st_size
    rem = size % 512
    if rem != 0:
        with path.open("ab") as f:
            f.write(b"\0" * (512 - rem))


def build_revtun(out_bin: Path) -> None:
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["zig", "cc", "-O2", "-s", "-target", "aarch64-linux-musl", "-static",
         str(REPO_ROOT / "tools/revtun.c"), "-o", str(out_bin)],
        check=True,
    )


def pack_setup_tar(dest: Path, items: list[tuple[Path, str]]) -> None:
    with tarfile.open(dest, "w", format=tarfile.PAX_FORMAT) as tf:
        for src, arcname in items:
            tf.add(src, arcname=arcname)
    pad_to_512(dest)


def parse_bounds(bounds_str: str) -> tuple[int, int, int, int] | None:
    m = re.match(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", bounds_str or "")
    if not m:
        return None
    return int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))


def find_node(tree: dict, *, node_id: str | None = None, text_eq: str | None = None,
              text_contains: str | None = None, node_type: str | None = None) -> dict | None:
    attrs = tree.get("attributes") or {}
    ok = True
    if node_id is not None and attrs.get("id") != node_id:
        ok = False
    if text_eq is not None and attrs.get("text") != text_eq:
        ok = False
    if text_contains is not None and text_contains not in (attrs.get("text") or ""):
        ok = False
    if node_type is not None and attrs.get("type") != node_type:
        ok = False
    if ok and (node_id or text_eq or text_contains or node_type):
        return tree
    for ch in tree.get("children") or []:
        found = find_node(ch, node_id=node_id, text_eq=text_eq,
                          text_contains=text_contains, node_type=node_type)
        if found is not None:
            return found
    return None


class IsolatedVM:
    def __init__(self, workdir: Path, images_dir: Path, hdc_bin: str,
                 hdc_port: int, revtun_port: int, extra_disks: list[Path]) -> None:
        self.workdir = workdir
        self.images_dir = images_dir
        self.hdc_bin = hdc_bin
        self.hdc_port = hdc_port
        self.revtun_port = revtun_port
        self.target = f"127.0.0.1:{hdc_port}"
        self.extra_disks = extra_disks
        self.vm_dir = workdir / "vm"
        self.vm_dir.mkdir(parents=True, exist_ok=True)
        self.revtun_proc: subprocess.Popen | None = None
        self.vm_proc: subprocess.Popen | None = None
        self.console_in_fd: int | None = None
        self.console_log = workdir / "console.log"
        self.revtun_log = workdir / "revtun.log"
        self.host_ip = host_en0_ip()

        for img in ("updater.img", "userdata.img"):
            dst = self.vm_dir / img
            subprocess.run(["cp", "-c", str(images_dir / img), str(dst)], check=True)
            pad_to_512(dst)
        # Ensure 8 GiB userdata so zig + codex + releases have ample headroom.
        ud = self.vm_dir / "userdata.img"
        want_bytes = 8 * 1024 * 1024 * 1024
        if ud.stat().st_size < want_bytes:
            with ud.open("r+b") as f:
                f.truncate(want_bytes)

    def _hdc_connected(self) -> bool:
        out = subprocess.run([self.hdc_bin, "list", "targets", "-v"],
                             capture_output=True, text=True).stdout
        return any(self.target in line and "Connected" in line for line in out.splitlines())

    def boot(self, width: int, height: int, attach_setup: bool = False) -> float:
        t0 = time.monotonic()
        self.stop()

        cmdline = (
            "ip=dhcp loglevel=4 console=hvc0 panic=5 init=init root=/dev/ram0 rw "
            "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000 "
            "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required "
            "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required "
            "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
        )
        cmd = [
            str(REPO_ROOT / ".build/release/ohvz"),
            "--kernel", str(self.images_dir / "Image"),
            "--initrd", str(self.images_dir / "ramdisk.img"),
            "--disk", str(self.vm_dir / "updater.img"),
            "--disk-ro", str(self.images_dir / "system.img"),
            "--disk-ro", str(self.images_dir / "vendor.img"),
            "--disk", str(self.vm_dir / "userdata.img"),
            "--cpus", "4",
            "--mem", "4096",
            "--display", f"{width}x{height}",
            "--cmdline", cmdline,
        ]
        if attach_setup:
            for d in self.extra_disks:
                cmd.extend(["--disk-ro", str(d)])

        r_fd, w_fd = os.pipe()
        clog = self.console_log.open("wb")
        self.vm_proc = subprocess.Popen(cmd, stdin=r_fd, stdout=clog, stderr=subprocess.STDOUT)
        os.close(r_fd)
        clog.close()
        self.console_in_fd = w_fd

        # Wait for guest shell + eth0 IP + hdcd port 55555 (0xD903).
        guest_ip = ""
        deadline = time.monotonic() + 90.0
        while time.monotonic() < deadline:
            os.write(self.console_in_fd, b"\nifconfig eth0 2>/dev/null; echo VM_NET_PROBE\n")
            time.sleep(1.5)
            txt = self.console_log.read_text(errors="ignore")
            matches = re.findall(r"inet addr:(192\.168\.\d+\.\d+)", txt)
            if matches:
                guest_ip = matches[-1]
                if port_open(guest_ip, 55555):
                    break
        if not guest_ip:
            raise RuntimeError(
                "VM eth0 IP did not appear in console:\n"
                + self.console_log.read_text(errors="ignore")[-1000:]
            )

        if port_open(guest_ip, 55555):
            self.target = f"{guest_ip}:55555"
        else:
            # Fallback to revtun if host cannot route directly to VZ NAT guest IP.
            rev_log = self.revtun_log.open("wb")
            self.revtun_proc = subprocess.Popen(
                ["python3", str(REPO_ROOT / "tools/revtun_host.py"),
                 str(self.hdc_port), str(self.revtun_port)],
                stdout=rev_log,
                stderr=subprocess.STDOUT,
            )
            rev_log.close()
            self.target = f"127.0.0.1:{self.hdc_port}"
            if attach_setup:
                setup_cmd = (
                    f"\nmkdir -p /data/local/tmp/setup /data/tools && tar -xf /dev/block/vde -C /data/local/tmp/setup && "
                    f"cp /data/local/tmp/setup/revtun /data/tools/revtun && chmod 755 /data/tools/revtun && "
                    f"(/data/tools/revtun {self.host_ip} {self.revtun_port} 55555 >/dev/null 2>&1 &)\n"
                )
            else:
                setup_cmd = f"\n(/data/tools/revtun {self.host_ip} {self.revtun_port} 55555 >/dev/null 2>&1 &)\n"
            os.write(self.console_in_fd, setup_cmd.encode())
            agent_deadline = time.monotonic() + 30.0
            while time.monotonic() < agent_deadline:
                if "agent connected" in self.revtun_log.read_text(errors="ignore"):
                    break
                time.sleep(0.5)

        # Connect HDC to the VM target.
        hdc_deadline = time.monotonic() + 45.0
        while time.monotonic() < hdc_deadline:
            subprocess.run([self.hdc_bin, "tconn", self.target],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if self._hdc_connected():
                break
            time.sleep(1.0)
        else:
            tlist = subprocess.run([self.hdc_bin, "list", "targets", "-v"], capture_output=True, text=True).stdout
            raise RuntimeError(f"hdc failed to connect to {self.target}\nTARGETS:\n{tlist}")

        # Wait for SceneBoard AND BundleManagerService readiness.
        ui_deadline = time.monotonic() + 75.0
        while time.monotonic() < ui_deadline:
            bm_out = self.shell("bm dump -a 2>/dev/null || true", check=False)
            if "com.ohos.sceneboard" in bm_out:
                time.sleep(2.0)
                break
            time.sleep(1.5)

        return round(time.monotonic() - t0, 2)

    def stop(self) -> None:
        if self.vm_proc is not None:
            if self.console_in_fd is not None:
                try:
                    os.write(self.console_in_fd, b"\nsync\n")
                    time.sleep(0.5)
                except OSError:
                    pass
                try:
                    os.close(self.console_in_fd)
                except OSError:
                    pass
                self.console_in_fd = None
            try:
                self.vm_proc.terminate()
                self.vm_proc.wait(timeout=8)
            except Exception:
                try:
                    self.vm_proc.kill()
                    self.vm_proc.wait(timeout=4)
                except Exception:
                    pass
            self.vm_proc = None
        if self.revtun_proc is not None:
            try:
                self.revtun_proc.terminate()
                self.revtun_proc.wait(timeout=4)
            except Exception:
                try:
                    self.revtun_proc.kill()
                except Exception:
                    pass
            self.revtun_proc = None
        subprocess.run([self.hdc_bin, "tconn", self.target, "-remove"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ensure_hdc(self) -> None:
        if self.vm_proc is not None and self.vm_proc.poll() is not None:
            clog = self.console_log.read_text(errors="ignore")[-1200:]
            raise RuntimeError(f"VM exited unexpectedly (rc={self.vm_proc.returncode}):\n{clog}")
        if self._hdc_connected():
            return
        for _ in range(15):
            subprocess.run([self.hdc_bin, "tconn", self.target],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if self._hdc_connected():
                return
            time.sleep(1.0)
        clog = self.console_log.read_text(errors="ignore")[-1200:]
        rlog = self.revtun_log.read_text(errors="ignore")[-600:]
        raise RuntimeError(f"hdc lost connection to {self.target}\nREVTUN:\n{rlog}\nCONSOLE:\n{clog}")

    def shell(self, cmd: str, check: bool = True, timeout: int = 180) -> str:
        wrapped = f"({cmd}); printf '\\n__OHRC=%d\\n' $?"
        last_raw = ""
        last_err = ""
        for attempt in range(3):
            res = subprocess.run(
                [self.hdc_bin, "-t", self.target, "shell", wrapped],
                capture_output=True,
                text=True,
                timeout=timeout,
            )
            raw = res.stdout.replace("\r\n", "\n")
            last_raw = raw
            last_err = res.stderr
            m = re.search(r"\n?__OHRC=(\d+)\s*$", raw)
            if m is None:
                if attempt < 2:
                    self.ensure_hdc()
                    time.sleep(0.5)
                    continue
                if check:
                    raise RuntimeError(
                        f"hdc shell lost device (hdc={res.returncode}): {cmd}\n"
                        f"STDOUT:\n{raw[-1000:]}\nSTDERR:\n{res.stderr[-500:]}"
                    )
                return raw
            guest_rc = int(m.group(1))
            clean = raw[:m.start()]
            if check and (res.returncode != 0 or guest_rc != 0):
                raise RuntimeError(
                    f"hdc shell failed (hdc={res.returncode}, guest={guest_rc}): {cmd}\n"
                    f"STDOUT:\n{clean[-1500:]}\nSTDERR:\n{res.stderr[-500:]}"
                )
            return clean
        raise RuntimeError(f"hdc shell retries exhausted: {cmd}\n{last_raw}\n{last_err}")

    def shell_json(self, cmd: str, timeout: int = 180) -> dict:
        out = self.shell(cmd, check=True, timeout=timeout)
        idx = out.find("{")
        if idx < 0:
            raise RuntimeError(f"Expected JSON from `{cmd}`, got: {out!r}")
        return json.loads(out[idx:])

    def send_file(self, local: Path, remote: str) -> None:
        subprocess.run([self.hdc_bin, "-t", self.target, "file", "send", str(local), remote],
                       check=True, stdout=subprocess.DEVNULL)

    def recv_file(self, remote: str, local: Path) -> None:
        local.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([self.hdc_bin, "-t", self.target, "file", "recv", remote, str(local)],
                       check=True, stdout=subprocess.DEVNULL)

    def rport(self, guest_port: int, host_port: int) -> None:
        subprocess.run(
            [self.hdc_bin, "-t", self.target, "rport", f"tcp:{guest_port}", f"tcp:{host_port}"],
            check=True,
            stdout=subprocess.DEVNULL,
        )

    def dump_layout(self) -> dict:
        out = self.shell("uitest dumpLayout -p /data/local/tmp/layout.json && cat /data/local/tmp/layout.json")
        idx = out.find("{")
        if idx < 0:
            raise RuntimeError(f"uitest dumpLayout returned no JSON: {out[:200]}")
        return json.loads(out[idx:])

    def click(self, x: int, y: int) -> None:
        self.shell(f"uitest uiInput click {x} {y}")

    def drag(self, x1: int, y1: int, x2: int, y2: int, speed: int = 600) -> None:
        self.shell(f"uitest uiInput drag {x1} {y1} {x2} {y2} {speed}")

    def input_text(self, x: int, y: int, text: str) -> None:
        # Quote safely for POSIX sh on guest.
        q = "'" + text.replace("'", "'\\''") + "'"
        self.shell(f"uitest uiInput inputText {x} {y} {q}")

    def click_node(self, *, node_id: str | None = None, text_eq: str | None = None,
                   retries: int = 12, delay: float = 0.6) -> tuple[int, int, dict]:
        for _ in range(retries):
            tree = self.dump_layout()
            n = find_node(tree, node_id=node_id, text_eq=text_eq)
            if n is not None:
                b = parse_bounds((n.get("attributes") or {}).get("bounds", ""))
                if b:
                    cx = (b[0] + b[2]) // 2
                    cy = (b[1] + b[3]) // 2
                    self.click(cx, cy)
                    return cx, cy, n
            time.sleep(delay)
        raise RuntimeError(f"UI node not found: id={node_id} text={text_eq}")

    def snapshot_png(self, out_png: Path) -> None:
        out_png.parent.mkdir(parents=True, exist_ok=True)
        remote_jpeg = "/data/local/tmp/snap.jpeg"
        local_jpeg = out_png.with_suffix(".jpeg")
        self.shell(f"rm -f {remote_jpeg} && snapshot_display -f {remote_jpeg}")
        self.recv_file(remote_jpeg, local_jpeg)
        subprocess.run(["sips", "-s", "format", "png", str(local_jpeg), "--out", str(out_png)],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        local_jpeg.unlink(missing_ok=True)


def circle_control_in_preview_ui(vm: IsolatedVM, control_id: str) -> dict:
    """Use ONLY device UI touches: tap '圈选修复', then drag across the live control."""
    # 1. Tap 圈选修复 button in Preview's top bar.
    vm.click_node(node_id="btn_select_fix")
    time.sleep(0.8)

    # 2. Observe live XComponent screen bounds via dumpLayout and live controls.json.
    tree = vm.dump_layout()
    overlay = find_node(tree, node_id="selection_overlay") or find_node(tree, node_id="preview")
    if overlay is None:
        raise RuntimeError("selection_overlay not visible after tapping btn_select_fix")
    ob = parse_bounds((overlay.get("attributes") or {}).get("bounds", ""))
    assert ob is not None
    ox1, oy1, ox2, oy2 = ob
    ow, oh = max(1, ox2 - ox1), max(1, oy2 - oy1)

    ctrl_json = vm.shell_json("cat /data/dev/projects/focus-timer/app/preview/controls.json")
    vw = max(1, int(ctrl_json["viewport"]["width"]))
    vh = max(1, int(ctrl_json["viewport"]["height"]))
    target = next((c for c in ctrl_json["controls"] if c["id"] == control_id), None)
    if target is None:
        raise RuntimeError(f"control {control_id} not in live controls.json")
    r = target["rect"]

    # Map control rectangle from RFB coordinates to physical screen coordinates inside the overlay.
    sx1 = ox1 + int(round((r["x"] - 8) * ow / vw))
    sy1 = oy1 + int(round((r["y"] - 8) * oh / vh))
    sx2 = ox1 + int(round((r["x"] + r["w"] + 8) * ow / vw))
    sy2 = oy1 + int(round((r["y"] + r["h"] + 8) * oh / vh))
    sx1 = max(ox1 + 4, min(ox2 - 4, sx1))
    sy1 = max(oy1 + 4, min(oy2 - 4, sy1))
    sx2 = max(ox1 + 4, min(ox2 - 4, sx2))
    sy2 = max(oy1 + 4, min(oy2 - 4, sy2))

    # 3. Drag across the button on touchscreen!
    vm.drag(sx1, sy1, sx2, sy2, speed=500)
    time.sleep(1.2)

    # 4. Verify the cancellable preview sheet opened and read its rendered summary text.
    tree2 = vm.dump_layout()
    summary_node = find_node(tree2, node_id="text_draft_summary")
    if summary_node is None:
        raise RuntimeError("Cancellable preview sheet did not open after drag")
    summary_text = (summary_node.get("attributes") or {}).get("text", "")
    return {
        "control_id": control_id,
        "overlay_bounds": [ox1, oy1, ox2, oy2],
        "drag_screen_coords": [sx1, sy1, sx2, sy2],
        "controls_viewport": [vw, vh],
        "orientation": ctrl_json["viewport"]["orientation"],
        "summary_text": summary_text,
    }


def launch_preview_and_wait(vm: IsolatedVM, theme: str = "light", timeout_s: float = 40.0) -> None:
    deadline = time.monotonic() + timeout_s
    attempt = 0
    last_aa = ""
    while time.monotonic() < deadline:
        if attempt % 4 == 0:
            last_aa = vm.shell(f"aa start -b com.sunfmin.preview -a EntryAbility --ps theme {theme}", check=False)
        attempt += 1
        time.sleep(1.5)
        try:
            tree = vm.dump_layout()
            if (find_node(tree, node_id="btn_select_fix") is not None
                    or find_node(tree, node_id="badge_release") is not None
                    or find_node(tree, node_id="btn_toggle_theme") is not None):
                time.sleep(1.0)
                return
        except Exception:
            pass
    diag_ps = vm.shell("ps -ef | grep -E 'preview|sceneboard|foundation' || true", check=False)
    diag_bm = vm.shell("bm dump -n com.sunfmin.preview | head -n 20 || true", check=False)
    diag_log = vm.shell("hilog -x 2>/dev/null | grep -iE 'preview|sunfmin|JsError|TypeError|crash' | tail -n 25 || true", check=False)
    raise RuntimeError(
        f"com.sunfmin.preview did not reach foreground within {timeout_s}s\n"
        f"AA_START:\n{last_aa}\nPS:\n{diag_ps}\nBM:\n{diag_bm}\nHILOG:\n{diag_log}"
    )


def wait_for_handoff_settlement(vm: IsolatedVM, timeout_s: float = 240.0) -> dict:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        st = vm.shell_json("/data/tools/ohagent '{\"op\":\"get_preview_status\"}'")
        if not st.get("running"):
            hh = ((st.get("task") or {}).get("active_handoff") or {})
            ts = hh.get("trial_status", "")
            if ts not in ("", "running", "building_candidate"):
                return st
        time.sleep(2.0)
    raise RuntimeError("Timed out waiting for AI handoff turn to settle")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="directory with Image, ramdisk.img, system.img, vendor.img, updater.img, userdata.img")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/circle-to-fix"),
                        help="directory for screenshots and report.json")
    parser.add_argument("--hdc-port", type=int, default=58565)
    parser.add_argument("--revtun-port", type=int, default=58615)
    parser.add_argument("--proxy-port", type=int, default=7890)
    parser.add_argument("--auth-file", default=str(Path.home() / ".codex/auth.json"))
    args = parser.parse_args()

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    images_dir = locate_images_dir(args.images_dir)
    hdc_bin = locate_hdc()
    auth_file = Path(args.auth_file)
    if not auth_file.is_file():
        raise SystemExit(f"Codex auth file missing at {auth_file}; cannot run real-model live acceptance")

    devspace_tar = MAC_DIR / ".build/devspace/devspace-standalone.tar"
    agent_tar = MAC_DIR / ".build/agent/agent-bundle.tar"
    preview_hap = MAC_DIR / "Guest/Preview/entry/build/default/outputs/default/entry-default-unsigned.hap"
    agent_hap = MAC_DIR / "Guest/AgentChat/entry/build/default/outputs/default/entry-default-unsigned.hap"
    for req_file in (devspace_tar, agent_tar, preview_hap, agent_hap, REPO_ROOT / ".build/release/ohvz"):
        if not req_file.is_file():
            raise SystemExit(f"Required artifact missing: {req_file}")

    report: dict = {
        "environment": "Apple Silicon Virtualization.framework isolated APFS clone (Oniro 7.0 ARM64 VM, NOT physical device)",
        "mac_role": "virtualization (ohvz), UI input injection (uitest uiInput), HTTPS proxy tunnel (hdc rport), and observation (snapshot_display / dumpLayout)",
        "guest_role": "all project Git, Zig compilation/tests, Codex execution, selection resolution, candidate trial/keep/rollback inside ohdev uid=50001..59999",
        "timings_sec": {},
        "rounds": {},
        "checks": {},
        "screenshots": [],
    }

    tmp_root = Path(tempfile.mkdtemp(prefix="ohos-vz-circle-"))
    vm: IsolatedVM | None = None
    try:
        t_total = time.monotonic()
        revtun_bin = tmp_root / "revtun"
        build_revtun(revtun_bin)
        setup_tar = tmp_root / "setup.tar"
        pack_setup_tar(setup_tar, [
            (revtun_bin, "revtun"),
            (preview_hap, "preview.hap"),
            (agent_hap, "agent.hap"),
        ])

        vm = IsolatedVM(tmp_root, images_dir, hdc_bin, args.hdc_port, args.revtun_port,
                        [setup_tar, devspace_tar, agent_tar])

        # ---- Phase 1: Boot Landscape VM & Install on-device runtimes/apps ----
        print("[1/9] Booting isolated landscape VM (1280x800)...", flush=True)
        report["timings_sec"]["boot_landscape_vm"] = vm.boot(1280, 800, attach_setup=True)

        t0 = time.monotonic()
        print("[2/9] Installing devspace, agent runtime, Preview & AgentChat HAPs inside guest...", flush=True)
        vm.shell(
            "mkdir -p /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag && "
            "tar -xf /dev/block/vde -C /data/local/tmp/setup && "
            "tar -xf /dev/block/vdf -C /data/local/tmp/ds && "
            "sh /data/local/tmp/ds/install.sh --no-enable && "
            "tar -xf /dev/block/vdg -C /data/local/tmp/ag && "
            "sh /data/local/tmp/ag/install.sh --no-start",
            timeout=240,
        )
        # Install HAPs and verify via `bm dump` (OpenHarmony `bm install` can exit 0 on transient BMS error).
        for bundle, hap in (("com.sunfmin.preview", "/data/local/tmp/setup/preview.hap"),
                            ("com.sunfmin.agent", "/data/local/tmp/setup/agent.hap")):
            for _ in range(12):
                out = vm.shell(f"bm install -r -p {hap}", check=False)
                dump = vm.shell(f"bm dump -n {bundle}", check=False)
                if bundle in dump and "EntryAbility" in dump:
                    break
                time.sleep(2.0)
            else:
                raise RuntimeError(f"Failed to install {bundle} from {hap}: {out}")
        vm.shell("rm -rf /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag")
        report["timings_sec"]["guest_install_all"] = round(time.monotonic() - t0, 2)

        # Initialize fresh focus-timer project copy, add pre-existing uncommitted user note, build & start stable!
        t0 = time.monotonic()
        print("[3/9] Initializing fresh focus-timer copy and building stable release inside ohdev...", flush=True)
        vm.shell(
            "/data/tools/ohapp init focus-timer && "
            "/data/tools/ohdev exec focus-timer -- sh -c 'printf \"user-uncommitted-edit-must-survive\\n\" > /workspace/focus-timer/USER_NOTE.txt' && "
            "/data/tools/ohapp build focus-timer && "
            "/data/tools/ohapp start focus-timer && "
            "/data/tools/ohapp action focus-timer start && "
            "/data/tools/ohagent-ctl start"
        )
        report["timings_sec"]["guest_init_build_start"] = round(time.monotonic() - t0, 2)

        # Provision temporary Codex auth inside guest (0600, never logged) + HTTPS proxy tunnel if needed.
        vm.send_file(auth_file, "/data/dev/auth/codex/auth.json")
        vm.shell("chmod 0600 /data/dev/auth/codex/auth.json")
        if port_open("127.0.0.1", args.proxy_port):
            vm.rport(17890, args.proxy_port)
            vm.shell("printf 'http://127.0.0.1:17890\\n' > /data/dev/auth/codex/proxy && chmod 0600 /data/dev/auth/codex/proxy")

        # Launch Preview app (light theme first) and wait for foreground + RFB connection.
        launch_preview_and_wait(vm, "light")

        stable_before = vm.shell_json("/data/tools/ohapp status focus-timer")
        timer_before = vm.shell_json("cat /data/dev/projects/focus-timer/app/state/state.json")
        report["checks"]["initial_stable_release"] = stable_before["stable"]
        report["checks"]["initial_timer_status"] = timer_before.get("status")
        assert timer_before.get("status") == "running", f"Expected running timer, got {timer_before}"

        # Capture before screenshot (landscape light).
        p = out_dir / "before-running-landscape-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)

        # ---- Phase 2: Landscape Selection + CANCEL check (MUST NOT invoke model!) ----
        print("[4/9] Testing landscape selection preview and Cancel (must NOT call model)...", flush=True)
        cancel_sel = circle_control_in_preview_ui(vm, "primary_action")
        assert "primary_action" in cancel_sel["summary_text"], f"Unexpected selection summary: {cancel_sel}"

        # Capture cancellable selection preview screenshot (landscape light & dark).
        p = out_dir / "selection-preview-landscape-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)

        # Toggle theme to dark via UI button + sync focus-timer dark theme to capture dark selection preview!
        vm.click_node(node_id="btn_toggle_theme")
        vm.shell("/data/tools/ohapp action focus-timer theme:dark")
        time.sleep(1.0)
        p = out_dir / "selection-preview-landscape-dark.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)
        vm.click_node(node_id="btn_toggle_theme")
        vm.shell("/data/tools/ohapp action focus-timer theme:light")
        time.sleep(1.0)

        # Tap 取消 -> verify ZERO model calls / ZERO tasks created!
        vm.click_node(node_id="btn_cancel_draft")
        time.sleep(0.8)
        after_cancel = vm.shell_json("/data/tools/ohagent '{\"op\":\"get_preview_status\"}'")
        assert after_cancel.get("cancelled_selections", 0) >= 1
        assert after_cancel.get("task_id", "") == "", f"Cancel must not create/run model task: {after_cancel}"
        report["checks"]["landscape_cancel_selection"] = {
            "matched_control": "primary_action",
            "summary": cancel_sel["summary_text"],
            "cancelled_selections": after_cancel["cancelled_selections"],
            "model_invoked": False,
        }

        # ---- Phase 3: Round 1 Real UI Circle-to-Fix -> In-Place Trial -> KEEP ----
        print("[5/9] Running Round 1 via device UI with real Codex: '把这个按钮移到左边，计时别停'...", flush=True)
        t_r1 = time.monotonic()
        r1_sel = circle_control_in_preview_ui(vm, "primary_action")

        # Type the real Chinese instruction into Preview's TextInput via uitest uiInput!
        tree = vm.dump_layout()
        inp = find_node(tree, node_id="input_instruction")
        assert inp is not None, "input_instruction not found"
        ib = parse_bounds((inp.get("attributes") or {}).get("bounds", ""))
        assert ib is not None
        ix, iy = (ib[0] + ib[2]) // 2, (ib[1] + ib[3]) // 2
        instr1 = "把这个按钮移到左边，计时别停"
        vm.input_text(ix, iy, instr1)
        time.sleep(0.8)
        # Verify TextInput actually received the Chinese instruction!
        tree_chk = vm.dump_layout()
        inp_chk = find_node(tree_chk, node_id="input_instruction")
        got_text = ((inp_chk or {}).get("attributes") or {}).get("text", "")
        print(f"    TextInput received: {got_text!r}", flush=True)
        assert "移到左边" in got_text, f"TextInput did not receive Chinese text cleanly: {got_text!r}"

        # Tap 确认发送给 AI 修复!
        vm.click_node(node_id="btn_confirm_fix")
        r1_state = wait_for_handoff_settlement(vm, timeout_s=240.0)
        r1_elapsed = round(time.monotonic() - t_r1, 2)
        report["timings_sec"]["round1_real_codex_and_candidate_try"] = r1_elapsed

        hh1 = r1_state["task"]["active_handoff"]
        cur1 = r1_state["current"]
        print(f"    Round 1 settled in {r1_elapsed}s: trial_status={hh1['trial_status']} candidate={cur1['candidate']}", flush=True)
        assert hh1["trial_status"] == "candidate_ready", f"Round 1 failed: {json.dumps(hh1, ensure_ascii=False)}"
        assert cur1["active"] == "candidate" and cur1["candidate"] != cur1["stable"]

        # Verify timer is STILL RUNNING in candidate trial without stopping!
        time.sleep(2.5)
        timer_trial1 = vm.shell_json("cat /data/dev/projects/focus-timer/app/state/state.json")
        ctrl_trial1 = vm.shell_json("cat /data/dev/projects/focus-timer/app/preview/controls.json")
        diff1 = vm.shell("/data/tools/ohdev exec focus-timer -- git -C /workspace/focus-timer diff")
        assert timer_trial1.get("status") == "running", f"Timer stopped during trial: {timer_trial1}"
        assert ctrl_trial1.get("primary_align") == "left", f"Expected primary_align=left in candidate, got {ctrl_trial1}"

        # Expand code diff drawer in Preview UI and capture candidate trial screenshot!
        vm.click_node(node_id="btn_toggle_diff")
        time.sleep(0.8)
        p = out_dir / "candidate-trial-landscape-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)

        # Tap 保留 (KEEP) directly in Preview UI!
        t_keep = time.monotonic()
        vm.click_node(node_id="btn_keep_candidate")
        time.sleep(2.5)
        report["timings_sec"]["round1_keep_in_place"] = round(time.monotonic() - t_keep, 2)

        after_keep = vm.shell_json("/data/tools/ohapp status focus-timer")
        timer_after_keep = vm.shell_json("cat /data/dev/projects/focus-timer/app/state/state.json")
        assert after_keep["active"] == "stable" and after_keep["stable"] == cur1["candidate"]
        assert timer_after_keep.get("status") == "running"

        p = out_dir / "kept-landscape-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)

        report["rounds"]["round1_keep"] = {
            "selection": r1_sel,
            "instruction": instr1,
            "base_release": hh1["base_release"],
            "candidate_release": cur1["candidate"],
            "kept_stable_release": after_keep["stable"],
            "test_exit_code": hh1["test_exit_code"],
            "primary_align_after": ctrl_trial1.get("primary_align"),
            "timer_status_during_trial": timer_trial1.get("status"),
            "timer_status_after_keep": timer_after_keep.get("status"),
            "diff": diff1,
            "elapsed_sec": r1_elapsed,
        }

        # Also open AgentChat via Preview's 对话 button to capture synchronized chat evidence screenshot!
        vm.click_node(node_id="btn_open_chat")
        time.sleep(2.5)
        p = out_dir / "agent-chat-handoff-landscape-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)
        launch_preview_and_wait(vm, "light")

        # ---- Phase 4: Round 2 Different Instruction via UI -> Trial -> ROLLBACK ----
        print("[6/9] Running Round 2 with different instruction and rolling back via device UI...", flush=True)
        t_r2 = time.monotonic()
        r2_sel = circle_control_in_preview_ui(vm, "reset_action")
        tree = vm.dump_layout()
        inp = find_node(tree, node_id="input_instruction")
        assert inp is not None
        ib = parse_bounds((inp.get("attributes") or {}).get("bounds", ""))
        assert ib is not None
        instr2 = "把重置按钮文字改成 CLEAR，计时别停"
        vm.input_text((ib[0] + ib[2]) // 2, (ib[1] + ib[3]) // 2, instr2)
        time.sleep(0.8)
        vm.click_node(node_id="btn_confirm_fix")
        r2_state = wait_for_handoff_settlement(vm, timeout_s=240.0)
        r2_elapsed = round(time.monotonic() - t_r2, 2)
        report["timings_sec"]["round2_real_codex_and_candidate_try"] = r2_elapsed

        hh2 = r2_state["task"]["active_handoff"]
        cur2 = r2_state["current"]
        print(f"    Round 2 settled in {r2_elapsed}s: trial_status={hh2['trial_status']} candidate={cur2['candidate']}", flush=True)
        assert hh2["trial_status"] == "candidate_ready", f"Round 2 failed: {json.dumps(hh2, ensure_ascii=False)}"
        diff2 = vm.shell("/data/tools/ohdev exec focus-timer -- git -C /workspace/focus-timer diff")
        ctrl_trial2 = vm.shell_json("cat /data/dev/projects/focus-timer/app/preview/controls.json")

        # Tap 撤回 (ROLLBACK) directly in Preview UI!
        t_rb = time.monotonic()
        vm.click_node(node_id="btn_rollback_candidate")
        time.sleep(2.5)
        report["timings_sec"]["round2_rollback_in_place"] = round(time.monotonic() - t_rb, 2)

        after_rb = vm.shell_json("/data/tools/ohapp status focus-timer")
        timer_after_rb = vm.shell_json("cat /data/dev/projects/focus-timer/app/state/state.json")
        user_note = vm.shell("cat /data/dev/projects/focus-timer/workspace/focus-timer/USER_NOTE.txt").strip()
        ui_after_rb = vm.shell("cat /data/dev/projects/focus-timer/workspace/focus-timer/src/ui.zig")
        assert after_rb["active"] == "stable" and after_rb["stable"] == after_keep["stable"]
        assert timer_after_rb.get("status") == "running"
        assert user_note == "user-uncommitted-edit-must-survive"
        assert "PRIMARY_BUTTON_ALIGN: ButtonAlign = .left;" in ui_after_rb
        assert 'RESET_LABEL: []const u8 = "RESET";' in ui_after_rb

        report["rounds"]["round2_rollback"] = {
            "selection": r2_sel,
            "instruction": instr2,
            "candidate_release": cur2["candidate"],
            "restored_stable_release": after_rb["stable"],
            "candidate_reset_label": next((c["label"] for c in ctrl_trial2["controls"] if c["id"] == "reset_action"), ""),
            "kept_round1_edit_intact": True,
            "user_uncommitted_note_intact": True,
            "timer_status_after_rollback": timer_after_rb.get("status"),
            "diff_during_trial": diff2,
            "elapsed_sec": r2_elapsed,
        }

        # ---- Phase 5: On-Device Failure Matrix (Stale Version, Test Failure, Disconnect, Interrupted Trial) ----
        print("[7/9] Verifying on-device failure matrix (stale version, test failure, disconnect, interrupted trial)...", flush=True)
        stable_guard = after_rb["stable"]

        # 5a. Stale version protection: prepare draft, mutate scene.json active_release, submit -> stale_version!
        prep_stale = vm.shell_json(
            "/data/tools/ohagent '{\"op\":\"prepare_selection\",\"x\":500,\"y\":280,\"w\":220,\"h\":60,\"viewport_w\":960,\"viewport_h\":540}'"
        )
        stale_draft_id = prep_stale["draft"]["draft_id"]
        vm.shell("cp /data/dev/projects/focus-timer/app/scene.json /data/local/tmp/scene.bak && "
                 "sed -i 's/\"active_release\": \"[^\"]*\"/\"active_release\": \"rel-9999-stale0000000\"/' /data/dev/projects/focus-timer/app/scene.json")
        stale_resp = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"submit_selection_fix\",\"draft_id\":\"{stale_draft_id}\",\"instruction\":\"过期测试\"}}'"
        )
        vm.shell("mv /data/local/tmp/scene.bak /data/dev/projects/focus-timer/app/scene.json")
        assert not stale_resp.get("ok") and stale_resp.get("error_code") == "stale_version", f"Expected stale_version: {stale_resp}"
        assert vm.shell_json("/data/tools/ohapp status focus-timer")["stable"] == stable_guard

        # Capture dark failure state in landscape Preview UI!
        vm.shell("/data/tools/ohapp action focus-timer theme:dark")
        launch_preview_and_wait(vm, "dark")
        p = out_dir / "failure-stale-landscape-dark.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)
        vm.shell("/data/tools/ohapp action focus-timer theme:light")

        # 5b. Test failure protection: add a real failing Zig unit test and verify ohapp try fails without replacing stable!
        vm.shell(
            "cp /data/dev/projects/focus-timer/workspace/focus-timer/src/ui.zig /data/local/tmp/ui.zig.bak && "
            "printf '\\ntest \"test failure guard\" { return error.TestFailureGuard; }\\n' >> /data/dev/projects/focus-timer/workspace/focus-timer/src/ui.zig"
        )
        fail_try_out = vm.shell("/data/tools/ohapp try focus-timer; echo TRY_RC=$?", check=False)
        assert "TRY_RC=0" not in fail_try_out
        assert vm.shell_json("/data/tools/ohapp status focus-timer")["stable"] == stable_guard
        assert vm.shell_json("/data/tools/ohapp status focus-timer")["active"] == "stable"
        vm.shell("cp /data/local/tmp/ui.zig.bak /data/dev/projects/focus-timer/workspace/focus-timer/src/ui.zig && rm -f /data/local/tmp/ui.zig.bak && rm -f /data/dev/projects/focus-timer/app/preview/build-error.txt")

        # 5c. Real network disconnect protection: point proxy to closed local port -> real Codex fails disconnected -> stable untouched!
        vm.shell("cp /data/dev/auth/codex/proxy /data/local/tmp/proxy.bak 2>/dev/null || true; printf 'http://127.0.0.1:19999\\n' > /data/dev/auth/codex/proxy")
        prep_disc = vm.shell_json(
            "/data/tools/ohagent '{\"op\":\"prepare_selection\",\"x\":500,\"y\":280,\"w\":220,\"h\":60,\"viewport_w\":960,\"viewport_h\":540}'"
        )
        disc_draft = prep_disc["draft"]["draft_id"]
        vm.shell(f"/data/tools/ohagent '{{\"op\":\"submit_selection_fix\",\"draft_id\":\"{disc_draft}\",\"instruction\":\"断网测试\",\"idempotency_key\":\"disc-check-1\"}}'")
        disc_state = wait_for_handoff_settlement(vm, timeout_s=60.0)
        disc_status = disc_state["task"]["active_handoff"]["trial_status"]
        assert disc_status in ("disconnected", "failed"), f"Expected disconnected/failed, got {disc_status}"
        assert vm.shell_json("/data/tools/ohapp status focus-timer")["stable"] == stable_guard
        vm.shell("if [ -f /data/local/tmp/proxy.bak ]; then mv /data/local/tmp/proxy.bak /data/dev/auth/codex/proxy; else rm -f /data/dev/auth/codex/proxy; fi")

        # 5d. Interrupted trial simulation: start a tx.state mid-try, reboot into PORTRAIT (800x1280) to test BOTH recovery AND portrait selection!
        vm.shell(
            f"/data/dev/runtime/bin/ohapp-ctl tx-begin /data/dev/projects/focus-timer/app try switching rel-0099-interrupted staging-999"
        )
        report["checks"]["failure_matrix"] = {
            "stale_version_rejected": True,
            "test_failure_kept_stable": True,
            "network_disconnect_status": disc_status,
            "stable_release_unchanged": stable_guard,
        }

        # ---- Phase 6: Reboot SAME VM clone into Portrait (800x1280) ----
        print("[8/9] Rebooting VM into portrait (800x1280) to verify interrupted-trial recovery + portrait same-control selection...", flush=True)
        report["timings_sec"]["reboot_portrait_vm"] = vm.boot(800, 1280, attach_setup=False)

        # Restart ohagentd + run recover_preview + start focus-timer!
        vm.shell("/data/tools/ohagent-ctl start")
        rec_resp = vm.shell_json("/data/tools/ohagent '{\"op\":\"recover_preview\",\"abort_trial\":true}'")
        assert rec_resp.get("ok") and not rec_resp.get("replayed_modifications")
        assert rec_resp["current"]["active"] == "stable" and rec_resp["current"]["stable"] == stable_guard
        vm.shell("/data/tools/ohapp start focus-timer")
        launch_preview_and_wait(vm, "light")

        # Capture failure/recovery state in portrait light first!
        p = out_dir / "failure-recovered-portrait-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)

        # Circle primary_action in PORTRAIT via device UI -> MUST resolve to the exact same primary_action control!
        portrait_sel = circle_control_in_preview_ui(vm, "primary_action")
        assert "primary_action" in portrait_sel["summary_text"], f"Portrait selection mismatch: {portrait_sel}"
        assert portrait_sel["orientation"] == "portrait"
        p = out_dir / "selection-preview-portrait-light.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)

        # Dark theme portrait selection preview!
        vm.click_node(node_id="btn_toggle_theme")
        vm.shell("/data/tools/ohapp action focus-timer theme:dark")
        time.sleep(1.0)
        p = out_dir / "selection-preview-portrait-dark.png"
        vm.snapshot_png(p)
        report["screenshots"].append(p.name)
        vm.click_node(node_id="btn_cancel_draft")
        vm.shell("/data/tools/ohapp action focus-timer theme:light")
        time.sleep(0.8)

        report["checks"]["portrait_same_control"] = {
            "orientation": portrait_sel["orientation"],
            "summary": portrait_sel["summary_text"],
            "matches_landscape_control": True,
        }
        report["checks"]["interrupted_trial_recovery"] = {
            "recovery": rec_resp.get("recovery"),
            "stable_preserved": rec_resp["current"]["stable"] == stable_guard,
            "replayed_modifications": rec_resp.get("replayed_modifications"),
        }

        # ---- Phase 7: Verify Undo path (disable selection handoff, keep chat & ohapp) + Revoke temporary auth ----
        print("[9/9] Verifying Undo path (disable selection handoff) and revoking temporary auth...", flush=True)
        vm.shell("/data/tools/ohagent-ctl disable-handoff")
        dis_prep = vm.shell_json(
            "/data/tools/ohagent '{\"op\":\"prepare_selection\",\"x\":200,\"y\":450,\"w\":150,\"h\":60,\"viewport_w\":540,\"viewport_h\":960}'"
        )
        assert not dis_prep.get("ok") and dis_prep.get("error_code") == "handoff_disabled"
        ov_still_ok = vm.shell_json("/data/tools/ohagent '{\"op\":\"get_overview\"}'")
        assert ov_still_ok.get("ok")
        vm.shell("/data/tools/ohagent-ctl enable-handoff")

        # Revoke temporary credentials and verify no secrets persisted in /data/dev/agent!
        vm.shell("/data/tools/ohagent-ctl revoke-auth")
        secret_scan = vm.shell("grep -rnE 'sk-proj-|eyJhbGciOi' /data/dev/agent/ 2>/dev/null || echo NO_SECRETS_FOUND")
        assert "NO_SECRETS_FOUND" in secret_scan
        report["checks"]["undo_disable_handoff_ok"] = True
        report["checks"]["secret_scan"] = "NO_SECRETS_FOUND"
        report["timings_sec"]["total_e2e_sec"] = round(time.monotonic() - t_total, 2)

        # Emit Lightbox manifest declaring every rendered screenshot's screen, state, and variants.
        manifest_images = {
            "before-running-landscape-light.png": {
                "screen": "circle-to-fix", "state": "running",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "selection-preview-landscape-light.png": {
                "screen": "circle-to-fix", "state": "selection-preview",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "selection-preview-landscape-dark.png": {
                "screen": "circle-to-fix", "state": "selection-preview",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "selection-preview-portrait-light.png": {
                "screen": "circle-to-fix", "state": "selection-preview",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "selection-preview-portrait-dark.png": {
                "screen": "circle-to-fix", "state": "selection-preview",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "candidate-trial-landscape-light.png": {
                "screen": "circle-to-fix", "state": "candidate-trial",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "kept-landscape-light.png": {
                "screen": "circle-to-fix", "state": "kept",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "agent-chat-handoff-landscape-light.png": {
                "screen": "circle-to-fix", "state": "chat-evidence",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "failure-stale-landscape-dark.png": {
                "screen": "circle-to-fix", "state": "failure-stale-version",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "failure-recovered-portrait-light.png": {
                "screen": "circle-to-fix", "state": "failure-disconnected-recovered",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
        }
        manifest = {
            "kind": "lightbox.manifest",
            "version": 1,
            "images": {k: v for k, v in manifest_images.items() if (out_dir / k).is_file()},
        }
        (out_dir / "lightbox.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

        (out_dir / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"SUCCESS: All live VM circle-to-fix acceptance checks passed in {report['timings_sec']['total_e2e_sec']}s!", flush=True)
        print(f"Report saved to {out_dir / 'report.json'}", flush=True)
    finally:
        if vm is not None:
            try:
                vm.shell("/data/tools/ohagent-ctl revoke-auth >/dev/null 2>&1 || true", check=False, timeout=10)
            except Exception:
                pass
            vm.stop()
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    main()

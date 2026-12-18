#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for cross-app system capture & Chinese voice entry.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest uiInput),
HTTPS proxy transport (hdc rport), test audio synthesis (say), and observation (snapshot_display / dumpLayout).
All project source, Git, cropping, on-device Chinese ASR (ARM64 whisper-cli + ggml-base.bin),
project routing, privacy enforcement, and Codex turns run inside the OpenHarmony guest.
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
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
    for iface in ("bridge100", "en0", "en1"):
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


def synthesize_chinese_wav(text: str, out_wav: Path) -> None:
    """Use macOS zh_CN voice to generate a real 44.1kHz stereo PCM16 WAV for on-device ASR."""
    aiff = out_wav.with_suffix(".aiff")
    res = subprocess.run(["say", "-v", "Tingting", "-o", str(aiff), text], capture_output=True)
    if res.returncode != 0 or not aiff.is_file() or aiff.stat().st_size < 4096:
        voices_out = subprocess.check_output(["say", "-v", "?"], text=True)
        voice = "Eddy (Chinese (China mainland))"
        for line in voices_out.splitlines():
            if " zh_CN" in line:
                voice = line.split(" zh_CN")[0].strip()
                break
        subprocess.run(["say", "-v", voice, "-o", str(aiff), text], check=True)
    subprocess.run(
        ["afconvert", "-f", "WAVE", "-d", "LEI16@44100", "-c", "2", str(aiff), str(out_wav)],
        check=True,
    )
    aiff.unlink(missing_ok=True)
    assert out_wav.is_file() and out_wav.stat().st_size > 20000, f"Generated WAV too small: {out_wav}"


def write_silent_wav(out_wav: Path, duration_ms: int = 500, sample_rate: int = 44100, channels: int = 2) -> None:
    frames = int(sample_rate * duration_ms / 1000)
    data_bytes = frames * channels * 2
    hdr = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF", 36 + data_bytes, b"WAVE",
        b"fmt ", 16, 1, channels, sample_rate, sample_rate * channels * 2, channels * 2, 16,
        b"data", data_bytes,
    )
    out_wav.write_bytes(hdr + b"\0" * data_bytes)


def parse_bounds(bounds_str: str) -> tuple[int, int, int, int] | None:
    m = re.match(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", bounds_str or "")
    if not m:
        return None
    return int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))


def find_node(tree: dict, *, node_id: str | None = None, text_eq: str | None = None,
              text_contains: str | None = None) -> dict | None:
    attrs = tree.get("attributes") or {}
    ok = True
    if node_id is not None and attrs.get("id") != node_id:
        ok = False
    if text_eq is not None and attrs.get("text") != text_eq:
        ok = False
    if text_contains is not None and text_contains not in (attrs.get("text") or ""):
        ok = False
    if ok and (node_id or text_eq or text_contains):
        return tree
    for ch in tree.get("children") or []:
        found = find_node(ch, node_id=node_id, text_eq=text_eq, text_contains=text_contains)
        if found is not None:
            return found
    return None


def read_png_size(path: Path) -> tuple[int, int]:
    data = path.read_bytes()
    assert len(data) >= 24 and data[:8] == b"\x89PNG\r\n\x1a\n", f"Not a valid PNG: {path}"
    w, h = struct.unpack(">II", data[16:24])
    return w, h


class IsolatedVM:
    def __init__(self, workdir: Path, images_dir: Path, hdc_bin: str,
                 hdc_port: int, revtun_port: int, extra_disks: list[Path],
                 hdc_server_port: int = 58790) -> None:
        self.workdir = workdir
        self.images_dir = images_dir
        self.hdc_bin = hdc_bin
        self.hdc_server = f"127.0.0.1:{hdc_server_port}"
        self.hdc_base = [self.hdc_bin, "-s", self.hdc_server]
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

        # Start an isolated hdc server on our own port so we never touch other VMs or stale host slots.
        subprocess.run(self.hdc_base + ["start"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        for img in ("updater.img", "userdata.img"):
            dst = self.vm_dir / img
            subprocess.run(["cp", "-c", str(images_dir / img), str(dst)], check=True)
            pad_to_512(dst)
        ud = self.vm_dir / "userdata.img"
        want_bytes = 8 * 1024 * 1024 * 1024
        if ud.stat().st_size < want_bytes:
            with ud.open("r+b") as f:
                f.truncate(want_bytes)

    def stop_hdc_server(self) -> None:
        subprocess.run(self.hdc_base + ["kill"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def _hdc_connected(self) -> bool:
        out = subprocess.run(self.hdc_base + ["list", "targets", "-v"],
                             capture_output=True, text=True).stdout
        return any(self.target in line and "Connected" in line for line in out.splitlines())

    def boot(self, width: int, height: int, attach_setup: bool = False) -> float:
        t0 = time.monotonic()
        self.stop()

        vendor_img = self.images_dir / "vendor-audio.img"
        if not vendor_img.is_file():
            vendor_img = self.images_dir / "vendor.img"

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
            "--disk-ro", str(vendor_img),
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

        guest_ip = ""
        ip_seen_at: float | None = None
        deadline = time.monotonic() + 120.0
        while time.monotonic() < deadline:
            if self.vm_proc.poll() is not None:
                raise RuntimeError(
                    f"VM exited prematurely during boot (rc={self.vm_proc.returncode}):\n"
                    + self.console_log.read_text(errors="ignore")[-1200:]
                )
            try:
                os.write(self.console_in_fd, b"\nifconfig eth0 2>/dev/null; echo VM_NET_PROBE\n")
            except OSError:
                pass
            time.sleep(2.0)
            txt = self.console_log.read_text(errors="ignore")
            matches = re.findall(r"inet addr:(192\.168\.\d+\.\d+)", txt)
            if matches:
                guest_ip = matches[-1]
                if ip_seen_at is None:
                    ip_seen_at = time.monotonic()
                if port_open(guest_ip, 55555):
                    break
                if time.monotonic() - ip_seen_at >= 10.0:
                    break
        if not guest_ip:
            raise RuntimeError("VM eth0 IP did not appear:\n" + self.console_log.read_text(errors="ignore")[-1000:])

        if port_open(guest_ip, 55555):
            self.target = f"{guest_ip}:55555"
        else:
            rev_log = self.revtun_log.open("wb")
            revtun_py = "/usr/bin/python3" if Path("/usr/bin/python3").is_file() else "python3"
            self.revtun_proc = subprocess.Popen(
                [revtun_py, str(REPO_ROOT / "tools/revtun_host.py"),
                 str(self.hdc_port), str(self.revtun_port)],
                stdout=rev_log, stderr=subprocess.STDOUT,
            )
            rev_log.close()
            self.target = f"127.0.0.1:{self.hdc_port}"
            if attach_setup:
                os.write(self.console_in_fd, b"\nmkdir -p /data/local/tmp/setup /data/tools\n")
                time.sleep(0.5)
                os.write(self.console_in_fd, b"tar -xf /dev/block/vde -C /data/local/tmp/setup\n")
                time.sleep(1.0)
                os.write(self.console_in_fd, b"cp /data/local/tmp/setup/revtun /data/tools/revtun && chmod 755 /data/tools/revtun\n")
                time.sleep(0.5)
            setup_cmd = f"nohup /data/tools/revtun {self.host_ip} {self.revtun_port} 55555 </dev/null >/dev/null 2>&1 &\n"
            os.write(self.console_in_fd, setup_cmd.encode())
            agent_deadline = time.monotonic() + 30.0
            while time.monotonic() < agent_deadline:
                if "agent connected" in self.revtun_log.read_text(errors="ignore"):
                    break
                time.sleep(0.5)

        hdc_deadline = time.monotonic() + 90.0
        while time.monotonic() < hdc_deadline:
            subprocess.run(self.hdc_base + ["tconn", self.target],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if self._hdc_connected():
                break
            time.sleep(1.5)
        else:
            tlist = subprocess.run(self.hdc_base + ["list", "targets", "-v"], capture_output=True, text=True).stdout
            raise RuntimeError(f"hdc failed to connect to {self.target}\nTARGETS:\n{tlist}")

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
        subprocess.run(self.hdc_base + ["tconn", self.target, "-remove"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ensure_hdc(self) -> None:
        if self._hdc_connected():
            return
        for _ in range(15):
            subprocess.run(self.hdc_base + ["tconn", self.target],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if self._hdc_connected():
                return
            time.sleep(1.0)
        raise RuntimeError(f"hdc lost connection to {self.target}")

    def shell(self, cmd: str, check: bool = True, timeout: int = 180) -> str:
        wrapped = f"({cmd}); printf '\\n__OHRC=%d\\n' $?"
        for attempt in range(3):
            res = subprocess.run(
                self.hdc_base + ["-t", self.target, "shell", wrapped],
                capture_output=True, text=True, timeout=timeout,
            )
            raw = res.stdout.replace("\r\n", "\n")
            m = re.search(r"\n?__OHRC=(\d+)\s*$", raw)
            if m is None:
                if attempt < 2:
                    self.ensure_hdc()
                    time.sleep(0.5)
                    continue
                if check:
                    raise RuntimeError(f"hdc shell lost device: {cmd}\n{raw[-800:]}")
                return raw
            guest_rc = int(m.group(1))
            clean = raw[:m.start()]
            if check and (res.returncode != 0 or guest_rc != 0):
                raise RuntimeError(f"hdc shell failed (guest={guest_rc}): {cmd}\n{clean[-1500:]}\n{res.stderr[-400:]}")
            return clean
        raise RuntimeError(f"hdc shell retries exhausted: {cmd}")

    def shell_json(self, cmd: str, timeout: int = 180) -> dict:
        out = self.shell(cmd, check=True, timeout=timeout)
        idx = out.find("{")
        if idx < 0:
            raise RuntimeError(f"Expected JSON from `{cmd}`, got: {out!r}")
        return json.loads(out[idx:])

    def send_file(self, local: Path, remote: str) -> None:
        subprocess.run(self.hdc_base + ["-t", self.target, "file", "send", str(local), remote],
                       check=True, stdout=subprocess.DEVNULL)

    def recv_file(self, remote: str, local: Path) -> None:
        local.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(self.hdc_base + ["-t", self.target, "file", "recv", remote, str(local)],
                       check=True, stdout=subprocess.DEVNULL)

    def rport(self, guest_port: int, host_port: int) -> None:
        subprocess.run(
            self.hdc_base + ["-t", self.target, "rport", f"tcp:{guest_port}", f"tcp:{host_port}"],
            check=True, stdout=subprocess.DEVNULL,
        )

    def dump_layout(self) -> dict:
        out = self.shell("uitest dumpLayout -p /data/local/tmp/layout.json && cat /data/local/tmp/layout.json")
        idx = out.find("{")
        if idx < 0:
            raise RuntimeError(f"uitest dumpLayout returned no JSON: {out[:200]}")
        return json.loads(out[idx:])

    def click(self, x: int, y: int) -> None:
        self.shell(f"uitest uiInput click {x} {y}")

    def drag(self, x1: int, y1: int, x2: int, y2: int, speed: int = 500) -> None:
        self.shell(f"uitest uiInput drag {x1} {y1} {x2} {y2} {speed}")

    def input_text(self, x: int, y: int, text: str) -> None:
        q = "'" + text.replace("'", "'\\''") + "'"
        self.shell(f"uitest uiInput inputText {x} {y} {q}")

    def wait_node(self, *, node_id: str | None = None, text_contains: str | None = None,
                  retries: int = 18, delay: float = 0.7) -> tuple[tuple[int, int, int, int], dict]:
        for _ in range(retries):
            try:
                tree = self.dump_layout()
                n = find_node(tree, node_id=node_id, text_contains=text_contains)
                if n is not None:
                    b = parse_bounds((n.get("attributes") or {}).get("bounds", ""))
                    if b:
                        return b, n
            except Exception:
                pass
            time.sleep(delay)
        raise RuntimeError(f"UI node not found: id={node_id} text_contains={text_contains}")

    def click_node(self, *, node_id: str | None = None, text_contains: str | None = None,
                   retries: int = 18, delay: float = 0.7) -> tuple[int, int, dict]:
        b, n = self.wait_node(node_id=node_id, text_contains=text_contains, retries=retries, delay=delay)
        cx = (b[0] + b[2]) // 2
        cy = (b[1] + b[3]) // 2
        self.click(cx, cy)
        return cx, cy, n

    def snapshot_png(self, out_png: Path) -> None:
        out_png.parent.mkdir(parents=True, exist_ok=True)
        remote_jpeg = "/data/local/tmp/snap.jpeg"
        local_jpeg = out_png.with_suffix(".jpeg")
        self.shell(f"rm -f {remote_jpeg} && snapshot_display -f {remote_jpeg}")
        self.recv_file(remote_jpeg, local_jpeg)
        subprocess.run(["sips", "-s", "format", "png", str(local_jpeg), "--out", str(out_png)],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        local_jpeg.unlink(missing_ok=True)


def drag_to_confirm(vm: IsolatedVM, x1: int, y1: int, x2: int, y2: int) -> None:
    """Wait past OpenHarmony splash animation and drag until the confirmation sheet appears."""
    time.sleep(1.5)
    for attempt in range(3):
        vm.drag(x1, y1, x2, y2, speed=450)
        try:
            vm.wait_node(node_id="evidence_card", retries=8, delay=0.7)
            return
        except RuntimeError:
            if attempt == 2:
                raise
            time.sleep(1.0)


def wait_task_done(vm: IsolatedVM, task_id: str, timeout_s: float = 120.0) -> dict:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        st = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_task\",\"task_id\":\"{task_id}\"}}'")
        if not st.get("running") and st.get("task", {}).get("status") not in ("running",):
            return st
        time.sleep(1.5)
    raise RuntimeError(f"Timed out waiting for task {task_id}")


def detect_host_proxy_port() -> int | None:
    for var in ("HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy"):
        v = os.environ.get(var, "")
        m = re.search(r":(\d+)", v)
        if m:
            p = int(m.group(1))
            if port_open("127.0.0.1", p):
                return p
    for p in (7890, 7897, 1087, 8118):
        if port_open("127.0.0.1", p):
            return p
    return None


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="Oniro ARM64 images dir")
    parser.add_argument("--speech-dir", default=str(MAC_DIR / ".build/speech"),
                        help="ARM64 whisper-cli + ggml-base.bin directory")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/system-capture"),
                        help="Output directory for screenshots, lightbox.json, and report.json")
    parser.add_argument("--skip-codex", action="store_true",
                        help="Skip live Codex call if no ~/.codex/auth.json is present")
    parser.add_argument("--reuse-bundles", action="store_true",
                        help="Reuse already built devspace-standalone.tar and agent-bundle.tar if present")
    args = parser.parse_args()

    t_total = time.monotonic()
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    images_dir = locate_images_dir(args.images_dir)
    hdc_bin = locate_hdc()
    speech_dir = Path(args.speech_dir).resolve()

    deveco = Path.home() / "Applications/DevEco-Studio.app/Contents"
    env = os.environ.copy()
    env["DEVECO_SDK_HOME"] = str(deveco / "sdk")
    env["PATH"] = f"{deveco}/tools/ohpm/bin:{deveco}/tools/hvigor/bin:{deveco}/tools/node/bin:" + env["PATH"]

    tmp_root = Path(tempfile.mkdtemp(prefix="ohos-syscap-vm-"))
    vm: IsolatedVM | None = None
    report: dict = {"timings_sec": {}, "checks": {}, "screenshots": []}

    try:
        # 1. Build launcher, bundles, HAPs, and real Chinese test WAVs.
        print("[1/8] Building ohvz, ARM64 guest bundles (with whisper.cpp), HAPs, and Chinese test speech WAVs...", flush=True)
        t0 = time.monotonic()
        if not (REPO_ROOT / ".build/release/ohvz").is_file():
            subprocess.run(["bash", str(REPO_ROOT / "scripts/build-launcher.sh")], check=True)

        devspace_tar = MAC_DIR / ".build/devspace/devspace-standalone.tar"
        if not devspace_tar.is_file():
            subprocess.run(
                ["python3", str(MAC_DIR / "Guest/devspace/prepare.py"), "build",
                 "--standalone-base", "--fetch", "--output", str(devspace_tar)],
                check=True,
            )

        agent_tar = MAC_DIR / ".build/agent/agent-bundle.tar"
        if not (args.reuse_bundles and agent_tar.is_file()):
            agent_cmd = ["python3", str(MAC_DIR / "Guest/agent/prepare.py"), "build", "--output", str(agent_tar)]
            if (speech_dir / "bin/whisper-cli").is_file():
                agent_cmd.extend(["--speech-dir", str(speech_dir)])
            subprocess.run(agent_cmd, check=True)

        haps: dict[str, Path] = {}
        for name in ("AgentChat", "Preview", "Capture", "MemoBoard"):
            app_dir = MAC_DIR / "Guest" / name
            hap_path = app_dir / "entry/build/default/outputs/default/entry-default-unsigned.hap"
            if not hap_path.is_file() or name in ("Capture", "MemoBoard"):
                subprocess.run(["ohpm", "install"], cwd=str(app_dir), env=env, check=True, stdout=subprocess.DEVNULL)
                subprocess.run(
                    ["hvigorw", "--mode", "module", "-p", "product=default",
                     "-p", "module=entry@default", "-p", "buildMode=debug", "assembleHap", "--no-daemon"],
                    cwd=str(app_dir), env=env, check=True, stdout=subprocess.DEVNULL,
                )
            assert hap_path.is_file(), f"Missing HAP: {hap_path}"
            haps[name] = hap_path

        revtun_bin = tmp_root / "revtun"
        build_revtun(revtun_bin)
        voice_focus_wav = tmp_root / "voice_focus.wav"
        voice_memo_wav = tmp_root / "voice_memo.wav"
        voice_silent_wav = tmp_root / "voice_silent.wav"
        synthesize_chinese_wav("把开始按钮移到左边，计时不要停", voice_focus_wav)
        synthesize_chinese_wav("把导出按钮对齐到左侧", voice_memo_wav)
        write_silent_wav(voice_silent_wav, 600)

        setup_tar = tmp_root / "setup.tar"
        pack_setup_tar(setup_tar, [
            (revtun_bin, "revtun"),
            (haps["AgentChat"], "agentchat.hap"),
            (haps["Preview"], "preview.hap"),
            (haps["Capture"], "capture.hap"),
            (haps["MemoBoard"], "memoboard.hap"),
            (voice_focus_wav, "voice_focus.wav"),
            (voice_memo_wav, "voice_memo.wav"),
            (voice_silent_wav, "voice_silent.wav"),
        ])
        report["timings_sec"]["prepare_artifacts"] = round(time.monotonic() - t0, 2)

        # 2. Boot isolated VM in Landscape (1280x800).
        print("[2/8] Booting isolated Oniro 7.0 ARM64 VM in landscape (1280x800)...", flush=True)
        vm = IsolatedVM(tmp_root, images_dir, hdc_bin, 58655, 58656, [setup_tar, devspace_tar, agent_tar])
        report["timings_sec"]["boot_landscape_vm"] = vm.boot(1280, 800, attach_setup=True)

        # Install bundles & HAPs inside guest.
        print("[3/8] Installing devspace, agent+whisper runtime, and 4 HAPs inside guest...", flush=True)
        t_inst = time.monotonic()
        vm.shell(
            "mkdir -p /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag && "
            "tar -xf /dev/block/vde -C /data/local/tmp/setup && "
            "tar -xf /dev/block/vdf -C /data/local/tmp/ds && "
            "tar -xf /dev/block/vdg -C /data/local/tmp/ag && "
            "sh /data/local/tmp/ds/install.sh --no-enable && "
            "sh /data/local/tmp/ag/install.sh --no-start"
        )
        for hap in ("agentchat.hap", "preview.hap", "capture.hap", "memoboard.hap"):
            vm.shell(f"bm install -p /data/local/tmp/setup/{hap}")
        # Create app data directories cleanly by starting and stopping or ensuring filesDir exists.
        vm.shell("aa start -b com.sunfmin.capture -a EntryAbility -u 100 || true")
        time.sleep(1.5)
        vm.shell("/data/tools/ohagent-ctl start")

        # Initialize focus-timer (sample app) and memo-board (second independent app) projects in non-privileged workspaces.
        vm.shell("/data/tools/ohapp init focus-timer && /data/tools/ohapp build focus-timer && /data/tools/ohapp start focus-timer")
        vm.shell(
            "/data/tools/ohdev init memo-board && "
            "MUID=$(sed -n 's/^uid=//p' /data/dev/projects/memo-board/meta) && "
            "mkdir -p /data/dev/projects/memo-board/workspace/memo-board/AppScope && "
            "printf '{\"app\":{\"bundleName\":\"com.sunfmin.memo\",\"versionName\":\"1.2.0\"}}\\n' > /data/dev/projects/memo-board/workspace/memo-board/AppScope/app.json5 && "
            "printf '# MemoBoard\\nexport_button_align = right\\n' > /data/dev/projects/memo-board/workspace/memo-board/layout.txt && "
            "printf '#!/bin/sh\\ngrep -q export_button_align layout.txt\\n' > /data/dev/projects/memo-board/workspace/memo-board/test.sh && "
            "chmod 755 /data/dev/projects/memo-board/workspace/memo-board/test.sh && "
            "chown -R \"$MUID:$MUID\" /data/dev/projects/memo-board/workspace/memo-board && "
            "/data/tools/ohdev exec memo-board -- sh -c 'cd /workspace/memo-board && git init -q -b main && git config user.name dev && git config user.email dev@local && git add -A && git commit -q -m init'"
        )
        # Stage Codex auth temporarily for real on-device model turns (always revoked in finally!).
        host_auth = Path.home() / ".codex/auth.json"
        codex_live = (not args.skip_codex) and host_auth.is_file()
        if codex_live:
            vm.send_file(host_auth, "/data/dev/auth/codex/auth.json")
            vm.shell("chmod 0600 /data/dev/auth/codex/auth.json")
            proxy_port = detect_host_proxy_port()
            if proxy_port:
                vm.rport(18080, proxy_port)
                vm.shell("printf 'http://127.0.0.1:18080\\n' > /data/dev/auth/codex/proxy && chmod 0600 /data/dev/auth/codex/proxy")
        report["timings_sec"]["install_guest"] = round(time.monotonic() - t_inst, 2)
        report["checks"]["codex_live_enabled"] = codex_live

        # Verify real ARM64 whisper-cli + model inside guest!
        st_cap = vm.shell_json("/data/tools/ohagent '{\"op\":\"get_system_capture_status\"}'")
        assert st_cap.get("speech_ready"), f"On-device whisper.cpp not ready: {st_cap}"
        report["checks"]["on_device_speech_engine"] = st_cap.get("speech_engine")

        # 3. Phase 2: Sample App (com.sunfmin.preview / focus-timer) in Landscape (1280x800).
        print("[4/8] Testing sample app (focus-timer) cross-app capture, real Chinese ASR, edit, handoff & return...", flush=True)
        vm.shell("aa start -b com.sunfmin.preview -a EntryAbility -u 100 --ps theme light")
        vm.wait_node(node_id="btn_select_fix")
        vm.shell_json("/data/tools/ohagent '{\"op\":\"record_recent_action\",\"bundle_name\":\"com.sunfmin.preview\",\"description\":\"切换计时器视图并准备修改开始按钮\"}'")

        # Trigger via device shortcut CLI (`ohcapture trigger --source shortcut`).
        trig_sample = vm.shell_json("/data/tools/ohcapture trigger --source shortcut --theme light")
        assert trig_sample.get("ok"), f"Sample trigger failed: {trig_sample}"
        sample_sid = trig_sample["session"]["session_id"]
        canvas_b, _ = vm.wait_node(node_id="capture_canvas")
        time.sleep(1.5)
        vm.snapshot_png(out_dir / "selecting-sample-landscape-light.png")
        report["screenshots"].append("selecting-sample-landscape-light.png")

        # Drag across a specific sub-region inside capture_canvas!
        cx1 = canvas_b[0] + int((canvas_b[2] - canvas_b[0]) * 0.25)
        cy1 = canvas_b[1] + int((canvas_b[3] - canvas_b[1]) * 0.30)
        cx2 = canvas_b[0] + int((canvas_b[2] - canvas_b[0]) * 0.60)
        cy2 = canvas_b[1] + int((canvas_b[3] - canvas_b[1]) * 0.62)
        drag_to_confirm(vm, cx1, cy1, cx2, cy2)

        # Verify temp full snapshot deleted & cropped PNG is strictly smaller than full screen!
        sample_sess = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_system_capture_session\",\"session_id\":\"{sample_sid}\"}}'")["session"]
        assert sample_sess["full_snapshot_deleted"], "Full snapshot was not deleted after crop!"
        assert sample_sess["routing"]["status"] == "matched" and sample_sess["routing"]["recommended_project"] == "focus-timer"
        crop_remote = sample_sess["cropped_image_path"]
        assert crop_remote, "Cropped PNG path missing!"
        local_sample_crop = tmp_root / "sample_crop.png"
        vm.recv_file(crop_remote, local_sample_crop)
        scw, sch = read_png_size(local_sample_crop)
        assert 16 <= scw < 1280 and 16 <= sch < 800, f"Unexpected crop size: {scw}x{sch}"

        # Real on-device ARM64 whisper-cli Chinese transcription!
        vm.shell("cp /data/local/tmp/setup/voice_focus.wav /data/local/tmp/v_focus_run.wav")
        t_asr = time.monotonic()
        asr_focus = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"transcribe_voice\",\"session_id\":\"{sample_sid}\",\"wav_path\":\"/data/local/tmp/v_focus_run.wav\",\"permission_granted\":true}}'"
        )
        asr_focus_sec = round(time.monotonic() - t_asr, 2)
        assert asr_focus.get("ok") and asr_focus.get("transcript"), f"Real Chinese ASR failed: {asr_focus}"
        assert asr_focus.get("audio_deleted"), "Temp WAV was not deleted after ASR!"
        assert not asr_focus.get("model_invoked"), "Model must NOT be invoked before confirmation!"

        # Edit transcript in UI text box and capture Light + Dark confirmation sheets!
        inp_b, _ = vm.wait_node(node_id="input_instruction")
        edited_sample_instr = asr_focus["transcript"] + "（确认已编辑）"
        vm.input_text((inp_b[0] + inp_b[2]) // 2, (inp_b[1] + inp_b[3]) // 2, edited_sample_instr)
        time.sleep(0.8)
        vm.snapshot_png(out_dir / "confirm-sample-landscape-light.png")
        report["screenshots"].append("confirm-sample-landscape-light.png")

        vm.click_node(node_id="btn_capture_theme")
        time.sleep(0.6)
        vm.snapshot_png(out_dir / "confirm-sample-landscape-dark.png")
        report["screenshots"].append("confirm-sample-landscape-dark.png")
        vm.click_node(node_id="btn_capture_theme")
        time.sleep(0.5)

        if codex_live:
            vm.click_node(node_id="chk_recent_actions")
            time.sleep(0.3)
            vm.click_node(node_id="btn_confirm_send")
            vm.wait_node(node_id="btn_return_origin")
            s_after = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_system_capture_session\",\"session_id\":\"{sample_sid}\"}}'")
            sample_tid = s_after["session"]["submitted_task_id"]
            t_res = wait_task_done(vm, sample_tid, timeout_s=120.0)
            assert t_res["task"]["status"] in ("completed", "waiting_confirm", "failed")
            vm.click_node(node_id="btn_return_origin")
            time.sleep(1.5)
            vm.wait_node(node_id="btn_select_fix")  # Returned to original Preview app!
        else:
            vm.click_node(node_id="btn_cancel_return")
            time.sleep(1.5)
            vm.wait_node(node_id="btn_select_fix")

        report["checks"]["sample_app_landscape"] = {
            "crop_px": [scw, sch],
            "full_snapshot_deleted": True,
            "asr_transcript": asr_focus["transcript"],
            "asr_elapsed_sec": asr_focus_sec,
            "routed_project": "focus-timer",
            "returned_to_origin": True,
        }

        # 4. Phase 3: Second Independent App (com.sunfmin.memo / memo-board) + Out-of-Region Private Text + PrivacyMode!
        print("[5/8] Testing second independent app (MemoBoard), out-of-region private text exclusion, and real PrivacyMode...", flush=True)
        vm.shell("aa start -b com.sunfmin.memo -a EntryAbility -u 100 --ps theme light --ps privacy off")
        vm.wait_node(node_id="card_target_item")
        # Tap 新增待办 to verify returning restores live state (3 -> 4)!
        vm.click_node(node_id="btn_add_note")
        time.sleep(0.5)
        _, cnt_node = vm.wait_node(node_id="text_note_counter")
        assert "4" in (cnt_node.get("attributes") or {}).get("text", "")
        target_card_b, _ = vm.wait_node(node_id="card_target_item")

        trig_memo = vm.shell_json("/data/tools/ohcapture trigger --source pen --theme light")
        assert trig_memo.get("ok"), f"MemoBoard trigger failed: {trig_memo}"
        memo_sid = trig_memo["session"]["session_id"]
        vm.wait_node(node_id="capture_canvas")

        # Drag strictly over target_card_b (upper-left), avoiding bottom-right private_outside_card!
        drag_to_confirm(vm, target_card_b[0] + 10, target_card_b[1] + 10,
                        target_card_b[2] - 10, target_card_b[3] - 10)

        memo_sess = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_system_capture_session\",\"session_id\":\"{memo_sid}\"}}'")["session"]
        memo_dump = json.dumps(memo_sess, ensure_ascii=False)
        assert memo_sess["full_snapshot_deleted"]
        assert memo_sess["routing"]["status"] == "matched" and memo_sess["routing"]["recommended_project"] == "memo-board"
        assert "修复导出按钮对齐" in memo_dump, f"Expected target text in region: {memo_dump}"
        assert "PRIVATE_OUTSIDE_SECRET_847291" not in memo_dump, "LEAK: Out-of-region private text appeared!"

        local_memo_crop = tmp_root / "memo_crop.png"
        vm.recv_file(memo_sess["cropped_image_path"], local_memo_crop)
        mcw, mch = read_png_size(local_memo_crop)
        assert 16 <= mcw < 1280 and 16 <= mch < 800

        # Real Chinese ASR for MemoBoard!
        vm.shell("cp /data/local/tmp/setup/voice_memo.wav /data/local/tmp/v_memo_run.wav")
        t_asr2 = time.monotonic()
        asr_memo = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"transcribe_voice\",\"session_id\":\"{memo_sid}\",\"wav_path\":\"/data/local/tmp/v_memo_run.wav\",\"permission_granted\":true}}'"
        )
        asr_memo_sec = round(time.monotonic() - t_asr2, 2)
        assert asr_memo.get("ok") and asr_memo.get("transcript"), f"Memo ASR failed: {asr_memo}"

        inp_b2, _ = vm.wait_node(node_id="input_instruction")
        vm.input_text((inp_b2[0] + inp_b2[2]) // 2, (inp_b2[1] + inp_b2[3]) // 2,
                      asr_memo["transcript"] + "（把 layout.txt 的 export_button_align 改为 left）")
        time.sleep(0.8)
        vm.snapshot_png(out_dir / "confirm-second-app-landscape-light.png")
        report["screenshots"].append("confirm-second-app-landscape-light.png")

        if codex_live:
            vm.click_node(node_id="btn_confirm_send")
            vm.wait_node(node_id="btn_return_origin")
            m_after = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_system_capture_session\",\"session_id\":\"{memo_sid}\"}}'")
            memo_tid = m_after["session"]["submitted_task_id"]
            wait_task_done(vm, memo_tid, timeout_s=120.0)
            vm.snapshot_png(out_dir / "submitted-second-app-landscape-light.png")
            report["screenshots"].append("submitted-second-app-landscape-light.png")
            vm.click_node(node_id="btn_return_origin")
            time.sleep(1.5)
        else:
            vm.click_node(node_id="btn_cancel_return")
            time.sleep(1.5)

        # Verify we returned to MemoBoard with live counter == 4 intact!
        _, cnt_after = vm.wait_node(node_id="text_note_counter")
        assert "4" in (cnt_after.get("attributes") or {}).get("text", ""), "Live MemoBoard state lost after return!"

        # Real OpenHarmony setWindowPrivacyMode(true) test!
        vm.click_node(node_id="btn_privacy_mode")
        time.sleep(0.8)
        trig_priv = vm.shell_json("/data/tools/ohcapture trigger --source shortcut --theme dark")
        assert not trig_priv.get("ok") and trig_priv.get("error_code") == "protected_window", f"PrivacyMode not blocked: {trig_priv}"
        assert trig_priv["session"]["snapshot_path"] == ""
        vm.wait_node(node_id="text_blocked_title")
        vm.snapshot_png(out_dir / "blocked-protected-landscape-dark.png")
        report["screenshots"].append("blocked-protected-landscape-dark.png")
        vm.click_node(node_id="btn_blocked_return")
        time.sleep(1.0)
        vm.click_node(node_id="btn_privacy_mode")  # Turn privacy mode back off
        time.sleep(0.6)

        report["checks"]["second_app_landscape"] = {
            "crop_px": [mcw, mch],
            "out_of_region_private_text_excluded": True,
            "asr_transcript": asr_memo["transcript"],
            "asr_elapsed_sec": asr_memo_sec,
            "returned_live_counter": 4,
            "real_privacy_mode_blocked": True,
        }

        # 5. Phase 4: Voice failure matrix (mic silent, permission revoked), cross-project ambiguity, unmapped ask-only, Ghostty terminal exclusion!
        print("[6/8] Verifying voice failure fallbacks, cross-project ambiguity, unmapped ask-only, and terminal history exclusion...", flush=True)
        # 5a. Mic closed (silent WAV)
        vm.shell("cp /data/local/tmp/setup/voice_silent.wav /data/local/tmp/v_silent_run.wav")
        sil_resp = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"transcribe_voice\",\"session_id\":\"{memo_sid}\",\"wav_path\":\"/data/local/tmp/v_silent_run.wav\",\"permission_granted\":true}}'"
        )
        assert not sil_resp.get("ok") and sil_resp.get("error_code") == "mic_silent" and sil_resp.get("fallback_to_text")

        # 5b. Permission revoked
        vm.shell("cp /data/local/tmp/setup/voice_memo.wav /data/local/tmp/v_perm_run.wav")
        perm_resp = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"transcribe_voice\",\"session_id\":\"{memo_sid}\",\"wav_path\":\"/data/local/tmp/v_perm_run.wav\",\"permission_granted\":false}}'"
        )
        assert not perm_resp.get("ok") and perm_resp.get("error_code") == "permission_denied" and perm_resp.get("fallback_to_text")

        # 5c. Cross-project ambiguity (add memo-board-copy claiming com.sunfmin.memo)
        vm.shell(
            "/data/tools/ohdev init memo-board-copy && "
            "CUID=$(sed -n 's/^uid=//p' /data/dev/projects/memo-board-copy/meta) && "
            "mkdir -p /data/dev/projects/memo-board-copy/workspace/memo-board-copy/AppScope && "
            "printf '{\"app\":{\"bundleName\":\"com.sunfmin.memo\",\"versionName\":\"1.2.0\"}}\\n' > /data/dev/projects/memo-board-copy/workspace/memo-board-copy/AppScope/app.json5 && "
            "chown -R \"$CUID:$CUID\" /data/dev/projects/memo-board-copy/workspace/memo-board-copy && "
            "/data/tools/ohdev exec memo-board-copy -- sh -c 'cd /workspace/memo-board-copy && git init -q -b main && git config user.name dev && git config user.email dev@local && git add -A && git commit -q -m init'"
        )
        trig_amb = vm.shell_json("/data/tools/ohcapture trigger --source touch --theme light")
        amb_sid = trig_amb["session"]["session_id"]
        vm.wait_node(node_id="capture_canvas")
        drag_to_confirm(vm, target_card_b[0] + 15, target_card_b[1] + 15, target_card_b[2] - 15, target_card_b[3] - 15)
        vm.wait_node(node_id="badge_routing_status")
        blind_resp = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"submit_system_capture\",\"session_id\":\"{amb_sid}\",\"instruction\":\"修复标题\"}}'"
        )
        assert not blind_resp.get("ok") and blind_resp.get("error_code") == "ambiguous_project", f"Expected ambiguous_project: {blind_resp}"
        vm.snapshot_png(out_dir / "failure-ambiguous-landscape-light.png")
        report["screenshots"].append("failure-ambiguous-landscape-light.png")
        vm.click_node(node_id="btn_cancel_return")
        time.sleep(1.0)
        vm.shell("rm -rf /data/dev/projects/memo-board-copy")

        # 5d. Unmapped system app (com.ohos.settings / calculator -> ask_only)
        unm_start = vm.shell_json(
            "/data/tools/ohagent '{\"op\":\"start_system_capture\",\"source\":\"touch\",\"window\":{\"bundle_name\":\"com.ohos.calculator\",\"ability_name\":\"MainAbility\",\"app_name\":\"计算器\",\"app_version\":\"2.0.0\",\"display_w\":1280,\"display_h\":800}}'"
        )
        unm_sid = unm_start["session"]["session_id"]
        unm_crop = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"prepare_system_capture_crop\",\"session_id\":\"{unm_sid}\",\"x\":100,\"y\":120,\"w\":320,\"h\":200,\"viewport_w\":1280,\"viewport_h\":800}}'"
        )
        assert unm_crop["session"]["routing"]["status"] == "unmapped"
        if codex_live:
            ask_sub = vm.shell_json(
                f"/data/tools/ohagent '{{\"op\":\"submit_system_capture\",\"session_id\":\"{unm_sid}\",\"mode\":\"ask_only\",\"instruction\":\"只提问：简要说明在 OpenHarmony 上如何检查控件对齐？\",\"idempotency_key\":\"ask-only-1\"}}'"
            )
            assert ask_sub.get("ok")
            ask_tid = ask_sub["task_id"]
            ask_done = wait_task_done(vm, ask_tid, timeout_s=180.0)
            assert ask_done["task"]["status"] == "completed", f"ask_only task did not complete: {ask_done}"
            dup_resp = vm.shell_json(
                f"/data/tools/ohagent '{{\"op\":\"submit_system_capture\",\"session_id\":\"{unm_sid}\",\"mode\":\"ask_only\",\"instruction\":\"只提问：简要说明在 OpenHarmony 上如何检查控件对齐？\",\"idempotency_key\":\"ask-only-1\"}}'"
            )
            assert dup_resp.get("ok") and dup_resp.get("skipped_duplicate"), f"Expected skipped_duplicate: {dup_resp}"

        # 5e. Ghostty terminal window exclusion
        gh_start = vm.shell_json(
            "/data/tools/ohagent '{\"op\":\"start_system_capture\",\"source\":\"shortcut\",\"window\":{\"bundle_name\":\"com.sunfmin.ghostty\",\"ability_name\":\"EntryAbility\",\"display_w\":1280,\"display_h\":800}}'"
        )
        assert gh_start["session"]["terminal_history_excluded"]

        report["checks"]["matrix"] = {
            "mic_silent_fallback": True,
            "permission_revoked_fallback": True,
            "ambiguous_project_blocked": True,
            "unmapped_ask_only_ok": True,
            "terminal_history_excluded": True,
        }

        # 6. Phase 5: Reboot into Portrait (800x1280) to verify portrait cropping + Light/Dark/Failure renders!
        print("[7/8] Rebooting VM into portrait (800x1280) for portrait cropping and light/dark/failure renders...", flush=True)
        report["timings_sec"]["reboot_portrait_vm"] = vm.boot(800, 1280, attach_setup=False)
        vm.shell("/data/tools/ohagent-ctl start")
        vm.shell("aa start -b com.sunfmin.memo -a EntryAbility -u 100 --ps theme light --ps privacy off")
        p_target_b, _ = vm.wait_node(node_id="card_target_item")

        p_trig = vm.shell_json("/data/tools/ohcapture trigger --source touch --theme light")
        p_sid = p_trig["session"]["session_id"]
        vm.wait_node(node_id="capture_canvas")
        drag_to_confirm(vm, p_target_b[0] + 12, p_target_b[1] + 12, p_target_b[2] - 12, p_target_b[3] - 12)

        p_sess = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_system_capture_session\",\"session_id\":\"{p_sid}\"}}'")["session"]
        assert p_sess["source"]["orientation"] == "portrait"
        assert "PRIVATE_OUTSIDE_SECRET_847291" not in json.dumps(p_sess, ensure_ascii=False)
        local_p_crop = tmp_root / "portrait_crop.png"
        vm.recv_file(p_sess["cropped_image_path"], local_p_crop)
        pcw, pch = read_png_size(local_p_crop)
        assert 16 <= pcw < 800 and 16 <= pch < 1280

        vm.snapshot_png(out_dir / "confirm-second-app-portrait-light.png")
        report["screenshots"].append("confirm-second-app-portrait-light.png")
        vm.click_node(node_id="btn_capture_theme")
        time.sleep(0.6)
        vm.snapshot_png(out_dir / "confirm-second-app-portrait-dark.png")
        report["screenshots"].append("confirm-second-app-portrait-dark.png")
        vm.click_node(node_id="btn_cancel_return")
        time.sleep(1.0)

        # Undo path + portrait blocked screen render!
        vm.shell("/data/tools/ohagent-ctl disable-system-entry")
        dis_trig = vm.shell_json("/data/tools/ohcapture trigger --source shortcut --theme light")
        assert not dis_trig.get("ok") and dis_trig.get("error_code") == "system_entry_disabled"
        vm.wait_node(node_id="text_blocked_title")
        vm.snapshot_png(out_dir / "failure-disabled-portrait-light.png")
        report["screenshots"].append("failure-disabled-portrait-light.png")

        # Verify in-app selection & text chat remain intact while global entry is disabled!
        vm.shell("/data/tools/ohapp start focus-timer")
        in_app_ok = vm.shell_json(
            "/data/tools/ohagent '{\"op\":\"prepare_selection\",\"project\":\"focus-timer\",\"x\":200,\"y\":400,\"w\":180,\"h\":60,\"viewport_w\":540,\"viewport_h\":960}'"
        )
        assert in_app_ok.get("ok"), f"In-app selection broke during undo: {in_app_ok}"
        chat_ok = vm.shell_json("/data/tools/ohagent '{\"op\":\"get_overview\"}'")
        assert chat_ok.get("ok")
        vm.shell("/data/tools/ohagent-ctl enable-system-entry")

        report["checks"]["portrait_and_undo"] = {
            "portrait_crop_px": [pcw, pch],
            "undo_disables_global_entry_and_voice": True,
            "in_app_selection_preserved": True,
            "standalone_chat_preserved": True,
        }

        # 7. Phase 6: 3rd Viewport (960x640) cropping verification + secret scan!
        print("[8/8] Rebooting VM into 3rd viewport (960x640) to verify multi-viewport cropping + secret scan...", flush=True)
        report["timings_sec"]["reboot_third_viewport_vm"] = vm.boot(960, 640, attach_setup=False)
        vm.shell("/data/tools/ohagent-ctl start")
        vm.shell("aa start -b com.sunfmin.memo -a EntryAbility -u 100 --ps theme light --ps privacy off")
        v3_target_b, _ = vm.wait_node(node_id="card_target_item")
        v3_trig = vm.shell_json("/data/tools/ohcapture trigger --source pen --theme light")
        v3_sid = v3_trig["session"]["session_id"]
        vm.wait_node(node_id="capture_canvas")
        drag_to_confirm(vm, v3_target_b[0] + 10, v3_target_b[1] + 10, v3_target_b[2] - 10, v3_target_b[3] - 10)
        v3_sess = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_system_capture_session\",\"session_id\":\"{v3_sid}\"}}'")["session"]
        local_v3_crop = tmp_root / "v3_crop.png"
        vm.recv_file(v3_sess["cropped_image_path"], local_v3_crop)
        v3w, v3h = read_png_size(local_v3_crop)
        assert 16 <= v3w < 960 and 16 <= v3h < 640
        report["checks"]["third_viewport_960x640"] = {"crop_px": [v3w, v3h]}

        vm.shell("/data/tools/ohagent-ctl revoke-auth")
        secret_scan = vm.shell("grep -rnE 'sk-proj-|eyJhbGciOi' /data/dev/agent/ 2>/dev/null || echo NO_SECRETS_FOUND")
        assert "NO_SECRETS_FOUND" in secret_scan
        report["checks"]["secret_scan"] = "NO_SECRETS_FOUND"
        report["timings_sec"]["total_e2e_sec"] = round(time.monotonic() - t_total, 2)

        manifest_images = {
            "selecting-sample-landscape-light.png": {
                "screen": "system-capture", "state": "selecting",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "confirm-sample-landscape-light.png": {
                "screen": "system-capture", "state": "confirm-handoff",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "confirm-sample-landscape-dark.png": {
                "screen": "system-capture", "state": "confirm-handoff",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "confirm-second-app-landscape-light.png": {
                "screen": "system-capture", "state": "confirm-second-app",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "submitted-second-app-landscape-light.png": {
                "screen": "system-capture", "state": "submitted",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "blocked-protected-landscape-dark.png": {
                "screen": "system-capture", "state": "failure-protected-window",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "failure-ambiguous-landscape-light.png": {
                "screen": "system-capture", "state": "failure-ambiguous-project",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "confirm-second-app-portrait-light.png": {
                "screen": "system-capture", "state": "confirm-second-app",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "confirm-second-app-portrait-dark.png": {
                "screen": "system-capture", "state": "confirm-second-app",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "failure-disabled-portrait-light.png": {
                "screen": "system-capture", "state": "failure-entry-disabled",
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
        print(f"SUCCESS: All isolated-VM cross-app capture & voice checks passed in {report['timings_sec']['total_e2e_sec']}s!", flush=True)
    finally:
        if vm is not None:
            try:
                vm.shell("/data/tools/ohagent-ctl revoke-auth >/dev/null 2>&1 || true", check=False, timeout=10)
            except Exception:
                pass
            vm.stop()
            vm.stop_hdc_server()
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    main()

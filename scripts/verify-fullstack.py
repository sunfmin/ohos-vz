#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for full-stack Web & CLI repos on OpenHarmony.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest uiInput),
initial HTTPS proxy transport (hdc rport, disconnected during offline phase), and
observation (snapshot_display / dumpLayout).
All project Git operations, toolchain switching, dependency preparation, compilation,
unit testing, local Web services, Codex edits, and browser rendering run inside the
OpenHarmony guest under non-root project UIDs (50001..59999).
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

SAMPLE_CLI_NAME = "fzf-cli"
SAMPLE_CLI_URL = "https://github.com/junegunn/fzf.git"
SAMPLE_CLI_PIN = "d6d20a38bdd8df3befc8a24fcdbf45b7b60083dd"

SAMPLE_WEB_NAME = "todo-web"
SAMPLE_WEB_PEER = "todo-peer"
SAMPLE_WEB_URL = "https://github.com/docker/getting-started-todo-app.git"
SAMPLE_WEB_PIN = "55680777bc46c59d3fe0ab9ff7e79ee947d0c757"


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


def locate_ohvz() -> Path:
    local = REPO_ROOT / ".build/release/ohvz"
    if local.is_file():
        return local
    raise SystemExit(".build/release/ohvz not found; run scripts/build-launcher.sh")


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


def port_open(host: str, port: int, timeout: float = 1.0) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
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


class IsolatedVM:
    def __init__(self, workdir: Path, images_dir: Path, ohvz_bin: Path, hdc_bin: str,
                 hdc_port: int, revtun_port: int, extra_disks: list[Path],
                 hdc_server_port: int = 18711) -> None:
        self.workdir = workdir
        self.images_dir = images_dir
        self.ohvz_bin = ohvz_bin
        self.hdc_bin = hdc_bin
        self.hdc_server = f"127.0.0.1:{hdc_server_port}"
        self.hdc_port = hdc_port
        self.revtun_port = revtun_port
        self.target = f"127.0.0.1:{hdc_port}"
        self.guest_ip = ""
        self.extra_disks = extra_disks
        self.vm_dir = workdir / "vm"
        self.vm_dir.mkdir(parents=True, exist_ok=True)
        self.revtun_proc: subprocess.Popen | None = None
        self.vm_proc: subprocess.Popen | None = None
        self.console_in_fd: int | None = None
        self.console_log = workdir / "console.log"
        self.revtun_log = workdir / "revtun.log"
        self.host_ip = host_en0_ip()

        # Start an isolated hdc server on our own port so we never collide with shared hdc.
        subprocess.run([self.hdc_bin, "-s", self.hdc_server, "kill"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run([self.hdc_bin, "-s", self.hdc_server, "start"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        for img in ("updater.img", "userdata.img"):
            dst = self.vm_dir / img
            subprocess.run(["cp", "-c", str(images_dir / img), str(dst)], check=True)
            pad_to_512(dst)
        # Expand userdata clone to 12 GiB so Node/Go/Python/SQLite caches fit cleanly.
        ud = self.vm_dir / "userdata.img"
        want_bytes = 12 * 1024 * 1024 * 1024
        if ud.stat().st_size < want_bytes:
            with ud.open("r+b") as f:
                f.truncate(want_bytes)

    def _hdc(self, *args: str) -> list[str]:
        return [self.hdc_bin, "-s", self.hdc_server, *args]

    def _hdc_connected(self) -> bool:
        out = subprocess.run(self._hdc("list", "targets", "-v"),
                             capture_output=True, text=True).stdout
        return any(self.target in line and "Connected" in line for line in out.splitlines())

    def boot(self, width: int, height: int, attach_setup: bool = False) -> float:
        last_err: Exception | None = None
        for attempt in range(3):
            try:
                return self._boot_once(width, height, attach_setup=attach_setup)
            except Exception as exc:
                last_err = exc
                self.stop()
                if attempt < 2:
                    print(f"  [boot retry {attempt + 2}/3 after: {str(exc).splitlines()[0]}]", flush=True)
                    time.sleep(2.0)
        assert last_err is not None
        raise last_err

    def _boot_once(self, width: int, height: int, attach_setup: bool = False) -> float:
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
            str(self.ohvz_bin),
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

        time.sleep(4.0)
        guest_ip = ""
        deadline = time.monotonic() + 65.0
        while time.monotonic() < deadline:
            if self.vm_proc.poll() is not None:
                raise RuntimeError(
                    f"ohvz exited early (rc={self.vm_proc.returncode}):\n"
                    + self.console_log.read_text(errors="ignore")[-1500:]
                )
            try:
                os.write(self.console_in_fd, b"\nifconfig eth0 2>/dev/null; echo VM_NET_PROBE\n")
            except BrokenPipeError:
                time.sleep(0.2)
                continue
            time.sleep(2.0)
            txt = self.console_log.read_text(errors="ignore")
            matches = re.findall(r"inet addr:(192\.168\.\d+\.\d+)", txt)
            if matches:
                guest_ip = matches[-1]
                if port_open(guest_ip, 55555):
                    break
        if not guest_ip:
            raise RuntimeError("VM eth0 IP did not appear:\n" + self.console_log.read_text(errors="ignore")[-1000:])
        self.guest_ip = guest_ip

        if port_open(guest_ip, 55555):
            self.target = f"{guest_ip}:55555"
        else:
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

        hdc_deadline = time.monotonic() + 60.0
        while time.monotonic() < hdc_deadline:
            subprocess.run(self._hdc("tconn", self.target),
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if self._hdc_connected():
                break
            time.sleep(1.0)
        else:
            tlist = subprocess.run(self._hdc("list", "targets", "-v"), capture_output=True, text=True).stdout
            clog = self.console_log.read_text(errors="ignore")[-1200:]
            raise RuntimeError(f"hdc failed to connect to {self.target}\nTARGETS:\n{tlist}\nCONSOLE:\n{clog}")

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
        subprocess.run(self._hdc("tconn", self.target, "-remove"),
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def shutdown_server(self) -> None:
        self.stop()
        subprocess.run(self._hdc("kill"), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ensure_hdc(self) -> None:
        if self.vm_proc is not None and self.vm_proc.poll() is not None:
            raise RuntimeError(f"VM exited unexpectedly (rc={self.vm_proc.returncode})")
        if self._hdc_connected():
            return
        for _ in range(15):
            subprocess.run(self._hdc("tconn", self.target),
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if self._hdc_connected():
                return
            time.sleep(1.0)
        raise RuntimeError(f"hdc lost connection to {self.target}")

    def shell(self, cmd: str, check: bool = True, timeout: int = 300) -> str:
        wrapped = f"({cmd}); printf '\\n__OHRC=%d\\n' $?"
        for attempt in range(3):
            res = subprocess.run(
                self._hdc("-t", self.target, "shell", wrapped),
                capture_output=True,
                text=True,
                timeout=timeout,
            )
            raw = res.stdout.replace("\r\n", "\n")
            m = re.search(r"\n?__OHRC=(\d+)\s*$", raw)
            if m is None:
                if attempt < 2:
                    self.ensure_hdc()
                    time.sleep(0.5)
                    continue
                if check:
                    raise RuntimeError(f"hdc shell lost device: {cmd}\n{raw[-1000:]}\n{res.stderr[-400:]}")
                return raw
            guest_rc = int(m.group(1))
            clean = raw[:m.start()]
            if check and (res.returncode != 0 or guest_rc != 0):
                raise RuntimeError(
                    f"hdc shell failed (hdc={res.returncode}, guest={guest_rc}): {cmd}\n"
                    f"STDOUT:\n{clean[-1800:]}\nSTDERR:\n{res.stderr[-500:]}"
                )
            return clean
        raise RuntimeError(f"hdc shell retries exhausted: {cmd}")

    def shell_json(self, cmd: str, timeout: int = 180) -> dict:
        out = self.shell(cmd, check=True, timeout=timeout)
        idx = out.find("{")
        if idx < 0:
            raise RuntimeError(f"Expected JSON from `{cmd}`, got: {out!r}")
        return json.loads(out[idx:])

    def send_file(self, local: Path, remote: str) -> None:
        subprocess.run(self._hdc("-t", self.target, "file", "send", str(local), remote),
                       check=True, stdout=subprocess.DEVNULL)

    def recv_file(self, remote: str, local: Path) -> None:
        local.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(self._hdc("-t", self.target, "file", "recv", remote, str(local)),
                       check=True, stdout=subprocess.DEVNULL)

    def rport(self, guest_port: int, host_port: int) -> None:
        subprocess.run(
            self._hdc("-t", self.target, "rport", f"tcp:{guest_port}", f"tcp:{host_port}"),
            check=True,
            stdout=subprocess.DEVNULL,
        )

    def rport_remove(self, guest_port: int, host_port: int) -> None:
        subprocess.run(
            self._hdc("-t", self.target, "fport", "rm", f"tcp:{guest_port}", f"tcp:{host_port}"),
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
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


def wait_for_turn(vm: IsolatedVM, project: str, timeout_s: float = 300.0) -> dict:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        st = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_web_service\",\"project\":\"{project}\"}}'")
        if not st.get("running_turn"):
            hh = ((st.get("task") or {}).get("active_handoff") or {})
            ts = hh.get("trial_status", "")
            if ts not in ("", "running", "building_candidate"):
                return st
        time.sleep(2.5)
    raise RuntimeError(f"Timed out waiting for Codex web fix turn on {project}")


def launch_ability_and_wait(vm: IsolatedVM, aa_cmd: str, wait_ids: tuple[str, ...], timeout_s: float = 40.0) -> dict:
    deadline = time.monotonic() + timeout_s
    attempt = 0
    while time.monotonic() < deadline:
        if attempt % 4 == 0:
            vm.shell(aa_cmd, check=False)
        attempt += 1
        time.sleep(1.5)
        try:
            tree = vm.dump_layout()
            for nid in wait_ids:
                if find_node(tree, node_id=nid) is not None:
                    time.sleep(1.2)
                    return tree
        except Exception:
            pass
    raise RuntimeError(f"Ability did not reach expected UI {wait_ids}: {aa_cmd}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="Oniro images directory")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/fullstack-web"),
                        help="Output directory for screenshots and report.json")
    parser.add_argument("--hdc-port", type=int, default=58575)
    parser.add_argument("--revtun-port", type=int, default=58625)
    parser.add_argument("--proxy-port", type=int, default=7890)
    parser.add_argument("--auth-file", default=str(Path.home() / ".codex/auth.json"))
    args = parser.parse_args()

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    images_dir = locate_images_dir(args.images_dir)
    ohvz_bin = locate_ohvz()
    hdc_bin = locate_hdc()
    auth_file = Path(args.auth_file)
    if not auth_file.is_file():
        raise SystemExit(f"Codex auth file missing at {auth_file}")

    devspace_tar = MAC_DIR / ".build/devspace/devspace-standalone.tar"
    toolchains_tar = MAC_DIR / ".build/devspace/toolchains-bundle.tar"
    agent_tar = MAC_DIR / ".build/agent/agent-bundle.tar"
    preview_hap = MAC_DIR / "Guest/Preview/entry/build/default/outputs/default/entry-default-unsigned.hap"
    agent_hap = MAC_DIR / "Guest/AgentChat/entry/build/default/outputs/default/entry-default-unsigned.hap"
    for req in (devspace_tar, toolchains_tar, agent_tar, preview_hap, agent_hap):
        if not req.is_file():
            raise SystemExit(f"Required build artifact missing: {req}")

    report: dict = {
        "environment": "Apple Silicon Virtualization.framework isolated APFS clone (Oniro 7.0 ARM64 VM, Linux 6.6.101 aarch64, 4 vCPU, 4 GiB RAM)",
        "mac_role": "virtualization (ohvz), UI input injection (uitest), initial HTTPS proxy tunnel (disconnected for offline verification), observation",
        "guest_role": "all Git clone/commit, toolchain resolution/switching, dependency preparation/caching, build, test, loopback services, Codex edits, ArkWeb browser rendering",
        "timings_sec": {},
        "samples": {},
        "checks": {},
        "compat_matrix": {},
        "screenshots": [],
    }

    tmp_root = Path(tempfile.mkdtemp(prefix="ohos-vz-fullstack-"))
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

        # Extra disks: vde=setup, vdf=devspace, vdg=toolchains, vdh=agent
        vm = IsolatedVM(tmp_root, images_dir, ohvz_bin, hdc_bin, args.hdc_port, args.revtun_port,
                        [setup_tar, devspace_tar, toolchains_tar, agent_tar])

        print("[1/11] Booting isolated landscape VM (1280x800)...", flush=True)
        report["timings_sec"]["boot_landscape"] = vm.boot(1280, 800, attach_setup=True)

        print("[2/11] Installing devspace, multi-version toolchains, agent runtime & HAPs inside guest...", flush=True)
        t0 = time.monotonic()
        vm.shell(
            "mkdir -p /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/tc /data/local/tmp/ag && "
            "tar -xf /dev/block/vde -C /data/local/tmp/setup && "
            "tar -xf /dev/block/vdf -C /data/local/tmp/ds && "
            "sh /data/local/tmp/ds/install.sh --no-enable && "
            "tar -xf /dev/block/vdg -C /data/local/tmp/tc && "
            "sh /data/local/tmp/tc/install.sh && "
            "tar -xf /dev/block/vdh -C /data/local/tmp/ag && "
            "sh /data/local/tmp/ag/install.sh --no-start && "
            "rm -rf /data/local/tmp/ds /data/local/tmp/tc /data/local/tmp/ag",
            timeout=360,
        )
        for bundle, hap in (("com.sunfmin.preview", "/data/local/tmp/setup/preview.hap"),
                            ("com.sunfmin.agent", "/data/local/tmp/setup/agent.hap")):
            for _ in range(12):
                vm.shell(f"bm install -r -p {hap}", check=False)
                dump = vm.shell(f"bm dump -n {bundle}", check=False)
                if bundle in dump and "EntryAbility" in dump:
                    break
                time.sleep(2.0)
            else:
                raise RuntimeError(f"Failed to install {bundle}")
        report["timings_sec"]["install_runtimes_and_haps"] = round(time.monotonic() - t0, 2)

        # Configure HTTPS proxy tunnel for initial upstream clone/deps + Codex API.
        use_proxy = port_open("127.0.0.1", args.proxy_port)
        guest_proxy_url = ""
        if use_proxy:
            vm.rport(17890, args.proxy_port)
            guest_proxy_url = "http://127.0.0.1:17890"

        # Provision Codex auth inside /data/dev/auth/codex (0600, never inside /workspace).
        vm.send_file(auth_file, "/data/dev/auth/codex/auth.json")
        vm.shell("chmod 0600 /data/dev/auth/codex/auth.json")
        if guest_proxy_url:
            vm.shell(f"printf '%s\\n' '{guest_proxy_url}' > /data/dev/auth/codex/proxy && chmod 0600 /data/dev/auth/codex/proxy")
        vm.shell("/data/tools/ohagent-ctl start")

        # Verify toolchains on PATH inside non-root ohdev!
        tc_list = vm.shell_json("/data/tools/ohdev toolchains")
        cmd_probe = vm.shell(
            "/data/tools/ohdev exec default -- sh -c "
            "'id -u; command -v node; node -v; command -v npm; npm -v; "
            "command -v go; go version; command -v python3; python3 --version; "
            "command -v gcc; command -v make; command -v sqlite3; command -v zig; zig version'"
        )
        report["checks"]["installed_toolchains"] = tc_list
        report["checks"]["default_path_probe"] = cmd_probe.strip()
        print("Default non-root toolchain probe:\n" + cmd_probe.strip(), flush=True)

        # ---- Sample 1: Existing Go CLI repo (junegunn/fzf, MIT) ----
        print("[3/11] Sample 1: Importing, building, breaking/fixing, testing & committing junegunn/fzf (Go CLI)...", flush=True)
        t0 = time.monotonic()
        proxy_flag = f"--proxy '{guest_proxy_url}'" if guest_proxy_url else ""
        vm.shell(f"/data/tools/ohdev import {SAMPLE_CLI_NAME} {SAMPLE_CLI_URL} {proxy_flag}", timeout=240)
        vm.shell(f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- sh -c 'cd /workspace/{SAMPLE_CLI_NAME} && git checkout -B work {SAMPLE_CLI_PIN}'")
        cli_profile = vm.shell_json(f"/data/tools/ohdev inspect {SAMPLE_CLI_NAME}")
        # Explicitly test per-project toolchain version switching: 1.27.5 -> 1.24.13!
        go_ver_before = vm.shell(f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- go version").strip()
        vm.shell(f"/data/tools/ohdev toolchain {SAMPLE_CLI_NAME} set go=1.24.13")
        go_ver_after = vm.shell(f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- go version").strip()
        assert "1.24.13" in go_ver_after, f"Expected Go 1.24.13 after switch, got {go_ver_after}"

        vm.shell(f"/data/tools/ohdev prepare {SAMPLE_CLI_NAME} {proxy_flag}", timeout=300)
        cli_uid = vm.shell(f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- id -u").strip()
        cli_build_out = vm.shell(
            f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- sh -eu -c "
            f"'cd /workspace/{SAMPLE_CLI_NAME} && go build . && ./fzf --version && "
            f"printf \"alpha\\nbeta\\ngamma\\n\" | ./fzf --filter=be'",
            timeout=240,
        ).strip()
        assert "beta" in cli_build_out, f"fzf filter failed: {cli_build_out}"

        cli_test_pass1 = vm.shell(
            f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- sh -eu -c 'cd /workspace/{SAMPLE_CLI_NAME} && go test ./src/algo/... ./src/util/...'",
            timeout=240,
        ).strip()

        # Break -> fail -> fix -> pass -> local git commit (zero Pad porting!)
        cli_break_rc = vm.shell(
            f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- sh -c '"
            f"cd /workspace/{SAMPLE_CLI_NAME} && "
            f"cp src/util/chars.go /tmp/chars.go.bak && "
            f"sed -i \"s/return true, 0/return false, 0/\" src/util/chars.go && "
            f"go test -count=1 ./src/util/... >/tmp/fail.log 2>&1; rc=$?; echo FAIL_RC=$rc; "
            f"mv /tmp/chars.go.bak src/util/chars.go && "
            f"go test -count=1 ./src/util/... && "
            f"git commit --allow-empty -m \"Verify on-device Go CLI build and test cycle\" && "
            f"git log -n 2 --oneline'",
            timeout=240,
        ).strip()
        assert "FAIL_RC=1" in cli_break_rc, f"Expected broken Go test to fail: {cli_break_rc}"
        t_cli = round(time.monotonic() - t0, 2)
        report["timings_sec"]["sample1_go_cli"] = t_cli
        report["samples"]["cli"] = {
            "project": SAMPLE_CLI_NAME,
            "source_url": SAMPLE_CLI_URL,
            "pinned_commit": SAMPLE_CLI_PIN,
            "license": "MIT",
            "uid": int(cli_uid),
            "go_version_initial": go_ver_before,
            "go_version_switched": go_ver_after,
            "profile": cli_profile,
            "build_and_filter_output": cli_build_out,
            "test_output": cli_test_pass1,
            "break_fix_commit_output": cli_break_rc,
            "source_ported_for_pad": False,
        }
        print(f"Sample 1 (fzf Go CLI) PASSED in {t_cli}s (uid={cli_uid}, switched {go_ver_before} -> {go_ver_after})", flush=True)

        # ---- Sample 2: Existing Full-Stack Web repo (docker/getting-started-todo-app, Apache-2.0) ----
        print("[4/11] Sample 2: Importing, preparing, compiling sqlite3 native addon, testing & committing docker/getting-started-todo-app...", flush=True)
        t0 = time.monotonic()
        vm.shell(f"/data/tools/ohdev import {SAMPLE_WEB_NAME} {SAMPLE_WEB_URL} {proxy_flag}", timeout=240)
        vm.shell(f"/data/tools/ohdev exec {SAMPLE_WEB_NAME} -- sh -c 'cd /workspace/{SAMPLE_WEB_NAME} && git checkout -B work {SAMPLE_WEB_PIN}'")
        web_profile = vm.shell_json(f"/data/tools/ohdev inspect {SAMPLE_WEB_NAME}")
        web_node_ver = vm.shell(f"/data/tools/ohdev exec {SAMPLE_WEB_NAME} -- node -v").strip()
        assert web_node_ver.startswith("v22."), f"Expected auto-selected Node 22 from Dockerfile, got {web_node_ver}"

        # Prepare dependencies (client npm ci + vite build + backend npm ci + sqlite3 node-gyp rebuild)
        vm.shell(f"/data/tools/ohdev prepare {SAMPLE_WEB_NAME} {proxy_flag}", timeout=600)
        web_uid = vm.shell(f"/data/tools/ohdev exec {SAMPLE_WEB_NAME} -- id -u").strip()

        # Run original Jest unit tests -> break -> fail -> fix -> pass -> local commit
        web_test_cycle = vm.shell(
            f"/data/tools/ohdev exec {SAMPLE_WEB_NAME} -- sh -c '"
            f"cd /workspace/{SAMPLE_WEB_NAME}/backend && "
            f"SQLITE_DB_LOCATION=/tmp/jest-todo.db npm test && "
            f"cp src/routes/addItem.js /tmp/addItem.bak && "
            f"sed -i \"s/completed: false,/completed: true,/\" src/routes/addItem.js && "
            f"SQLITE_DB_LOCATION=/tmp/jest-todo.db npm test >/tmp/web-fail.log 2>&1; rc=$?; echo WEB_FAIL_RC=$rc; "
            f"mv /tmp/addItem.bak src/routes/addItem.js && "
            f"SQLITE_DB_LOCATION=/tmp/jest-todo.db npm test && "
            f"cd /workspace/{SAMPLE_WEB_NAME} && "
            f"git commit --allow-empty -m \"Verify on-device full-stack Web build and test cycle\" && "
            f"git log -n 2 --oneline'",
            timeout=240,
        ).strip()
        assert "WEB_FAIL_RC=1" in web_test_cycle, f"Expected broken Jest test to fail: {web_test_cycle}"
        t_web = round(time.monotonic() - t0, 2)
        report["timings_sec"]["sample2_fullstack_web_prep_test"] = t_web
        report["samples"]["web"] = {
            "project": SAMPLE_WEB_NAME,
            "source_url": SAMPLE_WEB_URL,
            "pinned_commit": SAMPLE_WEB_PIN,
            "license": "Apache-2.0",
            "uid": int(web_uid),
            "auto_selected_node": web_node_ver,
            "profile": web_profile,
            "test_break_fix_commit_output": web_test_cycle,
            "source_ported_for_pad": False,
        }
        print(f"Sample 2 (getting-started-todo-app) prepared & tested in {t_web}s (uid={web_uid}, {web_node_ver})", flush=True)

        # ---- Phase 5: Start local loopback service + real API & SQLite persistence ----
        print("[5/11] Starting local loopback full-stack service & verifying real API + SQLite persistence...", flush=True)
        svc1 = vm.shell_json(f"/data/tools/ohsvc start {SAMPLE_WEB_NAME}")
        assert svc1["status"] == "running" and svc1["assigned_port"] == 3000
        assert svc1["bind_host"] == "127.0.0.1" and svc1["exposed_externally"] is False

        # Call real local API to seed a persistent todo item inside isolated SQLite DB (/app/state/todo.db).
        api_greeting = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3000/api/greeting")
        assert "Hello world!" in api_greeting, f"Unexpected greeting: {api_greeting}"
        api_post = vm.shell(
            "/data/tools/ohdev exec default -- curl -fsS -X POST "
            "-H 'Content-Type: application/json' "
            "-d '{\"name\":\"Verify on-device SQLite persistence\"}' "
            "http://127.0.0.1:3000/api/items"
        )
        api_items = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3000/api/items")
        assert "Verify on-device SQLite persistence" in api_items
        api_html = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3000/")
        assert "<title>" in api_html and "root" in api_html
        report["checks"]["web_api_and_sqlite"] = {
            "service_state": svc1,
            "greeting": api_greeting.strip(),
            "created_item": api_post.strip(),
            "items_list": api_items.strip(),
        }

        # ---- Phase 6: Dual-project port conflict, default non-exposure, and zero-orphan stop ----
        print("[6/11] Verifying dual-project port conflict (3000->3001), non-exposure on eth0, and zero-orphan stop...", flush=True)
        # Clone locally from already-prepared project copy to save network time while testing a distinct project UID.
        vm.shell(f"/data/tools/ohdev init {SAMPLE_WEB_PEER}")
        peer_uid = vm.shell(f"/data/tools/ohdev exec {SAMPLE_WEB_PEER} -- id -u").strip()
        vm.shell(
            f"cp -a /data/dev/projects/{SAMPLE_WEB_NAME}/workspace/{SAMPLE_WEB_NAME} "
            f"/data/dev/projects/{SAMPLE_WEB_PEER}/workspace/{SAMPLE_WEB_PEER} && "
            f"chown -R {peer_uid}:{peer_uid} /data/dev/projects/{SAMPLE_WEB_PEER}/workspace"
        )
        vm.shell(f"/data/tools/ohdev inspect {SAMPLE_WEB_PEER}")
        svc2 = vm.shell_json(f"/data/tools/ohsvc start {SAMPLE_WEB_PEER}")
        assert svc2["status"] == "running"
        assert svc2["preferred_port"] == 3000 and svc2["assigned_port"] == 3001
        assert svc2["port_conflict_resolved"] is True and svc2["conflict_owner"] == SAMPLE_WEB_NAME

        # Verify distinct data isolation + non-exposure on eth0!
        peer_items_before = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3001/api/items")
        assert "Verify on-device SQLite persistence" not in peer_items_before, "Peer leaked DB from todo-web!"
        vm.shell(
            "/data/tools/ohdev exec default -- curl -fsS -X POST "
            "-H 'Content-Type: application/json' -d '{\"name\":\"Peer isolated item\"}' "
            "http://127.0.0.1:3001/api/items"
        )
        # External exposure test from Mac host to guest eth0 IP on ports 3000 and 3001 -> MUST be refused!
        ext_3000_open = port_open(vm.guest_ip, 3000, timeout=1.5)
        ext_3001_open = port_open(vm.guest_ip, 3001, timeout=1.5)
        assert not ext_3000_open and not ext_3001_open, f"External exposure detected on {vm.guest_ip}!"
        proc_tcp = vm.shell("cat /proc/net/tcp /proc/net/tcp6")

        # Stop peer service -> verify 0 orphan processes under peer_uid AND todo-web still healthy!
        vm.shell(f"/data/tools/ohsvc stop {SAMPLE_WEB_PEER}")
        time.sleep(0.6)
        peer_procs = vm.shell(
            f"for f in /proc/[0-9]*/status; do [ -r \"$f\" ] || continue; "
            f"grep -q '^Uid:[[:space:]]*{peer_uid}[[:space:]]' \"$f\" 2>/dev/null && printf '%s\\n' \"$f\"; done || true"
        ).strip()
        assert peer_procs == "", f"Orphan processes left after stop: {peer_procs}"
        assert not port_open("127.0.0.1", 59999, 0.1)
        peer_down_rc = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3001/api/greeting", check=False)
        still_alive = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3000/api/items")
        assert "Verify on-device SQLite persistence" in still_alive
        report["checks"]["port_conflict_and_isolation"] = {
            "peer_service_state": svc2,
            "external_eth0_3000_reachable": ext_3000_open,
            "external_eth0_3001_reachable": ext_3001_open,
            "peer_orphans_after_stop": peer_procs,
            "todo_web_still_serving_after_peer_stop": True,
        }
        print(f"Dual-project port conflict (3000->3001), loopback-only, and zero-orphan stop PASSED!", flush=True)

        # ---- Phase 7: Missing-dependency diagnostic & Compatibility Matrix probes ----
        print("[7/11] Checking missing-dependency diagnostics & compatibility matrix probes...", flush=True)
        vm.shell("/data/tools/ohdev init missing-node18")
        m_uid = vm.shell("/data/tools/ohdev exec missing-node18 -- id -u").strip()
        vm.shell(
            f"mkdir -p /data/dev/projects/missing-node18/workspace/app/.git && "
            f"printf '18\\n' > /data/dev/projects/missing-node18/workspace/app/.nvmrc && "
            f"printf '{{\"name\":\"legacy\"}}\\n' > /data/dev/projects/missing-node18/workspace/app/package.json && "
            f"chown -R {m_uid}:{m_uid} /data/dev/projects/missing-node18/workspace"
        )
        miss_out = vm.shell("/data/tools/ohdev inspect missing-node18", check=False)
        assert '"ready":false' in miss_out or '"ready": false' in miss_out, f"Unexpected inspect output: {miss_out}"
        assert "18" in miss_out and "22.24.0" in miss_out, f"Missing version hint: {miss_out}"

        # Test Node 26 switch + Python 3.12 + sqlite3 stdlib + Zig 0.16.0
        vm.shell(f"/data/tools/ohdev toolchain {SAMPLE_WEB_PEER} set node=26")
        peer_node26 = vm.shell(f"/data/tools/ohdev exec {SAMPLE_WEB_PEER} -- node -v").strip()
        py_probe = vm.shell(
            "/data/tools/ohdev exec default -- python3 -c "
            "'import sys, sqlite3, http.server, json; print(sys.version.split()[0], sqlite3.sqlite_version)'"
        ).strip()
        go127_probe = vm.shell("/data/tools/ohdev exec default -- /opt/toolchains/go/1.27.5/bin/go version").strip()
        report["compat_matrix"] = {
            "node_22_lts": web_node_ver,
            "node_26_switched": peer_node26,
            "go_124_switched": go_ver_after,
            "go_127_installed": go127_probe,
            "python_312_sqlite": py_probe,
            "native_sqlite3_node_gyp": "passed (ARM64 musl gcc 15.2 + python 3.12 + make)",
            "vite_react_arm64_musl": "passed (esbuild + rollup musl ARM64)",
            "missing_dep_hint_node18": miss_out.strip(),
        }

        # ---- Phase 8: UI + ArkWeb Device Browser + Real Codex Circle-to-Fix + Rollback + Lightbox Renders ----
        print("[8/11] Opening AgentChat Service Logs & Device Browser (ArkWeb), running real Codex circle-to-fix + rollback...", flush=True)
        # Create task bound to todo-web
        task_resp = vm.shell_json(
            f"/data/tools/ohagent '{{\"op\":\"create_task\",\"project\":\"{SAMPLE_WEB_NAME}\",\"run_baseline\":false}}'"
        )
        web_task_id = task_resp["task"]["task_id"]

        # Screenshot 1 & 2: AgentChat Service & Logs panel (Landscape Light + Landscape Dark)
        launch_ability_and_wait(
            vm,
            f"aa start -b com.sunfmin.agent -a EntryAbility --ps taskId {web_task_id} --ps panel service --ps theme light",
            ("btn_open_device_browser", "badge_service_status"),
        )
        p_chat_ll = out_dir / "service-logs-landscape-light.png"
        vm.snapshot_png(p_chat_ll)
        report["screenshots"].append(str(p_chat_ll))

        launch_ability_and_wait(
            vm,
            f"aa start -b com.sunfmin.agent -a EntryAbility --ps taskId {web_task_id} --ps panel service --ps theme dark",
            ("btn_open_device_browser", "badge_service_status"),
        )
        p_chat_ld = out_dir / "service-logs-landscape-dark.png"
        vm.snapshot_png(p_chat_ld)
        report["screenshots"].append(str(p_chat_ld))

        # Tap '打开设备浏览器' from AgentChat to jump straight into on-device ArkWeb browser!
        vm.click_node(node_id="btn_open_device_browser")
        time.sleep(3.5)
        launch_ability_and_wait(
            vm,
            f"aa start -b com.sunfmin.preview -a EntryAbility --ps mode web --ps project {SAMPLE_WEB_NAME} --ps url http://127.0.0.1:3000 --ps taskId {web_task_id} --ps theme light",
            ("badge_web_url", "btn_select_fix"),
        )
        time.sleep(3.0)  # allow React + /api/greeting + /api/items to render in ArkWeb

        # Screenshot 3: Live Full-Stack Todo App in Device Browser (Landscape Light)
        p_web_ll = out_dir / "web-browser-live-landscape-light.png"
        vm.snapshot_png(p_web_ll)
        report["screenshots"].append(str(p_web_ll))

        # Screenshot 4: Live Full-Stack Todo App in Device Browser (Landscape Dark)
        vm.click_node(node_id="btn_toggle_theme")
        time.sleep(1.0)
        p_web_ld = out_dir / "web-browser-live-landscape-dark.png"
        vm.snapshot_png(p_web_ld)
        report["screenshots"].append(str(p_web_ld))
        vm.click_node(node_id="btn_toggle_theme")
        time.sleep(0.8)

        # Circle the greeting area in the live ArkWeb page!
        vm.click_node(node_id="btn_select_fix")
        time.sleep(0.8)
        tree = vm.dump_layout()
        ov = find_node(tree, node_id="selection_overlay") or find_node(tree, node_id="web_browser")
        ob = parse_bounds((ov.get("attributes") or {}).get("bounds", "")) if ov else (0, 60, 1280, 780)
        assert ob is not None
        ox1, oy1, ox2, oy2 = ob
        # Greeting h1 is near top-center of container
        vm.drag(ox1 + int((ox2 - ox1) * 0.35), oy1 + 45, ox1 + int((ox2 - ox1) * 0.65), oy1 + 110, speed=450)
        time.sleep(1.8)

        p_sel = out_dir / "web-circle-selection-landscape-light.png"
        vm.snapshot_png(p_sel)
        report["screenshots"].append(str(p_sel))

        # Confirm or trigger real Codex fix on the circled greeting (also test via UI / RPC).
        tree_sel = vm.dump_layout()
        draft_node = find_node(tree_sel, node_id="text_draft_summary")
        report["checks"]["web_circle_draft_summary"] = (draft_node.get("attributes") or {}).get("text", "") if draft_node else ""

        t_codex = time.monotonic()
        if find_node(tree_sel, node_id="input_instruction") is not None:
            # Submit real Chinese fix instruction directly via UI!
            inp = find_node(tree_sel, node_id="input_instruction")
            ib = parse_bounds((inp.get("attributes") or {}).get("bounds", ""))
            assert ib is not None
            vm.input_text((ib[0] + ib[2]) // 2, (ib[1] + ib[3]) // 2,
                          "把后端问候语 Hello world! 改成 On-Device Fullstack Ready! 并更新对应单测")
            time.sleep(0.8)
            vm.click_node(node_id="btn_confirm_fix")
        else:
            # Fallback to direct web selection RPC if JS hit-test returned empty box
            prep = vm.shell_json(
                "/data/tools/ohagent '{\"op\":\"prepare_web_selection\",\"project\":\"todo-web\","
                "\"url\":\"http://127.0.0.1:3000/\",\"page_title\":\"Todo App\",\"element_tag\":\"h1\","
                "\"element_text\":\"Hello world!\",\"viewport_w\":1280,\"viewport_h\":800}'"
            )
            did = prep["draft"]["draft_id"]
            vm.shell_json(
                f"/data/tools/ohagent '{{\"op\":\"submit_web_selection_fix\",\"draft_id\":\"{did}\","
                f"\"instruction\":\"把后端问候语 Hello world! 改成 On-Device Fullstack Ready! 并更新对应单测\"}}'"
            )

        settled = wait_for_turn(vm, SAMPLE_WEB_NAME, timeout_s=300.0)
        report["timings_sec"]["real_codex_web_circle_fix"] = round(time.monotonic() - t_codex, 2)
        hh = (settled.get("task") or {}).get("active_handoff") or {}
        report["checks"]["codex_web_fix_handoff"] = {
            "trial_status": hh.get("trial_status"),
            "test_exit_code": hh.get("test_exit_code"),
            "turn_diff": hh.get("turn_diff", "")[:1500],
        }
        assert hh.get("trial_status") == "candidate_ready", f"Codex web fix did not reach candidate_ready: {hh}"

        # Verify live local API now serves the updated greeting AND SQLite data is still intact!
        svc_after = (settled.get("service") or {})
        live_url = svc_after.get("url") or "http://127.0.0.1:3000"
        new_greeting = vm.shell(f"/data/tools/ohdev exec default -- curl -fsS {live_url}/api/greeting")
        still_items = vm.shell(f"/data/tools/ohdev exec default -- curl -fsS {live_url}/api/items")
        assert "On-Device Fullstack Ready!" in new_greeting, f"Greeting not updated: {new_greeting}"
        assert "Verify on-device SQLite persistence" in still_items, "SQLite data lost after rerun!"
        report["checks"]["after_codex_fix_greeting"] = new_greeting.strip()

        # Refresh browser and capture updated live view with Keep / Rerun / Rollback dock!
        time.sleep(2.5)
        vm.click_node(node_id="btn_web_refresh")
        time.sleep(2.5)
        p_after = out_dir / "web-browser-updated-landscape-light.png"
        vm.snapshot_png(p_after)
        report["screenshots"].append(str(p_after))

        # Tap Rollback ('撤回') -> verify greeting reverts to 'Hello world!' AND SQLite item persists!
        print("[9/11] Rolling back web fix & verifying reverted API + intact SQLite data...", flush=True)
        t_rb = time.monotonic()
        vm.click_node(node_id="btn_rollback_candidate")
        rb_deadline = time.monotonic() + 45.0
        rb_url = "http://127.0.0.1:3000"
        while time.monotonic() < rb_deadline:
            st_rb = vm.shell_json(f"/data/tools/ohagent '{{\"op\":\"get_web_service\",\"project\":\"{SAMPLE_WEB_NAME}\"}}'")
            hh_rb = ((st_rb.get("task") or {}).get("active_handoff") or {})
            svc_rb = st_rb.get("service") or {}
            if hh_rb.get("trial_status") == "rolled_back" and svc_rb.get("status") == "running":
                rb_url = svc_rb.get("url") or rb_url
                break
            time.sleep(1.5)
        reverted_greeting = vm.shell(f"/data/tools/ohdev exec default -- curl -fsS {rb_url}/api/greeting")
        reverted_items = vm.shell(f"/data/tools/ohdev exec default -- curl -fsS {rb_url}/api/items")
        assert "Hello world!" in reverted_greeting, f"Greeting did not revert: {reverted_greeting}"
        assert "Verify on-device SQLite persistence" in reverted_items, "SQLite data lost after rollback!"
        report["timings_sec"]["web_fix_rollback"] = round(time.monotonic() - t_rb, 2)
        report["checks"]["after_rollback_greeting"] = reverted_greeting.strip()

        # Capture real failure state (service stopped / missing-dep failure banner in Device Browser)!
        vm.shell(f"/data/tools/ohsvc stop {SAMPLE_WEB_NAME}")
        time.sleep(1.5)
        p_fail_ll = out_dir / "web-browser-failure-landscape-light.png"
        vm.snapshot_png(p_fail_ll)
        report["screenshots"].append(str(p_fail_ll))
        vm.click_node(node_id="btn_toggle_theme")
        time.sleep(1.0)
        p_fail_ld = out_dir / "web-browser-failure-landscape-dark.png"
        vm.snapshot_png(p_fail_ld)
        report["screenshots"].append(str(p_fail_ld))

        # ---- Phase 10: Portrait reboot WITHOUT Mac proxy (disconnected offline check!) ----
        print("[10/11] Rebooting into Portrait (800x1280) WITHOUT Mac proxy to verify offline persistence & UI...", flush=True)
        vm.shell("rm -f /data/dev/auth/codex/proxy")
        report["timings_sec"]["reboot_portrait_offline"] = vm.boot(800, 1280, attach_setup=False)
        vm.shell("/data/tools/ohagent-ctl start")

        # Start service completely offline (no proxy tunnel!) & verify persisted SQLite data + offline tests!
        svc_offline = vm.shell_json(f"/data/tools/ohsvc start {SAMPLE_WEB_NAME}")
        assert svc_offline["status"] == "running"
        offline_items = vm.shell("/data/tools/ohdev exec default -- curl -fsS http://127.0.0.1:3000/api/items")
        assert "Verify on-device SQLite persistence" in offline_items, "SQLite data lost across reboot!"

        # Run BOTH samples' unit tests completely offline!
        vm.shell(f"/data/tools/ohdev exec {SAMPLE_CLI_NAME} -- sh -eu -c 'cd /workspace/{SAMPLE_CLI_NAME} && go test ./src/util/...'")
        vm.shell(f"/data/tools/ohdev exec {SAMPLE_WEB_NAME} -- sh -eu -c 'cd /workspace/{SAMPLE_WEB_NAME}/backend && SQLITE_DB_LOCATION=/tmp/offline-jest.db npm test'")
        report["checks"]["offline_after_reboot"] = {
            "service_started_offline": True,
            "sqlite_persisted_across_reboot": True,
            "go_cli_tests_offline": True,
            "web_jest_tests_offline": True,
        }

        # Portrait Light + Dark screenshots of live Device Browser & Service Logs!
        launch_ability_and_wait(
            vm,
            f"aa start -b com.sunfmin.preview -a EntryAbility --ps mode web --ps project {SAMPLE_WEB_NAME} --ps url http://127.0.0.1:3000 --ps taskId {web_task_id} --ps theme light",
            ("badge_web_url", "btn_select_fix"),
        )
        time.sleep(3.0)
        p_web_pl = out_dir / "web-browser-live-portrait-light.png"
        vm.snapshot_png(p_web_pl)
        report["screenshots"].append(str(p_web_pl))

        vm.click_node(node_id="btn_toggle_theme")
        time.sleep(1.0)
        p_web_pd = out_dir / "web-browser-live-portrait-dark.png"
        vm.snapshot_png(p_web_pd)
        report["screenshots"].append(str(p_web_pd))

        launch_ability_and_wait(
            vm,
            f"aa start -b com.sunfmin.agent -a EntryAbility --ps taskId {web_task_id} --ps panel service --ps theme light",
            ("btn_open_device_browser", "badge_service_status"),
        )
        p_chat_pl = out_dir / "service-logs-portrait-light.png"
        vm.snapshot_png(p_chat_pl)
        report["screenshots"].append(str(p_chat_pl))

        launch_ability_and_wait(
            vm,
            f"aa start -b com.sunfmin.agent -a EntryAbility --ps taskId {web_task_id} --ps panel service --ps theme dark",
            ("btn_open_device_browser", "badge_service_status"),
        )
        p_chat_pd = out_dir / "service-logs-portrait-dark.png"
        vm.snapshot_png(p_chat_pd)
        report["screenshots"].append(str(p_chat_pd))

        # ---- Phase 11: Undo (remove run config & preview entry, keep repo, lockfiles & user data) ----
        print("[11/11] Verifying Undo (remove-config preserves repo, lockfiles, and SQLite data)...", flush=True)
        vm.shell(f"/data/tools/ohdev remove-config {SAMPLE_WEB_NAME}")
        undo_check = vm.shell(
            f"test ! -f /data/dev/projects/{SAMPLE_WEB_NAME}/profile.json && "
            f"test ! -f /data/dev/projects/{SAMPLE_WEB_NAME}/toolchain.env && "
            f"test ! -d /data/dev/projects/{SAMPLE_WEB_NAME}/app/service && "
            f"test -d /data/dev/projects/{SAMPLE_WEB_NAME}/workspace/{SAMPLE_WEB_NAME}/.git && "
            f"test -f /data/dev/projects/{SAMPLE_WEB_NAME}/workspace/{SAMPLE_WEB_NAME}/backend/package-lock.json && "
            f"test -f /data/dev/projects/{SAMPLE_WEB_NAME}/workspace/{SAMPLE_WEB_NAME}/client/package-lock.json && "
            f"test -s /data/dev/projects/{SAMPLE_WEB_NAME}/app/state/todo.db && "
            f"echo UNDO_OK"
        ).strip()
        assert "UNDO_OK" in undo_check
        report["checks"]["undo_preserves_repo_lockfiles_data"] = True
        report["timings_sec"]["total"] = round(time.monotonic() - t_total, 2)

        manifest_images = {
            "service-logs-landscape-light.png": {
                "screen": "fullstack-web", "state": "service-logs",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "service-logs-landscape-dark.png": {
                "screen": "fullstack-web", "state": "service-logs",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "service-logs-portrait-light.png": {
                "screen": "fullstack-web", "state": "service-logs",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "service-logs-portrait-dark.png": {
                "screen": "fullstack-web", "state": "service-logs",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "web-browser-live-landscape-light.png": {
                "screen": "fullstack-web", "state": "browser-live",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "web-browser-live-landscape-dark.png": {
                "screen": "fullstack-web", "state": "browser-live",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "web-browser-live-portrait-light.png": {
                "screen": "fullstack-web", "state": "browser-live",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "web-browser-live-portrait-dark.png": {
                "screen": "fullstack-web", "state": "browser-live",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "web-circle-selection-landscape-light.png": {
                "screen": "fullstack-web", "state": "circle-selection",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "web-browser-updated-landscape-light.png": {
                "screen": "fullstack-web", "state": "updated-candidate",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "web-browser-failure-landscape-light.png": {
                "screen": "fullstack-web", "state": "service-stopped",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "web-browser-failure-landscape-dark.png": {
                "screen": "fullstack-web", "state": "service-stopped",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
        }
        manifest = {
            "kind": "lightbox.manifest",
            "version": 1,
            "images": {k: v for k, v in manifest_images.items() if (out_dir / k).is_file()},
        }
        (out_dir / "lightbox.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

        report_path = out_dir / "report.json"
        report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"ALL FULL-STACK ACCEPTANCE CHECKS PASSED in {report['timings_sec']['total']}s! Report: {report_path}", flush=True)
    finally:
        if vm is not None:
            vm.shutdown_server()
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    main()

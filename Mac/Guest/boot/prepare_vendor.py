#!/usr/bin/env python3
"""Build a reproducible OpenHarmony vendor image with native init cold-boot hook.

Installs /vendor/etc/init/ohdev_boot.cfg and static ARM64 /vendor/bin/ohdev-boot into
a copy of stock vendor.img (or vendor-audio.img) without touching the original image.
Undo: boot the original vendor.img or vendor-audio.img; /data/dev/projects and apps stay intact.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import time

HERE = Path(__file__).resolve().parent
GUEST_DIR = HERE.parent
MAC_DIR = GUEST_DIR.parent
REPO_ROOT = MAC_DIR.parent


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


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def pad_to_512(path: Path) -> None:
    sz = path.stat().st_size
    rem = sz % 512
    if rem:
        with path.open("ab") as f:
            f.write(b"\0" * (512 - rem))


def validate_init_cfg(cfg_path: Path) -> dict:
    """Offline schema check for ohdev_boot.cfg."""
    data = json.loads(cfg_path.read_text(encoding="utf-8"))
    if not isinstance(data.get("jobs"), list) or not isinstance(data.get("services"), list):
        raise ValueError("ohdev_boot.cfg must contain jobs and services lists")
    has_boot_job = any(
        j.get("condition") == "bootevent.boot.completed=true"
        and "start ohdev_boot" in (j.get("cmds") or [])
        for j in data["jobs"]
    )
    if not has_boot_job:
        raise ValueError("ohdev_boot.cfg missing bootevent.boot.completed=true job starting ohdev_boot")
    svcs = [s for s in data["services"] if s.get("name") == "ohdev_boot"]
    if len(svcs) != 1:
        raise ValueError("ohdev_boot.cfg must define exactly one ohdev_boot service")
    if svcs[0].get("path") != ["/vendor/bin/ohdev-boot"]:
        raise ValueError("ohdev_boot service must invoke /vendor/bin/ohdev-boot")
    if svcs[0].get("once") != 1:
        raise ValueError("ohdev_boot service must set once=1 so factory images exit cleanly")
    if svcs[0].get("sandbox") != 0:
        raise ValueError("ohdev_boot service must set sandbox=0 so /data/dev and /system/bin/sh are visible")
    caps = set(svcs[0].get("caps") or [])
    for req in ("SYS_ADMIN", "SYS_CHROOT", "SETUID", "SETGID"):
        if req not in caps:
            raise ValueError(f"ohdev_boot service missing required capability {req} for ohdev-enter isolation")
    return data


def build_ohdev_boot_bin(out_bin: Path) -> None:
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "zig",
            "cc",
            "-target",
            "aarch64-linux-musl",
            "-static",
            "-O2",
            "-s",
            "-Wall",
            "-Wextra",
            "-Werror",
            str(HERE / "ohdev-boot.c"),
            "-o",
            str(out_bin),
        ],
        check=True,
    )


def locate_images_dir(explicit: str | None) -> Path:
    cands = []
    if explicit:
        cands.append(Path(explicit))
    cands.append(find_main_repo() / "build/oniro/img/images")
    cands.append(REPO_ROOT / "build/oniro/img/images")
    for d in cands:
        if (d / "Image").is_file() and (d / "vendor.img").is_file():
            return d
    raise SystemExit("Oniro ARM64 images not found; pass --images-dir")


def pack_payload_tar(boot_bin: Path, cfg_file: Path, out_tar: Path) -> None:
    with tarfile.open(out_tar, "w", format=tarfile.PAX_FORMAT) as tf:
        ti_bin = tf.gettarinfo(str(boot_bin), arcname="ohdev-boot")
        ti_bin.uid = ti_bin.gid = 0
        ti_bin.mode = 0o755
        with boot_bin.open("rb") as f:
            tf.addfile(ti_bin, f)

        ti_cfg = tf.gettarinfo(str(cfg_file), arcname="ohdev_boot.cfg")
        ti_cfg.uid = ti_cfg.gid = 0
        ti_cfg.mode = 0o644
        with cfg_file.open("rb") as f:
            tf.addfile(ti_cfg, f)
    pad_to_512(out_tar)


def prepare_vendor_image(images_dir: Path, base_vendor: Path, output_path: Path, ohvz_bin: Path) -> Path:
    cfg_path = HERE / "ohdev_boot.cfg"
    validate_init_cfg(cfg_path)
    if not ohvz_bin.is_file():
        raise SystemExit(f"ohvz launcher missing at {ohvz_bin}; run scripts/build-launcher.sh first")

    output_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ohdev-vendor-") as tmp:
        t = Path(tmp)
        boot_bin = t / "ohdev-boot"
        build_ohdev_boot_bin(boot_bin)
        payload_tar = t / "payload.tar"
        pack_payload_tar(boot_bin, cfg_path, payload_tar)

        target_vendor = t / "vendor-target.img"
        shutil.copyfile(base_vendor, target_vendor)
        pad_to_512(target_vendor)

        for img in ("updater.img", "userdata.img"):
            dst = t / img
            subprocess.run(["cp", "-c", str(images_dir / img), str(dst)], check=True)
            pad_to_512(dst)

        cmdline = (
            "loglevel=3 console=hvc0 panic=5 init=init root=/dev/ram0 rw "
            "ohos.boot.hardware=emulator ohos.boot.timeout_ratio=1 ohos.boot.appfreeze_ratio=1000 "
            "ohos.required_mount.system=/dev/block/vdb@/usr@ext4@ro,barrier=1@wait,required "
            "ohos.required_mount.vendor=/dev/block/vdc@/vendor@ext4@ro,barrier=1@wait,required "
            "ohos.required_mount.misc=/dev/block/vda@/misc@none@none=@wait,required"
        )
        # Disks: vda=updater, vdb=system(ro), vdc=stock vendor(ro), vdd=userdata,
        #        vde=target vendor copy(rw), vdf=payload tar(ro).
        cmd = [
            str(ohvz_bin),
            "--kernel", str(images_dir / "Image"),
            "--initrd", str(images_dir / "ramdisk.img"),
            "--disk", str(t / "updater.img"),
            "--disk-ro", str(images_dir / "system.img"),
            "--disk-ro", str(images_dir / "vendor.img"),
            "--disk", str(t / "userdata.img"),
            "--disk", str(target_vendor),
            "--disk-ro", str(payload_tar),
            "--cpus", "2",
            "--mem", "1024",
            "--cmdline", cmdline,
        ]
        log_path = t / "console.log"
        r_fd, w_fd = os.pipe()
        with log_path.open("wb") as lp:
            proc = subprocess.Popen(cmd, stdin=r_fd, stdout=lp, stderr=subprocess.STDOUT)
        os.close(r_fd)
        try:
            ready = False
            for _ in range(40):
                os.write(w_fd, b"\nprintf 'VPREP_%s\\n' READY\n")
                time.sleep(0.4)
                if "VPREP_READY" in log_path.read_text(errors="ignore"):
                    ready = True
                    break
            if not ready:
                raise RuntimeError("disposable provisioning VM did not reach shell")

            provision_cmd = (
                "\nset +o emacs\n"
                "mkdir -p /data/local/tmp/vp /data/local/tmp/vmnt && "
                "tar -xf /dev/block/vdf -C /data/local/tmp/vp && "
                "mount -t ext4 /dev/block/vde /data/local/tmp/vmnt && "
                "cp /data/local/tmp/vp/ohdev-boot /data/local/tmp/vmnt/bin/ohdev-boot && "
                "cp /data/local/tmp/vp/ohdev_boot.cfg /data/local/tmp/vmnt/etc/init/ohdev_boot.cfg && "
                "chown 0:2000 /data/local/tmp/vmnt/bin/ohdev-boot && "
                "chmod 0755 /data/local/tmp/vmnt/bin/ohdev-boot && "
                "chown 0:0 /data/local/tmp/vmnt/etc/init/ohdev_boot.cfg && "
                "chmod 0644 /data/local/tmp/vmnt/etc/init/ohdev_boot.cfg && "
                "sync && umount /data/local/tmp/vmnt && sync && "
                "printf 'VPREP_%s_OK\\n' DONE\n"
            )
            os.write(w_fd, provision_cmd.encode())
            ok = False
            for _ in range(50):
                time.sleep(0.3)
                txt = log_path.read_text(errors="ignore")
                if "VPREP_DONE_OK" in txt:
                    ok = True
                    break
            if not ok:
                raise RuntimeError("vendor provisioning failed:\n" + log_path.read_text(errors="ignore")[-2000:])
            os.write(w_fd, b"\nsync; poweroff -f\n")
            proc.wait(timeout=10)
        finally:
            try:
                os.close(w_fd)
            except OSError:
                pass
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)

        tmp_out = output_path.with_suffix(output_path.suffix + ".tmp")
        shutil.copyfile(target_vendor, tmp_out)
        tmp_out.replace(output_path)

    print(f"prepared {output_path} (sha256={sha256_file(output_path)[:16]})")
    return output_path


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="directory with Image, ramdisk.img, system.img, vendor.img, updater.img, userdata.img")
    parser.add_argument("--base-vendor", help="base vendor image to clone (defaults to <images-dir>/vendor.img; may also be vendor-audio.img)")
    parser.add_argument("--output", default=str(MAC_DIR / ".build/boot/vendor-autonomous.img"))
    parser.add_argument("--ohvz", default=str(REPO_ROOT / ".build/release/ohvz"))
    args = parser.parse_args()

    images_dir = locate_images_dir(args.images_dir)
    base_vendor = Path(args.base_vendor).resolve() if args.base_vendor else (images_dir / "vendor.img")
    prepare_vendor_image(images_dir, base_vendor, Path(args.output).resolve(), Path(args.ohvz).resolve())


if __name__ == "__main__":
    main()

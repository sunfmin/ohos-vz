#!/usr/bin/env python3
"""Reproducibly cross-compile static ARM64 (aarch64-linux-musl) OpenHarmony 7.0 `hdc`.

Sources:
- Apache-2.0 OpenHarmony `developtools_hdc` (tag OpenHarmony-v7.0-Release)
- MulanPSL-2.0 OpenHarmony `third_party_bounds_checking_function` (tag OpenHarmony-v7.0-Release)
- Pinned Alpine edge aarch64 static libraries (`libuv-static`, `lz4-static`, `openssl-libs-static`,
  plus headers from `libuv-dev`, `lz4-dev`, `openssl-dev`, `libusb-dev`).

USB host polling is satisfied by a minimal TCP-only libusb stub so the on-device loopback
client connects strictly over `127.0.0.1:55555` (`hdcd`) without probing `/dev/bus/usb` or
requiring netlink/udev access inside `ohdev` or Ghostty.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

OPENHARMONY_TAG = "OpenHarmony-v7.0-Release"

SRC_ARCHIVES = {
    "developtools_hdc-v7.0.tar.gz": (
        f"https://github.com/openharmony/developtools_hdc/archive/refs/tags/{OPENHARMONY_TAG}.tar.gz",
        "942d2f3126a09f1db85f98a14efc882ea5eab01f16a4ddb4afd0783d387235ae",
    ),
    "bounds_checking_function-v7.0.tar.gz": (
        f"https://github.com/openharmony/third_party_bounds_checking_function/archive/refs/tags/{OPENHARMONY_TAG}.tar.gz",
        "7e84a51f6b31bda31a8cb19cd7115e924c8938d229d7302eb8846efe5fecbc98",
    ),
    "lz4-v7.0.tar.gz": (
        f"https://github.com/openharmony/third_party_lz4/archive/refs/tags/{OPENHARMONY_TAG}.tar.gz",
        "704efbcfe6b923e3e33e8e2c5949a533b95fd5a8b74819623b15ad0eb4ea3fd6",
    ),
}

ALPINE_BUILD_PKGS = (
    "libuv-dev",
    "libuv-static",
    "openssl-dev",
    "openssl-libs-static",
    "libusb-dev",
)

HDC_COMMON_SOURCES = (
    "src/common/async_cmd.cpp",
    "src/common/auth.cpp",
    "src/common/base.cpp",
    "src/common/channel.cpp",
    "src/common/circle_buffer.cpp",
    "src/common/compress.cpp",
    "src/common/decompress.cpp",
    "src/common/entry.cpp",
    "src/common/hdc_statistic_reporter.cpp",
    "src/common/file.cpp",
    "src/common/file_descriptor.cpp",
    "src/common/forward.cpp",
    "src/common/header.cpp",
    "src/common/heartbeat.cpp",
    "src/common/memory_pool.cpp",
    "src/common/server_cmd_log.cpp",
    "src/common/session.cpp",
    "src/common/hdc_ssl.cpp",
    "src/common/task.cpp",
    "src/common/tcp.cpp",
    "src/common/tlv.cpp",
    "src/common/transfer.cpp",
    "src/common/uart.cpp",
    "src/common/usb.cpp",
    "src/common/uv_status.cpp",
)

HDC_HOST_SOURCES = (
    "src/host/client.cpp",
    "src/host/host_app.cpp",
    "src/host/host_forward.cpp",
    "src/host/host_shell_option.cpp",
    "src/host/host_ssl.cpp",
    "src/host/host_tcp.cpp",
    "src/host/host_uart.cpp",
    "src/host/host_unity.cpp",
    "src/host/host_updater.cpp",
    "src/host/host_usb.cpp",
    "src/host/main.cpp",
    "src/host/runtime_config.cpp",
    "src/host/server.cpp",
    "src/host/server_for_client.cpp",
    "src/host/subserver/process_handle.cpp",
    "src/host/subserver/process_handle_unix.cpp",
    "src/host/subserver/file_lock_util.cpp",
    "src/host/subserver/file_lock_util_unix.cpp",
    "src/host/subserver/subserver_process_info.cpp",
    "src/host/subserver/subserver_manager.cpp",
    "src/host/translate.cpp",
)

LIBUSB_STUB_C = r"""
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <libusb-1.0/libusb.h>

static int g_dummy_ctx = 1;
static libusb_device *g_empty_list[1] = { NULL };

int libusb_init(libusb_context **ctx) {
    if (ctx) *ctx = (libusb_context *)&g_dummy_ctx;
    return LIBUSB_SUCCESS;
}

void libusb_exit(libusb_context *ctx) {
    (void)ctx;
}

int libusb_set_option(libusb_context *ctx, enum libusb_option option, ...) {
    (void)ctx;
    (void)option;
    return LIBUSB_SUCCESS;
}

void libusb_set_log_cb(libusb_context *ctx, libusb_log_cb cb, int mode) {
    (void)ctx;
    (void)cb;
    (void)mode;
}

ssize_t libusb_get_device_list(libusb_context *ctx, libusb_device ***list) {
    (void)ctx;
    if (list) *list = g_empty_list;
    return 0;
}

void libusb_free_device_list(libusb_device **list, int unref_devices) {
    (void)list;
    (void)unref_devices;
}

int libusb_handle_events_timeout(libusb_context *ctx, struct timeval *tv) {
    (void)ctx;
    (void)tv;
    return LIBUSB_SUCCESS;
}

uint8_t libusb_get_bus_number(libusb_device *dev) { (void)dev; return 0; }
uint8_t libusb_get_device_address(libusb_device *dev) { (void)dev; return 0; }
libusb_device *libusb_ref_device(libusb_device *dev) { return dev; }
void libusb_unref_device(libusb_device *dev) { (void)dev; }

int libusb_get_device_descriptor(libusb_device *dev, struct libusb_device_descriptor *desc) {
    (void)dev; (void)desc; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_get_active_config_descriptor(libusb_device *dev, struct libusb_config_descriptor **config) {
    (void)dev; if (config) *config = NULL; return LIBUSB_ERROR_NOT_SUPPORTED;
}

void libusb_free_config_descriptor(struct libusb_config_descriptor *config) { (void)config; }

int libusb_open(libusb_device *dev, libusb_device_handle **dev_handle) {
    (void)dev; if (dev_handle) *dev_handle = NULL; return LIBUSB_ERROR_NOT_SUPPORTED;
}

void libusb_close(libusb_device_handle *dev_handle) { (void)dev_handle; }

int libusb_set_configuration(libusb_device_handle *dev_handle, int configuration) {
    (void)dev_handle; (void)configuration; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_claim_interface(libusb_device_handle *dev_handle, int interface_number) {
    (void)dev_handle; (void)interface_number; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_release_interface(libusb_device_handle *dev_handle, int interface_number) {
    (void)dev_handle; (void)interface_number; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_kernel_driver_active(libusb_device_handle *dev_handle, int interface_number) {
    (void)dev_handle; (void)interface_number; return LIBUSB_ERROR_NO_DEVICE;
}

int libusb_get_string_descriptor_ascii(libusb_device_handle *dev_handle, uint8_t desc_index,
                                       unsigned char *data, int length) {
    (void)dev_handle; (void)desc_index; (void)data; (void)length; return LIBUSB_ERROR_NOT_SUPPORTED;
}

struct libusb_transfer *libusb_alloc_transfer(int iso_packets) {
    (void)iso_packets;
    return (struct libusb_transfer *)calloc(1, sizeof(struct libusb_transfer));
}

void libusb_free_transfer(struct libusb_transfer *transfer) { free(transfer); }

int libusb_submit_transfer(struct libusb_transfer *transfer) {
    (void)transfer; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_cancel_transfer(struct libusb_transfer *transfer) {
    (void)transfer; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_bulk_transfer(libusb_device_handle *dev_handle, unsigned char endpoint,
                         unsigned char *data, int length, int *actual_length, unsigned int timeout) {
    (void)dev_handle; (void)endpoint; (void)data; (void)length; (void)timeout;
    if (actual_length) *actual_length = 0;
    return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_clear_halt(libusb_device_handle *dev_handle, unsigned char endpoint) {
    (void)dev_handle; (void)endpoint; return LIBUSB_ERROR_NOT_SUPPORTED;
}

int libusb_reset_device(libusb_device_handle *dev_handle) {
    (void)dev_handle; return LIBUSB_ERROR_NOT_SUPPORTED;
}

const char *libusb_error_name(int errcode) {
    (void)errcode; return "LIBUSB_ERROR_NOT_SUPPORTED";
}
"""


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def ensure_source_tarballs(src_cache: Path, allow_fetch: bool) -> dict[str, Path]:
    src_cache.mkdir(parents=True, exist_ok=True)
    out: dict[str, Path] = {}
    for fname, (url, expected_sha) in SRC_ARCHIVES.items():
        dest = src_cache / fname
        if dest.is_file() and sha256_file(dest) == expected_sha:
            out[fname] = dest
            continue
        if not allow_fetch:
            raise SystemExit(
                f"Source archive missing or checksum mismatch: {dest}; pass --fetch to download"
            )
        tmp = src_cache / f"{fname}.tmp"
        subprocess.run(
            ["curl", "-fsSL", "--retry", "4", "--retry-delay", "1", "-o", str(tmp), url],
            check=True,
        )
        got = sha256_file(tmp)
        if got != expected_sha:
            tmp.unlink(missing_ok=True)
            raise SystemExit(f"SHA-256 mismatch for {fname}: expected {expected_sha}, got {got}")
        tmp.replace(dest)
        out[fname] = dest
    return out


def fetch_or_load_alpine_dev_apks(cache_dir: Path, allow_fetch: bool) -> list[Path]:
    cache_dir.mkdir(parents=True, exist_ok=True)
    manifest = cache_dir / "manifest.json"
    if manifest.is_file():
        items = json.loads(manifest.read_text(encoding="utf-8"))
        paths: list[Path] = []
        valid = True
        for item in items:
            p = cache_dir / item["file"]
            if not p.is_file() or sha256_file(p) != item["sha256"]:
                valid = False
                break
            paths.append(p)
        if valid and len(paths) == len(ALPINE_BUILD_PKGS):
            return paths
    if not allow_fetch:
        raise SystemExit(
            f"Alpine aarch64 static build APKs missing in {cache_dir}; pass --fetch to download"
        )

    url = "https://dl-cdn.alpinelinux.org/alpine/edge/main/aarch64/APKINDEX.tar.gz"
    data = urllib.request.urlopen(url, timeout=30).read()
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tf:
        txt = tf.extractfile("APKINDEX").read().decode("utf-8")
    pkgs: dict[str, dict[str, str]] = {}
    for block in txt.strip().split("\n\n"):
        d: dict[str, str] = {}
        for line in block.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                d[k] = v
        if "P" in d:
            pkgs[d["P"]] = d

    records = []
    paths = []
    for name in ALPINE_BUILD_PKGS:
        if name not in pkgs:
            raise SystemExit(f"Alpine edge main aarch64 missing package {name}")
        d = pkgs[name]
        fn = f"{name}-{d['V']}.apk"
        dest = cache_dir / fn
        if not dest.is_file():
            pkg_url = f"https://dl-cdn.alpinelinux.org/alpine/edge/main/aarch64/{fn}"
            tmp = cache_dir / f"{fn}.tmp"
            subprocess.run(
                ["curl", "-fsSL", "--retry", "4", "--retry-delay", "1", "-o", str(tmp), pkg_url],
                check=True,
            )
            tmp.replace(dest)
        records.append({"pkg": name, "version": d["V"], "file": fn, "sha256": sha256_file(dest)})
        paths.append(dest)
    manifest.write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
    return paths


def extract_apk(apk_path: Path, dest_dir: Path) -> None:
    dest_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["bsdtar", "-xkf", str(apk_path), "-C", str(dest_dir), "--exclude=.*", "--no-same-owner"],
        check=True,
        stderr=subprocess.DEVNULL,
    )


def verify_static_aarch64_elf(path: Path) -> None:
    with path.open("rb") as f:
        hdr = f.read(64)
    if len(hdr) < 20 or hdr[:4] != b"\x7fELF":
        raise SystemExit(f"{path} is not an ELF binary")
    # ELFCLASS64 (2), ELFDATA2LSB (1), EM_AARCH64 (183 = 0x00b7)
    if hdr[4] != 2 or hdr[5] != 1 or int.from_bytes(hdr[18:20], "little") != 183:
        raise SystemExit(f"{path} is not a 64-bit little-endian ARM64 ELF executable")


def compile_unit(cmd: list[str]) -> None:
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Command failed: {' '.join(cmd)}\n{res.stdout}\n{res.stderr}")


def build_hdc(
    output_bin: Path,
    src_cache: Path,
    apk_cache: Path,
    allow_fetch: bool,
    jobs: int,
) -> Path:
    archives = ensure_source_tarballs(src_cache, allow_fetch=allow_fetch)
    apks = fetch_or_load_alpine_dev_apks(apk_cache, allow_fetch=allow_fetch)

    with tempfile.TemporaryDirectory(prefix="ohsdk-hdc-build-") as tmp_s:
        tmp = Path(tmp_s)
        sysroot = tmp / "sysroot"
        src_dir = tmp / "src"
        gen_dir = tmp / "gen"
        obj_dir = tmp / "obj"
        for d in (sysroot, src_dir, gen_dir, obj_dir):
            d.mkdir(parents=True, exist_ok=True)

        for apk in apks:
            extract_apk(apk, sysroot)
        # Compatibility symlink for `<libusb/libusb.h>` if referenced
        libusb_compat = sysroot / "usr/include/libusb"
        if not libusb_compat.exists() and (sysroot / "usr/include/libusb-1.0").is_dir():
            os.symlink("libusb-1.0", libusb_compat)

        for tar_path in archives.values():
            with tarfile.open(tar_path, "r:gz") as tf:
                tf.extractall(src_dir, filter="data")

        hdc_root = src_dir / f"developtools_hdc-{OPENHARMONY_TAG}"
        sec_root = src_dir / f"third_party_bounds_checking_function-{OPENHARMONY_TAG}"
        lz4_root = src_dir / f"third_party_lz4-{OPENHARMONY_TAG}"

        # Run upstream hdc_hash_gen.py to generate hdc_hash_gen.h
        subprocess.run(
            [
                sys.executable,
                str(hdc_root / "scripts/hdc_hash_gen.py"),
                "-f",
                "hdc_hash_gen.h",
                "-i",
                str(hdc_root),
                "-o",
                str(gen_dir) + "/",
            ],
            check=True,
        )

        # Write minimal TCP-only libusb stub
        stub_c = tmp / "libusb_stub.c"
        stub_c.write_text(LIBUSB_STUB_C, encoding="utf-8")

        usr_inc = sysroot / "usr/include"
        usr_lib = sysroot / "usr/lib"

        c_jobs: list[tuple[list[str], Path]] = []
        sec_c_files = sorted((sec_root / "src").glob("*.c"))
        for idx, c_file in enumerate(sec_c_files):
            obj = obj_dir / f"sec_{idx}_{c_file.stem}.o"
            cmd = [
                "zig", "cc", "-target", "aarch64-linux-musl", "-O2", "-c",
                f"-I{sec_root / 'include'}",
                f"-I{sec_root / 'src'}",
                str(c_file), "-o", str(obj),
            ]
            c_jobs.append((cmd, obj))

        stub_obj = obj_dir / "libusb_stub.o"
        c_jobs.append((
            [
                "zig", "cc", "-target", "aarch64-linux-musl", "-O2", "-c",
                f"-I{usr_inc}",
                str(stub_c), "-o", str(stub_obj),
            ],
            stub_obj,
        ))

        lz4_obj = obj_dir / "lz4.o"
        c_jobs.append((
            [
                "zig", "cc", "-target", "aarch64-linux-musl", "-O2", "-c",
                f"-I{lz4_root / 'lib'}",
                str(lz4_root / "lib/lz4.c"), "-o", str(lz4_obj),
            ],
            lz4_obj,
        ))

        common_cxx_flags = [
            "zig", "c++", "-target", "aarch64-linux-musl",
            "-std=c++17", "-O2", "-fexceptions", "-frtti", "-c",
            "-DHDC_HOST",
            "-DHOST_LINUX",
            "-DHARMONY_PROJECT",
            "-DUSE_CONFIG_UV_THREADS",
            "-DSIZE_THREAD_POOL=32",
            "-DOPENSSL_SUPPRESS_DEPRECATED",
            "-DHDC_SUPPORT_ENCRYPT_TCP",
            "-DHDC_SUPPORT_UART",
            "-DMEMORY_POOL_ENABLE",
            "-Wno-deprecated-declarations",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-missing-field-initializers",
            f"-I{hdc_root / 'src/common'}",
            f"-I{hdc_root / 'src/host'}",
            f"-I{gen_dir}",
            f"-I{sec_root / 'include'}",
            f"-I{lz4_root / 'lib'}",
            f"-I{usr_inc}",
            f"-I{usr_inc / 'libusb-1.0'}",
        ]

        cpp_sources = list(HDC_COMMON_SOURCES) + list(HDC_HOST_SOURCES)
        for idx, rel in enumerate(cpp_sources):
            src_path = hdc_root / rel
            obj = obj_dir / f"hdc_{idx}_{src_path.stem}.o"
            c_jobs.append((common_cxx_flags + [str(src_path), "-o", str(obj)], obj))

        with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
            futs = [pool.submit(compile_unit, cmd) for cmd, _ in c_jobs]
            for fut in futs:
                fut.result()

        objs = [str(obj) for _, obj in c_jobs]
        output_bin.parent.mkdir(parents=True, exist_ok=True)
        tmp_out = output_bin.with_suffix(".tmp")
        link_cmd = [
            "zig", "c++", "-target", "aarch64-linux-musl", "-static", "-O2", "-s",
            *objs,
            str(usr_lib / "libuv.a"),
            str(usr_lib / "libssl.a"),
            str(usr_lib / "libcrypto.a"),
            "-lpthread", "-ldl", "-lm",
            "-o", str(tmp_out),
        ]
        compile_unit(link_cmd)
        verify_static_aarch64_elf(tmp_out)
        tmp_out.chmod(0o755)
        tmp_out.replace(output_bin)

    print(f"built static ARM64 hdc: {output_bin} ({output_bin.stat().st_size} bytes)")
    return output_bin


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        default="~/.cache/ohos-vz/ohsdk-native/v7.0/hdc",
        help="output path for static aarch64-linux-musl hdc binary",
    )
    parser.add_argument(
        "--src-cache",
        default="~/.cache/ohos-vz/src-cache",
        help="cache directory for pinned OpenHarmony 7.0 source tarballs",
    )
    parser.add_argument(
        "--apk-cache",
        default="~/.cache/ohos-vz/hdc-build-apks",
        help="cache directory for Alpine edge aarch64 static dependency APKs",
    )
    parser.add_argument("--fetch", action="store_true", help="download missing sources/APKs")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4, help="parallel compile jobs")
    args = parser.parse_args()
    build_hdc(
        output_bin=Path(args.output).expanduser().resolve(),
        src_cache=Path(args.src_cache).expanduser().resolve(),
        apk_cache=Path(args.apk_cache).expanduser().resolve(),
        allow_fetch=args.fetch,
        jobs=args.jobs,
    )


if __name__ == "__main__":
    main()

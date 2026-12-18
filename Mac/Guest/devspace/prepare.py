#!/usr/bin/env python3
"""Build, install, or uninstall the non-privileged OpenHarmony dev workspace."""

from __future__ import annotations

import argparse
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

HERE = Path(__file__).resolve().parent
MAC_DIR = HERE.parents[1]
REPO_ROOT = MAC_DIR.parent
GHOSTTY_SRC = HERE.parent / "ghostty"
BOOT_SRC = HERE.parent / "boot"
SAMPLE_REPO_SRC = HERE / "sample-repo"
FOCUS_TIMER_SRC = HERE / "focus-timer"

ALPINE_EDGE_MAIN_URL = "https://dl-cdn.alpinelinux.org/alpine/edge/main/aarch64"

# Pinned Alpine edge aarch64 packages for Git (all shared libraries already ship
# in /data/tools/ghostty; standalone mode adds the minimal base set below).
GIT_APKS = {
    "git-2.56.1-r0.apk": "2c08558bc118437fedbb23fb81f516dcc1f2903d3436d522d2aa700929ce7f7b",
    "git-init-template-2.56.1-r0.apk": "46c39cd0462b649695ba95e665962e0e93ee0130f33999e315e2243cd54f8f24",
}

STANDALONE_BASE_PACKAGES = (
    "musl",
    "busybox",
    "bash",
    "bash-binsh",
    "ca-certificates",
    "ca-certificates-bundle",
    "libcurl",
    "c-ares",
    "brotli-libs",
    "libcrypto3",
    "libssl3",
    "libidn2",
    "libunistring",
    "libpsl",
    "nghttp2-libs",
    "zstd-libs",
    "libexpat",
    "pcre2",
    "zlib",
    "libncursesw",
    "readline",
    "ncurses-terminfo-base",
)


def apk_package_name(filename: str) -> str | None:
    m = re.match(r"^([a-zA-Z0-9_+.-]+)-[0-9]", filename)
    return m.group(1) if m else None


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def candidate_cache_dirs(explicit: Path | None, env_var: str, rel_subpath: str) -> list[Path]:
    dirs: list[Path] = []
    if explicit:
        dirs.append(explicit)
    if os.environ.get(env_var):
        dirs.append(Path(os.environ[env_var]))
    dirs.append(REPO_ROOT / rel_subpath)
    # Reuse main checkout cache read-only when running from a worktree.
    try:
        common_git = subprocess.check_output(
            ["git", "-C", str(REPO_ROOT), "rev-parse", "--git-common-dir"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        if common_git:
            main_root = Path(common_git).resolve().parent
            if main_root != REPO_ROOT:
                dirs.append(main_root / rel_subpath)
    except Exception:
        pass
    dirs.append(Path.home() / ".cache/ohos-vz" / Path(rel_subpath).name)
    return dirs


def locate_zig_tarball(explicit: Path | None) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(explicit)
    if os.environ.get("OHDEV_ZIG_TARBALL"):
        candidates.append(Path(os.environ["OHDEV_ZIG_TARBALL"]))
    for base in candidate_cache_dirs(None, "OHDEV_ZIG_DIR", "out/arkzig"):
        candidates.append(base / "zig.tar.xz")
        candidates.append(base / "zig-aarch64-linux-0.16.0.tar.xz")
    for p in candidates:
        if p.is_file():
            return p
    raise SystemExit(
        "zig ARM64 Linux tarball not found; pass --zig-tarball or set OHDEV_ZIG_TARBALL"
    )


def locate_or_fetch_apk(name: str, expected_sha256: str, search_dirs: list[Path],
                        cache_dir: Path, allow_fetch: bool) -> Path:
    for d in search_dirs:
        p = d / name
        if p.is_file():
            actual = sha256_file(p)
            if actual != expected_sha256:
                raise SystemExit(f"checksum mismatch for {p}: got {actual}, want {expected_sha256}")
            return p
    if not allow_fetch:
        raise SystemExit(
            f"APK {name} not found in cache ({', '.join(str(d) for d in search_dirs)}); "
            "pass --fetch to download from dl-cdn.alpinelinux.org"
        )
    cache_dir.mkdir(parents=True, exist_ok=True)
    dest = cache_dir / name
    tmp = cache_dir / f"{name}.tmp"
    url = f"{ALPINE_EDGE_MAIN_URL}/{name}"
    urllib.request.urlretrieve(url, tmp)
    actual = sha256_file(tmp)
    if actual != expected_sha256:
        tmp.unlink(missing_ok=True)
        raise SystemExit(f"downloaded {name} checksum mismatch: got {actual}, want {expected_sha256}")
    tmp.replace(dest)
    return dest


def extract_apk(apk_path: Path, dest_dir: Path) -> None:
    dest_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "bsdtar",
            "-xkf",
            str(apk_path),
            "-C",
            str(dest_dir),
            "--exclude=.*",
            "--no-same-owner",
        ],
        check=True,
        stderr=subprocess.DEVNULL,
    )


def build_static_c(src_file: Path, out_bin: Path) -> None:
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
            str(src_file),
            "-o",
            str(out_bin),
        ],
        check=True,
    )


def build_static_cpp(src_file: Path, out_bin: Path) -> None:
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "zig",
            "c++",
            "-target",
            "aarch64-linux-musl",
            "-static",
            "-std=c++17",
            "-O2",
            "-s",
            "-Wall",
            "-Wextra",
            "-Werror",
            str(src_file),
            "-o",
            str(out_bin),
        ],
        check=True,
    )


def build_ohdev_enter(out_bin: Path) -> None:
    build_static_c(HERE / "ohdev-enter.c", out_bin)


def build_bare_repo_from_dir(src_dir: Path, dest_bare: Path, repo_name: str, message: str) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp) / repo_name
        shutil.copytree(
            src_dir,
            work,
            ignore=shutil.ignore_patterns(".zig-cache", "zig-out", ".DS_Store"),
        )
        env = {
            **os.environ,
            "GIT_AUTHOR_NAME": "OpenHarmony Dev",
            "GIT_AUTHOR_EMAIL": "dev@openharmony.local",
            "GIT_COMMITTER_NAME": "OpenHarmony Dev",
            "GIT_COMMITTER_EMAIL": "dev@openharmony.local",
            "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_CONFIG_GLOBAL": "/dev/null",
        }
        subprocess.run(["git", "-C", str(work), "init", "-b", "main"], check=True, env=env, stdout=subprocess.DEVNULL)
        subprocess.run(["git", "-C", str(work), "add", "."], check=True, env=env)
        subprocess.run(
            ["git", "-C", str(work), "commit", "-m", message],
            check=True,
            env=env,
            stdout=subprocess.DEVNULL,
        )
        subprocess.run(
            ["git", "clone", "--bare", str(work), str(dest_bare)],
            check=True,
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )


def build_sample_bare_repo(dest_bare: Path) -> None:
    build_bare_repo_from_dir(
        SAMPLE_REPO_SRC,
        dest_bare,
        "zig-math",
        "Initial zig-math sample repository",
    )


def build_focus_timer_bare_repo(dest_bare: Path) -> None:
    build_bare_repo_from_dir(
        FOCUS_TIMER_SRC,
        dest_bare,
        "focus-timer",
        "Initial focus-timer sample application",
    )


def write_install_script(dest: Path) -> None:
    script = """#!/bin/sh
# On-device installer for the non-privileged OpenHarmony developer workspace.
# Safe to re-run: preserves /data/dev/projects across installs and uninstalls.
set -eu

SRC_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
DEV_ROOT="${OHDEV_ROOT:-/data/dev}"
RUNTIME="$DEV_ROOT/runtime"
PROJECTS="$DEV_ROOT/projects"
SOURCES="$DEV_ROOT/sources"
GHOSTTY_DIR="${OHDEV_GHOSTTY_DIR:-/data/tools/ghostty}"
ENABLE=1
if [ "${1:-}" = "--no-enable" ]; then
  ENABLE=0
fi

mkdir -p "$DEV_ROOT" "$PROJECTS" "$SOURCES" /data/tools
chmod 0755 "$DEV_ROOT" "$PROJECTS" "$SOURCES"

# Replace runtime atomically-ish while keeping /data/dev/projects and toolchains untouched.
SAVED_TC=""
if [ -d "$RUNTIME/toolchains" ]; then
  SAVED_TC="$DEV_ROOT/.toolchains-keep.$$"
  mv "$RUNTIME/toolchains" "$SAVED_TC"
fi
rm -rf "$RUNTIME"
mkdir -p "$RUNTIME/bin" "$RUNTIME/.mnt"
if [ -n "$SAVED_TC" ] && [ -d "$SAVED_TC" ]; then
  mv "$SAVED_TC" "$RUNTIME/toolchains"
fi
cp "$SRC_DIR/runtime/bin/ohdev-enter" "$RUNTIME/bin/ohdev-enter"
cp "$SRC_DIR/runtime/bin/ohdev" "$RUNTIME/bin/ohdev"
cp "$SRC_DIR/runtime/bin/ohdev-toolchain" "$RUNTIME/bin/ohdev-toolchain"
cp "$SRC_DIR/runtime/bin/ohsvc-run" "$RUNTIME/bin/ohsvc-run"
cp "$SRC_DIR/runtime/bin/ohsvc" "$RUNTIME/bin/ohsvc"
cp "$SRC_DIR/runtime/bin/ohapp-ctl" "$RUNTIME/bin/ohapp-ctl"
cp "$SRC_DIR/runtime/bin/ohpreview-relay" "$RUNTIME/bin/ohpreview-relay"
cp "$SRC_DIR/runtime/bin/ohapp" "$RUNTIME/bin/ohapp"
cp "$SRC_DIR/runtime/bin/ohdev-bootd" "$RUNTIME/bin/ohdev-bootd"
cp "$SRC_DIR/runtime/bin/ohdev-doctor" "$RUNTIME/bin/ohdev-doctor"
chmod 0755 "$RUNTIME/bin/ohdev-enter" "$RUNTIME/bin/ohdev" "$RUNTIME/bin/ohdev-toolchain" "$RUNTIME/bin/ohsvc-run" "$RUNTIME/bin/ohsvc" "$RUNTIME/bin/ohapp-ctl" "$RUNTIME/bin/ohpreview-relay" "$RUNTIME/bin/ohapp" "$RUNTIME/bin/ohdev-bootd" "$RUNTIME/bin/ohdev-doctor"
chmod 0700 "$RUNTIME/.mnt"

cp -RP "$SRC_DIR/runtime/tools" "$RUNTIME/tools"
cp -RP "$SRC_DIR/runtime/zig" "$RUNTIME/zig"
if [ -d "$SRC_DIR/runtime/base" ]; then
  cp -RP "$SRC_DIR/runtime/base" "$RUNTIME/base"
  if [ ! -e "$RUNTIME/base/bin/id" ] && [ -x "$RUNTIME/base/bin/busybox" ]; then
    chroot "$RUNTIME/base" /bin/busybox --install -s /bin || true
    if [ -x "$RUNTIME/base/bin/bash" ]; then
      ln -sf bash "$RUNTIME/base/bin/sh"
    fi
  fi
  mkdir -p "$RUNTIME/base/usr/bin"
  [ -e "$RUNTIME/base/usr/bin/env" ] || ln -sf /bin/env "$RUNTIME/base/usr/bin/env"
fi

# Ensure non-root users can read/execute runtime binaries & libraries but never write.
chown -R 0:0 "$RUNTIME"
chmod -R go-w "$RUNTIME"
chmod 0755 "$RUNTIME" "$RUNTIME/bin" "$RUNTIME/tools" "$RUNTIME/zig"
chmod 0700 "$RUNTIME/.mnt"

for repo in zig-math.git focus-timer.git; do
  if [ -d "$SRC_DIR/sources/$repo" ]; then
    rm -rf "$SOURCES/$repo"
    cp -RP "$SRC_DIR/sources/$repo" "$SOURCES/$repo"
    chown -R 0:0 "$SOURCES/$repo"
    chmod -R a+rX,go-w "$SOURCES/$repo"
  fi
done

ln -sf "$RUNTIME/bin/ohdev" /data/tools/ohdev
ln -sf "$RUNTIME/bin/ohapp" /data/tools/ohapp
ln -sf "$RUNTIME/bin/ohsvc" /data/tools/ohsvc
ln -sf "$RUNTIME/bin/ohdev-bootd" /data/tools/ohdev-bootd
ln -sf "$RUNTIME/bin/ohdev-doctor" /data/tools/ohdev-doctor

# Hook Ghostty's session wrapper while leaving /root/talk untouched.
if [ -d "$GHOSTTY_DIR/root" ]; then
  cp "$SRC_DIR/ghostty/session" "$GHOSTTY_DIR/root/session"
  cp "$SRC_DIR/ghostty/startghost" "$GHOSTTY_DIR/root/startghost"
  cp "$SRC_DIR/ghostty/launch" "$GHOSTTY_DIR/root/launch"
  chmod 0700 "$GHOSTTY_DIR/root/session" "$GHOSTTY_DIR/root/startghost" "$GHOSTTY_DIR/root/launch"
  chown 0:0 "$GHOSTTY_DIR/root/session" "$GHOSTTY_DIR/root/startghost" "$GHOSTTY_DIR/root/launch"
fi

"$RUNTIME/bin/ohdev" init default
if [ ! -f "$RUNTIME/active-project" ]; then
  printf 'default\\n' > "$RUNTIME/active-project"
  chmod 0644 "$RUNTIME/active-project"
fi

if [ "$ENABLE" -eq 1 ]; then
  "$RUNTIME/bin/ohdev" enable
fi
printf 'installed dev workspace runtime at %s\\n' "$RUNTIME"
"""
    dest.write_text(script, encoding="utf-8")
    dest.chmod(0o755)


def normalize_tarinfo(ti: tarfile.TarInfo) -> tarfile.TarInfo:
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "root"
    # Ensure non-root readable & executable, never group/other writable.
    if ti.isdir():
        ti.mode = (ti.mode & 0o777) | 0o755
        ti.mode &= ~0o022
    elif ti.isreg():
        if ti.mode & 0o111:
            ti.mode = 0o755
        else:
            ti.mode = 0o644
    return ti


def pack_padded_tar(stage_dir: Path, output_tar: Path) -> None:
    output_tar.parent.mkdir(parents=True, exist_ok=True)
    tmp_tar = output_tar.with_suffix(output_tar.suffix + ".tmp")
    with tarfile.open(tmp_tar, "w", format=tarfile.PAX_FORMAT) as tf:
        for entry in sorted(stage_dir.iterdir()):
            tf.add(entry, arcname=entry.name, filter=normalize_tarinfo)
    # Pad to whole 512-byte sectors so ohvz --disk-ro accepts it directly.
    size = tmp_tar.stat().st_size
    padded = ((size + 511) // 512) * 512
    if padded != size:
        with tmp_tar.open("ab") as f:
            f.write(b"\0" * (padded - size))
    tmp_tar.replace(output_tar)


def cmd_build(args: argparse.Namespace) -> Path:
    output_tar = Path(args.output).resolve()
    zig_tarball = locate_zig_tarball(Path(args.zig_tarball) if args.zig_tarball else None)
    apk_search = candidate_cache_dirs(
        Path(args.apk_cache) if args.apk_cache else None,
        "OHDEV_APK_CACHE",
        "out/devspace-cache/apks",
    )
    apk_search.extend(candidate_cache_dirs(None, "OHDEV_GHOST_APKS", "out/ghost/apks"))
    default_cache = REPO_ROOT / "out/devspace-cache/apks"

    with tempfile.TemporaryDirectory(prefix="ohdev-stage-") as tmp:
        stage = Path(tmp)
        rt = stage / "runtime"
        (rt / "bin").mkdir(parents=True)

        build_ohdev_enter(rt / "bin/ohdev-enter")
        build_static_cpp(HERE / "ohdev-toolchain.cpp", rt / "bin/ohdev-toolchain")
        build_static_c(HERE / "ohsvc-run.c", rt / "bin/ohsvc-run")
        build_static_c(HERE / "ohapp-ctl.c", rt / "bin/ohapp-ctl")
        build_static_c(HERE / "ohpreview-relay.c", rt / "bin/ohpreview-relay")
        build_static_c(BOOT_SRC / "ohdev-doctor.c", rt / "bin/ohdev-doctor")
        shutil.copy2(HERE / "ohdev", rt / "bin/ohdev")
        (rt / "bin/ohdev").chmod(0o755)
        shutil.copy2(HERE / "ohsvc", rt / "bin/ohsvc")
        (rt / "bin/ohsvc").chmod(0o755)
        shutil.copy2(HERE / "ohapp", rt / "bin/ohapp")
        (rt / "bin/ohapp").chmod(0o755)
        shutil.copy2(BOOT_SRC / "ohdev-bootd", rt / "bin/ohdev-bootd")
        (rt / "bin/ohdev-bootd").chmod(0o755)

        tools_dir = rt / "tools"
        for apk_name, digest in GIT_APKS.items():
            apk_path = locate_or_fetch_apk(apk_name, digest, apk_search, default_cache, args.fetch)
            extract_apk(apk_path, tools_dir)

        if args.standalone_base:
            base_dir = rt / "base"
            wanted = set(STANDALONE_BASE_PACKAGES)
            found: dict[str, Path] = {}
            for d in apk_search:
                if not d.is_dir():
                    continue
                for apk in sorted(d.glob("*.apk")):
                    pkg = apk_package_name(apk.name)
                    if pkg in wanted and pkg not in found:
                        found[pkg] = apk
            missing = [p for p in STANDALONE_BASE_PACKAGES if p not in found]
            if missing:
                raise SystemExit(f"missing standalone base APKs in cache: {', '.join(missing)}")
            for pkg in STANDALONE_BASE_PACKAGES:
                extract_apk(found[pkg], base_dir)

        # Extract Zig ARM64 Linux into runtime/zig (strip top-level directory).
        zig_stage = Path(tmp) / "zig-extract"
        zig_stage.mkdir()
        subprocess.run(["tar", "-xf", str(zig_tarball), "-C", str(zig_stage)], check=True)
        entries = list(zig_stage.iterdir())
        zig_root = entries[0] if len(entries) == 1 and entries[0].is_dir() else zig_stage
        shutil.move(str(zig_root), str(rt / "zig"))
        # Drop huge HTML docs to keep on-device footprint compact.
        shutil.rmtree(rt / "zig/doc", ignore_errors=True)

        # Sample read-only bare git repositories for local offline clone/test/preview workflows.
        build_sample_bare_repo(stage / "sources/zig-math.git")
        build_focus_timer_bare_repo(stage / "sources/focus-timer.git")

        # Ghostty session integration scripts (never overwrites /root/talk).
        gh = stage / "ghostty"
        gh.mkdir()
        for name in ("session", "startghost", "launch"):
            shutil.copy2(GHOSTTY_SRC / name, gh / name)
            (gh / name).chmod(0o755)

        write_install_script(stage / "install.sh")
        pack_padded_tar(stage, output_tar)

    print(f"built {output_tar} ({output_tar.stat().st_size // (1024 * 1024)} MiB)")
    return output_tar


def resolve_hdc() -> str:
    if os.environ.get("HDC"):
        return os.environ["HDC"]
    local = REPO_ROOT / "build/sdk/toolchains/hdc"
    if local.is_file():
        return str(local)
    for d in candidate_cache_dirs(None, "OHDEV_SDK_DIR", "build/sdk/toolchains"):
        cand = d / "hdc"
        if cand.is_file():
            return str(cand)
    return "hdc"


def cmd_install_hdc(args: argparse.Namespace) -> None:
    bundle = Path(args.bundle).resolve() if args.bundle else cmd_build(args)
    hdc = resolve_hdc()
    remote_tar = "/data/local/tmp/ohdev-bundle.tar"
    remote_stage = "/data/local/tmp/ohdev-install"
    subprocess.run([hdc, "-t", args.target, "file", "send", str(bundle), remote_tar], check=True)
    flag = " --no-enable" if args.no_enable else ""
    cmd = (
        f"rm -rf {remote_stage} && mkdir -p {remote_stage} && "
        f"tar -xf {remote_tar} -C {remote_stage} && "
        f"sh {remote_stage}/install.sh{flag} && "
        f"rm -rf {remote_stage} {remote_tar}"
    )
    subprocess.run([hdc, "-t", args.target, "shell", cmd], check=True)


def cmd_uninstall_hdc(args: argparse.Namespace) -> None:
    hdc = resolve_hdc()
    subprocess.run(
        [hdc, "-t", args.target, "shell", "/data/dev/runtime/bin/ohdev uninstall"],
        check=True,
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    def add_build_opts(p: argparse.ArgumentParser) -> None:
        p.add_argument(
            "--output",
            default=str(MAC_DIR / ".build/devspace/devspace-bundle.tar"),
            help="output padded tar path",
        )
        p.add_argument("--zig-tarball", help="path to zig-aarch64-linux-0.16.0.tar.xz")
        p.add_argument("--apk-cache", help="directory with cached Alpine ARM64 APKs")
        p.add_argument(
            "--standalone-base",
            action="store_true",
            help="also include minimal Alpine base for bare images without /data/tools/ghostty",
        )
        p.add_argument(
            "--fetch",
            action="store_true",
            help="download missing pinned Git APKs from dl-cdn.alpinelinux.org",
        )

    p_build = sub.add_parser("build", help="build the ARM64 dev workspace bundle tar")
    add_build_opts(p_build)
    p_build.set_defaults(func=cmd_build)

    p_inst = sub.add_parser("install-hdc", help="install dev workspace onto a guest via hdc")
    p_inst.add_argument("target", help="hdc target (e.g. 127.0.0.1:58555)")
    p_inst.add_argument("--bundle", help="existing bundle tar to send instead of building")
    p_inst.add_argument("--no-enable", action="store_true", help="install without enabling Ghostty entry")
    add_build_opts(p_inst)
    p_inst.set_defaults(func=cmd_install_hdc)

    p_un = sub.add_parser("uninstall-hdc", help="uninstall dev workspace runtime via hdc (keeps projects)")
    p_un.add_argument("target", help="hdc target")
    p_un.set_defaults(func=cmd_uninstall_hdc)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()

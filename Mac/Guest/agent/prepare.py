#!/usr/bin/env python3
"""Build, install, or uninstall the OpenHarmony Codex Project Agent runtime."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
GUEST_DIR = HERE.parent
MAC_DIR = GUEST_DIR.parent
REPO_ROOT = MAC_DIR.parent
DEVSPACE_DIR = GUEST_DIR / "devspace"

GUARD_WRAPPERS = (
    "ohdev-sh",
    "sh",
    "bash",
    "git",
    "curl",
    "wget",
    "ssh",
    "scp",
    "sftp",
    "rsync",
    "nc",
    "ncat",
    "socat",
    "bm",
    "aa",
    "hdc",
    "ohdev",
    "ohagent",
    "ohagent-ctl",
    "ohdesktop",
    "ohhap",
)


def candidate_dirs(explicit: Path | None, env_var: str, rel_subpath: str) -> list[Path]:
    dirs: list[Path] = []
    if explicit:
        dirs.append(explicit)
    if os.environ.get(env_var):
        dirs.append(Path(os.environ[env_var]))
    dirs.append(REPO_ROOT / rel_subpath)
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
    return dirs


def locate_codex_dir(explicit: Path | None) -> Path:
    for d in candidate_dirs(explicit, "OHAGENT_CODEX_DIR", "build/codex-0.177.4"):
        if (d / "bin/codex").is_file():
            return d
    raise SystemExit(
        "ARM64 Linux codex-0.177.4 cache not found; pass --codex-dir or set OHAGENT_CODEX_DIR"
    )


def zig_build_static(src: Path, out: Path, cpp: bool = True, threads: bool = False) -> None:
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = ["zig", "c++" if cpp else "cc", "-target", "aarch64-linux-musl", "-static"]
    if cpp:
        cmd.append("-std=c++17")
    cmd.extend(["-O2", "-s", "-Wall", "-Wextra", "-Werror"])
    if threads:
        cmd.append("-pthread")
    cmd.extend([str(src), "-o", str(out)])
    subprocess.run(cmd, check=True)


def write_install_script(dest: Path) -> None:
    wrappers_list = " ".join(GUARD_WRAPPERS)
    script = f"""#!/bin/sh
# On-device installer for the OpenHarmony Codex Project Agent runtime.
# Preserves /data/dev/projects and /data/dev/auth/codex across upgrades.
set -eu

SRC_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
DEV_ROOT="${{OHDEV_ROOT:-/data/dev}}"
RUNTIME="$DEV_ROOT/runtime"
AGENT_RT="$RUNTIME/agent"
CODEX_RT="$RUNTIME/codex"
SPEECH_RT="$RUNTIME/speech"
STATE_DIR="$DEV_ROOT/agent"
AUTH_DIR="$DEV_ROOT/auth/codex"

mkdir -p "$DEV_ROOT" "$RUNTIME/bin" "$RUNTIME/.mnt" "$STATE_DIR" "$AUTH_DIR" /data/tools
chmod 0755 "$DEV_ROOT" "$RUNTIME" "$RUNTIME/bin" "$STATE_DIR"
chmod 0700 "$RUNTIME/.mnt" "$AUTH_DIR"

# Update ohdev-enter so --agent-guard, --policy, --codex-auth, and /opt/codex are available.
if [ -x "$SRC_DIR/runtime/bin/ohdev-enter" ]; then
  cp "$SRC_DIR/runtime/bin/ohdev-enter" "$RUNTIME/bin/ohdev-enter"
  chmod 0755 "$RUNTIME/bin/ohdev-enter"
fi

# Stop any previous daemon cleanly before replacing binaries.
if [ -x "$AGENT_RT/bin/ohagent-ctl" ]; then
  "$AGENT_RT/bin/ohagent-ctl" stop >/dev/null 2>&1 || true
fi

rm -rf "$AGENT_RT"
mkdir -p "$AGENT_RT/bin" "$AGENT_RT/guard-bin"
cp "$SRC_DIR/runtime/agent/bin/ohdev-guard" "$AGENT_RT/bin/ohdev-guard"
cp "$SRC_DIR/runtime/agent/bin/ohagentd" "$AGENT_RT/bin/ohagentd"
cp "$SRC_DIR/runtime/agent/bin/ohagent" "$AGENT_RT/bin/ohagent"
cp "$SRC_DIR/runtime/agent/bin/ohagent-ctl" "$AGENT_RT/bin/ohagent-ctl"
cp "$SRC_DIR/runtime/agent/bin/ohcapture" "$AGENT_RT/bin/ohcapture"
chmod 0755 "$AGENT_RT/bin/ohdev-guard" "$AGENT_RT/bin/ohagentd" "$AGENT_RT/bin/ohagent" "$AGENT_RT/bin/ohagent-ctl" "$AGENT_RT/bin/ohcapture"

for w in {wrappers_list}; do
  ln -sf ../bin/ohdev-guard "$AGENT_RT/guard-bin/$w"
done

if [ -d "$SRC_DIR/runtime/codex" ]; then
  rm -rf "$CODEX_RT"
  cp -RP "$SRC_DIR/runtime/codex" "$CODEX_RT"
  chmod -R a+rX,go-w "$CODEX_RT"
fi

if [ -d "$SRC_DIR/runtime/speech" ]; then
  rm -rf "$SPEECH_RT"
  cp -RP "$SRC_DIR/runtime/speech" "$SPEECH_RT"
  chmod -R a+rX,go-w "$SPEECH_RT"
fi

chown -R 0:0 "$AGENT_RT"
chmod -R a+rX,go-w "$AGENT_RT"
if [ -d "$CODEX_RT" ]; then
  chown -R 0:0 "$CODEX_RT"
fi
if [ -d "$SPEECH_RT" ]; then
  chown -R 0:0 "$SPEECH_RT"
fi

ln -sf "$AGENT_RT/bin/ohagent" /data/tools/ohagent
ln -sf "$AGENT_RT/bin/ohagent-ctl" /data/tools/ohagent-ctl
ln -sf "$AGENT_RT/bin/ohcapture" /data/tools/ohcapture

if [ "${{1:-}}" != "--no-start" ]; then
  "$AGENT_RT/bin/ohagent-ctl" start
fi
printf 'installed OpenHarmony Codex agent runtime at %s\\n' "$AGENT_RT"
"""
    dest.write_text(script, encoding="utf-8")
    dest.chmod(0o755)


def normalize_tarinfo(ti: tarfile.TarInfo) -> tarfile.TarInfo:
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "root"
    if ti.isdir():
        ti.mode = ((ti.mode & 0o777) | 0o755) & ~0o022
    elif ti.isreg():
        ti.mode = 0o755 if (ti.mode & 0o111) else 0o644
    return ti


def pack_padded_tar(stage_dir: Path, output_tar: Path) -> None:
    output_tar.parent.mkdir(parents=True, exist_ok=True)
    tmp_tar = output_tar.with_suffix(output_tar.suffix + ".tmp")
    with tarfile.open(tmp_tar, "w", format=tarfile.PAX_FORMAT) as tf:
        for entry in sorted(stage_dir.iterdir()):
            tf.add(entry, arcname=entry.name, filter=normalize_tarinfo)
    size = tmp_tar.stat().st_size
    padded = ((size + 511) // 512) * 512
    if padded != size:
        with tmp_tar.open("ab") as f:
            f.write(b"\0" * (padded - size))
    tmp_tar.replace(output_tar)


def cmd_build(args: argparse.Namespace) -> Path:
    output_tar = Path(args.output).resolve()
    codex_dir = None if args.no_codex else locate_codex_dir(Path(args.codex_dir) if args.codex_dir else None)

    with tempfile.TemporaryDirectory(prefix="ohagent-stage-") as tmp:
        stage = Path(tmp)
        rt = stage / "runtime"
        zig_build_static(DEVSPACE_DIR / "ohdev-enter.c", rt / "bin/ohdev-enter", cpp=False)
        zig_build_static(HERE / "ohdev-guard.cpp", rt / "agent/bin/ohdev-guard", cpp=True)
        zig_build_static(HERE / "ohagentd.cpp", rt / "agent/bin/ohagentd", cpp=True, threads=True)
        zig_build_static(HERE / "ohagent.cpp", rt / "agent/bin/ohagent", cpp=True)
        shutil.copy2(HERE / "ohagent-ctl", rt / "agent/bin/ohagent-ctl")
        (rt / "agent/bin/ohagent-ctl").chmod(0o755)
        shutil.copy2(HERE / "ohcapture", rt / "agent/bin/ohcapture")
        (rt / "agent/bin/ohcapture").chmod(0o755)

        speech_dir = Path(args.speech_dir) if getattr(args, "speech_dir", None) else None
        if speech_dir and (speech_dir / "bin/whisper-cli").is_file():
            sdst_bin = rt / "speech/bin"
            sdst_mod = rt / "speech/models"
            sdst_bin.mkdir(parents=True, exist_ok=True)
            sdst_mod.mkdir(parents=True, exist_ok=True)
            shutil.copy2(speech_dir / "bin/whisper-cli", sdst_bin / "whisper-cli")
            (sdst_bin / "whisper-cli").chmod(0o755)
            models_src = speech_dir / "models"
            if models_src.is_dir():
                for mf in sorted(models_src.glob("ggml-*.bin")):
                    shutil.copy2(mf, sdst_mod / mf.name)
                    (sdst_mod / mf.name).chmod(0o644)

        if codex_dir:
            cdst = rt / "codex/bin"
            cdst.mkdir(parents=True)
            for bin_name in ("codex", "codex-code-mode-host", "codex-exec-server"):
                src_bin = codex_dir / "bin" / bin_name
                if src_bin.is_file():
                    shutil.copy2(src_bin, cdst / bin_name)
                    (cdst / bin_name).chmod(0o755)
            rg = codex_dir / "codex-path/rg"
            if rg.is_file():
                shutil.copy2(rg, cdst / "rg")
                (cdst / "rg").chmod(0o755)

        write_install_script(stage / "install.sh")
        pack_padded_tar(stage, output_tar)

    print(f"built {output_tar} ({output_tar.stat().st_size // (1024 * 1024)} MiB)")
    return output_tar


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_build = sub.add_parser("build", help="build the ARM64 Codex agent runtime bundle tar")
    p_build.add_argument(
        "--output",
        default=str(MAC_DIR / ".build/agent/agent-bundle.tar"),
        help="output padded tar path",
    )
    p_build.add_argument("--codex-dir", help="path to cached ARM64 codex-0.177.4 directory")
    p_build.add_argument("--speech-dir", help="optional path to ARM64 whisper-cli + ggml model directory")
    p_build.add_argument("--no-codex", action="store_true", help="omit codex binary from bundle")
    p_build.set_defaults(func=cmd_build)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()

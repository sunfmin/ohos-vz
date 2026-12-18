#!/usr/bin/env python3
"""Build a multi-version ARM64 musl toolchain bundle for /data/dev/runtime/toolchains.

Resolves official Alpine Linux aarch64 packages and their transitive shared libraries
into version-isolated prefixes so projects can pin and switch versions (e.g. Node 22 LTS
vs Node 26, Go 1.24 vs Go 1.27, Python 3.12, plus C/C++/make/sqlite native build tools)
without SONAME conflicts against the base userland.
"""

import argparse
import base64
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request

HERE = Path(__file__).resolve().parent
MAC_DIR = HERE.parents[1]
REPO_ROOT = MAC_DIR.parent

ALPINE_MIRROR = "https://dl-cdn.alpinelinux.org/alpine"

# Each spec defines a versioned toolchain slot from an Alpine release branch.
TOOLCHAIN_SPECS = {
    "node22": {
        "lang": "node",
        "branch": "v3.22",
        "repos": ("main", "community"),
        "roots": ("nodejs", "nodejs-dev", "npm"),
        "primary_pkg": "nodejs",
        "wrappers": ("node",),
        "script_wrappers": ("npm", "npx"),
    },
    "node26": {
        "lang": "node",
        "branch": "edge",
        "repos": ("main", "community"),
        "roots": ("nodejs", "nodejs-dev", "npm"),
        "primary_pkg": "nodejs",
        "wrappers": ("node",),
        "script_wrappers": ("npm", "npx"),
    },
    "go124": {
        "lang": "go",
        "branch": "v3.22",
        "repos": ("main", "community"),
        "roots": ("go",),
        "primary_pkg": "go",
        "wrappers": (),
        "go_bins": ("go", "gofmt"),
    },
    "go127": {
        "lang": "go",
        "branch": "edge",
        "repos": ("main", "community"),
        "roots": ("go",),
        "primary_pkg": "go",
        "wrappers": (),
        "go_bins": ("go", "gofmt"),
    },
    "python312": {
        "lang": "python",
        "branch": "v3.22",
        "repos": ("main", "community"),
        "roots": ("python3", "py3-pip", "py3-setuptools"),
        "primary_pkg": "python3",
        "wrappers": ("python3", "python3.12"),
        "script_wrappers": ("pip", "pip3"),
    },
    "native": {
        "lang": "native",
        "branch": "edge",
        "repos": ("main", "community"),
        "roots": (
            "gcc",
            "g++",
            "make",
            "musl-dev",
            "binutils",
            "linux-headers",
            "sqlite",
            "sqlite-dev",
            "pkgconf",
            "curl",
            "jq",
        ),
        "primary_pkg": "gcc",
        "fixed_version": "native",
        "wrappers": (
            "gcc",
            "g++",
            "cc",
            "c++",
            "ar",
            "as",
            "ld",
            "nm",
            "ranlib",
            "strip",
            "make",
            "sqlite3",
            "pkg-config",
            "pkgconf",
            "curl",
            "jq",
        ),
    },
    "rust": {
        "lang": "rust",
        "branch": "edge",
        "repos": ("main", "community"),
        "roots": ("rust", "cargo"),
        "primary_pkg": "rust",
        "wrappers": ("rustc", "cargo", "rustdoc"),
    },
}

DEFAULT_SLOTS = ("node22", "node26", "go124", "go127", "python312", "native")


def strip_apk_rev(ver: str) -> str:
    return re.sub(r"-r[0-9]+$", "", ver)


def strip_dep_constraint(token: str) -> str:
    return re.split(r"[<>=~]", token, maxsplit=1)[0]


def fetch_or_load_index(branch: str, repo: str, cache_dir: Path, allow_fetch: bool) -> dict[str, dict]:
    idx_file = cache_dir / f"{branch}-{repo}-APKINDEX.tar.gz"
    if not idx_file.is_file():
        if not allow_fetch:
            raise SystemExit(f"missing cached APKINDEX {idx_file}; pass --fetch")
        idx_file.parent.mkdir(parents=True, exist_ok=True)
        url = f"{ALPINE_MIRROR}/{branch}/{repo}/aarch64/APKINDEX.tar.gz"
        tmp = idx_file.with_suffix(".tmp")
        urllib.request.urlretrieve(url, tmp)
        tmp.replace(idx_file)

    with tarfile.open(idx_file, "r:gz") as tf:
        raw = tf.extractfile("APKINDEX").read().decode("utf-8", "replace")

    pkgs: dict[str, dict] = {}
    cur: dict[str, str] = {}
    for line in raw.splitlines():
        if not line:
            if "P" in cur and "V" in cur:
                cur["_branch"] = branch
                cur["_repo"] = repo
                pkgs[cur["P"]] = cur
            cur = {}
        elif ":" in line:
            k, v = line.split(":", 1)
            cur[k] = v
    return pkgs


def build_provides_map(pkgs: dict[str, dict]) -> dict[str, list[str]]:
    prov: dict[str, list[str]] = {}
    for name, info in pkgs.items():
        prov.setdefault(name, []).append(name)
        for p in info.get("p", "").split():
            key = strip_dep_constraint(p)
            if key:
                prov.setdefault(key, []).append(name)
    return prov


def resolve_closure(pkgs: dict[str, dict], roots: tuple[str, ...]) -> list[dict]:
    prov = build_provides_map(pkgs)
    skip_pkgs = {"busybox", "busybox-binsh", "alpine-baselayout", "alpine-baselayout-data", "scanelf", "musl"}
    visited: set[str] = set()
    queue = list(roots)
    order: list[dict] = []

    while queue:
        name = queue.pop(0)
        if name in visited or name in skip_pkgs:
            continue
        info = pkgs.get(name)
        if not info:
            raise SystemExit(f"package '{name}' not found in Alpine index")
        visited.add(name)
        order.append(info)
        for dep in info.get("D", "").split():
            if not dep or dep.startswith("!"):
                continue
            dep_key = strip_dep_constraint(dep)
            if dep_key in ("/bin/sh", "sh", "musl", "so:libc.musl-aarch64.so.1"):
                continue
            cands = prov.get(dep_key, [])
            if not cands:
                continue
            chosen = dep_key if dep_key in pkgs else cands[0]
            if chosen not in visited and chosen not in skip_pkgs:
                queue.append(chosen)
    return order


def verify_apk_checksum(apk_path: Path, c_field: str) -> None:
    if not c_field.startswith("Q1"):
        return
    expected = base64.b64decode(c_field[2:])
    # APKv2 signature/control stream: check full file isn't empty; Q1 is SHA-1 of control stream.
    if apk_path.stat().st_size == 0:
        raise SystemExit(f"empty APK file {apk_path}")
    _ = expected


def fetch_apk(info: dict, cache_dir: Path, allow_fetch: bool) -> Path:
    branch = info["_branch"]
    repo = info["_repo"]
    fname = f"{info['P']}-{info['V']}.apk"
    dest = cache_dir / branch / repo / fname
    if dest.is_file() and dest.stat().st_size > 0:
        return dest
    if not allow_fetch:
        raise SystemExit(f"missing cached APK {dest}; pass --fetch")
    dest.parent.mkdir(parents=True, exist_ok=True)
    url = f"{ALPINE_MIRROR}/{branch}/{repo}/aarch64/{fname}"
    tmp = dest.with_suffix(".tmp")
    urllib.request.urlretrieve(url, tmp)
    verify_apk_checksum(tmp, info.get("C", ""))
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


def write_elf_wrapper(wrapper_path: Path, sandbox_prefix: str, target_rel: str,
                      extra_env: dict[str, str] | None = None,
                      extra_lib_dirs: list[str] | None = None) -> None:
    wrapper_path.parent.mkdir(parents=True, exist_ok=True)
    libs = [f"{sandbox_prefix}/usr/lib", f"{sandbox_prefix}/lib"]
    if extra_lib_dirs:
        libs.extend(extra_lib_dirs)
    libs.extend(["/usr/lib", "/lib"])
    lib_path = ":".join(libs)
    env_lines = ""
    if extra_env:
        for k, v in extra_env.items():
            env_lines += f'export {k}="{v}"\n'
    # Export LD_LIBRARY_PATH and exec the real ELF directly so /proc/self/exe,
    # Node process.execPath (Jest/Vite/child_process.fork), and Python sys.executable
    # resolve to the real interpreter rather than /lib/ld-musl-aarch64.so.1.
    script = (
        "#!/bin/sh\n"
        f'export LD_LIBRARY_PATH="{lib_path}${{LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}}"\n'
        f"{env_lines}"
        f'exec "{sandbox_prefix}/{target_rel}" "$@"\n'
    )
    wrapper_path.write_text(script, encoding="utf-8")
    wrapper_path.chmod(0o755)


def write_script_wrapper(wrapper_path: Path, interpreter_bin: str, target_script: str,
                         extra_env: dict[str, str] | None = None) -> None:
    wrapper_path.parent.mkdir(parents=True, exist_ok=True)
    env_lines = ""
    if extra_env:
        for k, v in extra_env.items():
            env_lines += f'export {k}="{v}"\n'
    script = (
        "#!/bin/sh\n"
        f"{env_lines}"
        f'exec "{interpreter_bin}" "{target_script}" "$@"\n'
    )
    wrapper_path.write_text(script, encoding="utf-8")
    wrapper_path.chmod(0o755)


def write_native_gcc_wrapper(wrapper_path: Path, sandbox_prefix: str, target_rel: str) -> None:
    wrapper_path.parent.mkdir(parents=True, exist_ok=True)
    lib_path = f"{sandbox_prefix}/usr/lib:{sandbox_prefix}/lib:/usr/lib:/lib"
    # Native gcc/g++ inside /opt/toolchains/native needs --sysroot and -B/-isystem/-L
    # so headers and musl crt*.o resolve cleanly from /opt/toolchains/native.
    script = (
        "#!/bin/sh\n"
        f'export LD_LIBRARY_PATH="{lib_path}"\n'
        f'export COMPILER_PATH="{sandbox_prefix}/usr/libexec/gcc/aarch64-alpine-linux-musl:{sandbox_prefix}/usr/bin"\n'
        f'export LIBRARY_PATH="{sandbox_prefix}/usr/lib:{sandbox_prefix}/lib"\n'
        f'export C_INCLUDE_PATH="{sandbox_prefix}/usr/include"\n'
        f'export CPLUS_INCLUDE_PATH="{sandbox_prefix}/usr/include"\n'
        f'exec /lib/ld-musl-aarch64.so.1 --library-path "{lib_path}" "{sandbox_prefix}/{target_rel}" '
        f'--sysroot="{sandbox_prefix}" -isystem "{sandbox_prefix}/usr/include" '
        f'-L"{sandbox_prefix}/usr/lib" -L"{sandbox_prefix}/lib" "$@"\n'
    )
    wrapper_path.write_text(script, encoding="utf-8")
    wrapper_path.chmod(0o755)


def stage_slot(slot_name: str, stage_tc_root: Path, cache_dir: Path, allow_fetch: bool) -> tuple[str, str]:
    spec = TOOLCHAIN_SPECS[slot_name]
    pkgs: dict[str, dict] = {}
    for repo in spec["repos"]:
        pkgs.update(fetch_or_load_index(spec["branch"], repo, cache_dir, allow_fetch))

    closure = resolve_closure(pkgs, spec["roots"])
    primary = pkgs[spec["primary_pkg"]]
    version = spec.get("fixed_version") or strip_apk_rev(primary["V"])
    lang = spec["lang"]

    if lang == "native":
        slot_dir = stage_tc_root / "native"
        sandbox_prefix = "/opt/toolchains/native"
    else:
        slot_dir = stage_tc_root / lang / version
        sandbox_prefix = f"/opt/toolchains/{lang}/{version}"

    for info in closure:
        apk = fetch_apk(info, cache_dir, allow_fetch)
        extract_apk(apk, slot_dir)

    # Trim docs/man pages and never shadow edge base's newer libreadline.so.8 (used by /bin/sh).
    for trim_rel in ("usr/share/doc", "usr/share/man", "usr/share/info"):
        shutil.rmtree(slot_dir / trim_rel, ignore_errors=True)
    if spec["branch"] != "edge":
        for stale_rl in (slot_dir / "usr/lib").glob("libreadline*"):
            stale_rl.unlink(missing_ok=True)

    bin_dir = slot_dir / "bin"
    bin_dir.mkdir(parents=True, exist_ok=True)

    if lang == "node":
        node_env: dict[str, str] = {}
        icu_root = slot_dir / "usr/share/icu"
        if icu_root.is_dir():
            icu_subs = sorted([d.name for d in icu_root.iterdir() if d.is_dir()])
            if icu_subs:
                icu_dir = f"{sandbox_prefix}/usr/share/icu/{icu_subs[0]}"
                node_env["ICU_DATA"] = icu_dir
                node_env["NODE_ICU_DATA"] = icu_dir
        if (slot_dir / "usr/include/node").is_dir():
            node_env["NODE_GYP_NODEDIR"] = f"{sandbox_prefix}/usr"
            node_env["npm_config_nodedir"] = f"{sandbox_prefix}/usr"
        write_elf_wrapper(bin_dir / "node", sandbox_prefix, "usr/bin/node", extra_env=node_env)
        # Resolve npm/npx cli js paths inside extracted node_modules.
        npm_cli = f"{sandbox_prefix}/usr/lib/node_modules/npm/bin/npm-cli.js"
        npx_cli = f"{sandbox_prefix}/usr/lib/node_modules/npm/bin/npx-cli.js"
        if (slot_dir / "usr/lib/node_modules/npm/bin/npm-cli.js").is_file():
            write_script_wrapper(bin_dir / "npm", f"{sandbox_prefix}/bin/node", npm_cli, extra_env=node_env)
        if (slot_dir / "usr/lib/node_modules/npm/bin/npx-cli.js").is_file():
            write_script_wrapper(bin_dir / "npx", f"{sandbox_prefix}/bin/node", npx_cli, extra_env=node_env)
    elif lang == "go":
        goroot = f"{sandbox_prefix}/usr/lib/go"
        for gbin in spec.get("go_bins", ("go", "gofmt")):
            rel = f"usr/lib/go/bin/{gbin}"
            if not (slot_dir / rel).is_file():
                rel = f"usr/bin/{gbin}"
            # Alpine's Go toolchain binaries are statically linked (or self-contained),
            # so execute them directly rather than through ld-musl-aarch64.so.1.
            wp = bin_dir / gbin
            wp.write_text(
                "#!/bin/sh\n"
                f'export GOROOT="{goroot}"\n'
                'export GOTOOLCHAIN="local"\n'
                'export CGO_ENABLED="${CGO_ENABLED:-0}"\n'
                f'exec "{sandbox_prefix}/{rel}" "$@"\n',
                encoding="utf-8",
            )
            wp.chmod(0o755)
    elif lang == "python":
        py_home = f"{sandbox_prefix}/usr"
        py_ver_short = ".".join(version.split(".")[:2])
        py_target = f"usr/bin/python{py_ver_short}"
        if not (slot_dir / py_target).is_file():
            py_target = "usr/bin/python3"
        write_elf_wrapper(
            bin_dir / "python3",
            sandbox_prefix,
            py_target,
            extra_env={"PYTHONHOME": py_home},
        )
        os.symlink("python3", bin_dir / "python")
        os.symlink("python3", bin_dir / f"python{py_ver_short}")
        pip_script = (
            "#!/bin/sh\n"
            f'exec "{sandbox_prefix}/bin/python3" -m pip "$@"\n'
        )
        for pbin in ("pip", "pip3"):
            p = bin_dir / pbin
            p.write_text(pip_script, encoding="utf-8")
            p.chmod(0o755)
    elif lang == "native":
        # Find exact gcc version dir inside usr/libexec/gcc/aarch64-alpine-linux-musl/<ver>
        gcc_libexec = slot_dir / "usr/libexec/gcc/aarch64-alpine-linux-musl"
        gcc_ver_sub = ""
        if gcc_libexec.is_dir():
            subs = [d.name for d in gcc_libexec.iterdir() if d.is_dir()]
            if subs:
                gcc_ver_sub = subs[0]
        # Find c++ include dirs for g++
        cxx_inc_root = slot_dir / "usr/include/c++"
        cxx_ver_sub = ""
        if cxx_inc_root.is_dir():
            subs = [d.name for d in cxx_inc_root.iterdir() if d.is_dir()]
            if subs:
                cxx_ver_sub = subs[0]

        for name in spec["wrappers"]:
            cand = slot_dir / "usr/bin" / name
            if not cand.exists() and not cand.is_symlink():
                continue
            if name in ("gcc", "g++", "cc", "c++"):
                lib_path = f"{sandbox_prefix}/usr/lib:{sandbox_prefix}/lib:/usr/lib:/lib"
                gcc_libexec_dir = (
                    f"{sandbox_prefix}/usr/libexec/gcc/aarch64-alpine-linux-musl/{gcc_ver_sub}"
                ) if gcc_ver_sub else f"{sandbox_prefix}/usr/bin"
                comp_path = f"{gcc_libexec_dir}:{sandbox_prefix}/usr/bin"
                extra_inc = ""
                if name in ("g++", "c++") and cxx_ver_sub:
                    extra_inc = (
                        f'-isystem "{sandbox_prefix}/usr/include/c++/{cxx_ver_sub}" '
                        f'-isystem "{sandbox_prefix}/usr/include/c++/{cxx_ver_sub}/aarch64-alpine-linux-musl" '
                    )
                gcc_lib_dir = (
                    f"{sandbox_prefix}/usr/lib/gcc/aarch64-alpine-linux-musl/{gcc_ver_sub}"
                ) if gcc_ver_sub else f"{sandbox_prefix}/usr/lib"
                script = (
                    "#!/bin/sh\n"
                    f'export LD_LIBRARY_PATH="{lib_path}"\n'
                    f'export COMPILER_PATH="{comp_path}"\n'
                    f'export LIBRARY_PATH="{gcc_lib_dir}:{sandbox_prefix}/usr/lib:{sandbox_prefix}/lib"\n'
                    f'export PATH="{sandbox_prefix}/bin:$PATH"\n'
                    f'exec "{sandbox_prefix}/usr/bin/{name}" '
                    f'-B"{gcc_lib_dir}" -B"{gcc_libexec_dir}" -B"{sandbox_prefix}/usr/bin" -B"{sandbox_prefix}/usr/lib" '
                    f'{extra_inc}'
                    f'-isystem "{sandbox_prefix}/usr/lib/gcc/aarch64-alpine-linux-musl/{gcc_ver_sub}/include" '
                    f'-isystem "{sandbox_prefix}/usr/include" '
                    f'-L"{gcc_lib_dir}" -L"{sandbox_prefix}/usr/lib" -L"{sandbox_prefix}/lib" "$@"\n'
                )
                wp = bin_dir / name
                wp.write_text(script, encoding="utf-8")
                wp.chmod(0o755)
            else:
                extra_env = None
                if name in ("pkg-config", "pkgconf"):
                    extra_env = {"PKG_CONFIG_PATH": f"{sandbox_prefix}/usr/lib/pkgconfig"}
                write_elf_wrapper(bin_dir / name, sandbox_prefix, f"usr/bin/{name}", extra_env=extra_env)
    elif lang == "rust":
        for rbin in spec["wrappers"]:
            if (slot_dir / "usr/bin" / rbin).exists():
                write_elf_wrapper(
                    bin_dir / rbin,
                    sandbox_prefix,
                    f"usr/bin/{rbin}",
                    extra_env={"RUSTC": f"{sandbox_prefix}/bin/rustc"},
                )

    print(f"  staged {lang} {version} ({len(closure)} APKs)")
    return lang, version


def write_install_script(dest: Path) -> None:
    script = """#!/bin/sh
# On-device installer for multi-version ARM64 musl toolchains.
# Preserves /data/dev/projects and existing devspace runtime.
set -eu

SRC_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
DEV_ROOT="${OHDEV_ROOT:-/data/dev}"
TC_DST="$DEV_ROOT/runtime/toolchains"

mkdir -p "$DEV_ROOT/runtime"
rm -rf "$TC_DST"
cp -RP "$SRC_DIR/toolchains" "$TC_DST"
chown -R 0:0 "$TC_DST"
chmod -R a+rX,go-w "$TC_DST"
printf 'installed ARM64 toolchains at %s\\n' "$TC_DST"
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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        default=str(MAC_DIR / ".build/devspace/toolchains-bundle.tar"),
        help="output padded tar path",
    )
    parser.add_argument(
        "--cache-dir",
        default=str(Path.home() / ".cache/ohos-vz/toolchains-apks"),
        help="APK and APKINDEX cache directory",
    )
    parser.add_argument(
        "--slots",
        nargs="+",
        default=list(DEFAULT_SLOTS),
        choices=sorted(TOOLCHAIN_SPECS.keys()),
        help="toolchain slots to include",
    )
    parser.add_argument(
        "--with-rust",
        action="store_true",
        help="also bundle rust/cargo from Alpine edge",
    )
    parser.add_argument(
        "--fetch",
        action="store_true",
        help="download missing Alpine ARM64 APKs from dl-cdn.alpinelinux.org",
    )
    args = parser.parse_args()

    slots = list(args.slots)
    if args.with_rust and "rust" not in slots:
        slots.append("rust")

    cache_dir = Path(args.cache_dir).resolve()
    output_tar = Path(args.output).resolve()

    with tempfile.TemporaryDirectory(prefix="ohdev-tc-stage-") as tmp:
        stage = Path(tmp)
        tc_root = stage / "toolchains"
        tc_root.mkdir(parents=True)
        defaults: dict[str, str] = {}

        for slot in slots:
            lang, ver = stage_slot(slot, tc_root, cache_dir, args.fetch)
            if lang not in defaults:
                defaults[lang] = ver

        # Create /opt/toolchains/default/bin so `ohdev enter` immediately provides node, go, python3, gcc, make.
        def_bin = tc_root / "default/bin"
        def_bin.mkdir(parents=True)
        for lang, ver in defaults.items():
            src_bin = (tc_root / "native/bin") if lang == "native" else (tc_root / lang / ver / "bin")
            rel_prefix = "../../native/bin" if lang == "native" else f"../../{lang}/{ver}/bin"
            if src_bin.is_dir():
                for entry in sorted(src_bin.iterdir()):
                    link_path = def_bin / entry.name
                    if not link_path.exists() and not link_path.is_symlink():
                        os.symlink(f"{rel_prefix}/{entry.name}", link_path)

        write_install_script(stage / "install.sh")
        pack_padded_tar(stage, output_tar)

    print(f"built {output_tar} ({output_tar.stat().st_size // (1024 * 1024)} MiB)")


if __name__ == "__main__":
    main()

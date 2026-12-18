#!/usr/bin/env python3
"""Build the optional ARM64 OpenHarmony ArkUI SDK runtime bundle for on-device HAP builds.

Stages:
- Static aarch64-linux-musl OpenHarmony 7.0 native compilers (restool, es2abc, syscap_tool)
  and optional static ARM64 loopback `hdc` client built from pinned Apache-2.0
  OpenHarmony-v7.0-Release sources.
- Pinned Alpine edge aarch64 runtime packages (nodejs, openjdk17-jre-headless, zip, unzip, musl libs).
- Optional ARM64 C/C++ NDK (`--with-ndk`): pinned Alpine edge aarch64 Clang/LLD/LLVM 21,
  CMake, and Ninja paired with OpenHarmony API 26 `native/sysroot`, `libc++`, `compiler-rt`,
  and `ohos.toolchain.cmake` for on-device C++ NAPI builds inside `ohdev`.
- Architecture-independent OpenHarmony API 26 SDK assets (ets/api, ets/kits, ets/component,
  ets-loader JS, toolchains/lib JARs & debug keystore) and Hvigor 6.26.8 (with linux-arm64-musl oxc-resolver).
- Static ARM64 ohdev-enter, ohhap-ctl, ohhap CLI, and read-only bare git repo native-arkui.git.
"""

import argparse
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

HERE = Path(__file__).resolve().parent
MAC_DIR = HERE.parents[1]
REPO_ROOT = MAC_DIR.parent
NATIVE_ARKUI_SRC = HERE / "native-arkui"
AGENT_CHAT_SRC = HERE.parent / "AgentChat"

OPENHARMONY_TAG = "OpenHarmony-v7.0-Release"
ALPINE_ROOTS = ("nodejs", "openjdk17-jre-headless", "zip", "unzip")
ALPINE_NDK_ROOTS = ("clang21", "lld21", "llvm21", "cmake", "ninja-build")
NDK_LLVM_MAJOR = "21"
NDK_OHOS_CLANG_RT_VER = "15.0.4"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def should_ignore_sdk_entry(name: str) -> bool:
    if name in ("build-mac", "build-win", "fsevents", "test", "__pycache__", ".DS_Store"):
        return True
    if name.endswith((".dylib", ".exe", ".dll")):
        return True
    return False


def should_ignore_hvigor_entry(name: str) -> bool:
    if name in (".DS_Store", "__pycache__"):
        return True
    if name.endswith((".dylib", ".exe", ".dll")):
        return True
    if name.endswith(".node") and "linux-arm64-musl" not in name:
        return True
    return False


def locate_deveco_contents(explicit: Path | None) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(explicit)
    if os.environ.get("OHSDK_DEVECO_CONTENTS"):
        candidates.append(Path(os.environ["OHSDK_DEVECO_CONTENTS"]))
    candidates.append(Path.home() / "Applications/DevEco-Studio.app/Contents")
    candidates.append(Path("/Applications/DevEco-Studio.app/Contents"))
    for p in candidates:
        if (p / "sdk/default/openharmony/toolchains/lib/app_packing_tool.jar").is_file() and (
            p / "tools/hvigor/hvigor/bin/hvigor.js"
        ).is_file():
            return p
    raise SystemExit(
        "DevEco Studio OpenHarmony SDK/Hvigor not found; pass --deveco-contents or set OHSDK_DEVECO_CONTENTS"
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


def build_native_arkui_bare_repo(dest_bare: Path) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp) / "native-arkui"
        shutil.copytree(
            NATIVE_ARKUI_SRC,
            work,
            ignore=shutil.ignore_patterns(".hvigor", "build", "oh_modules", ".DS_Store"),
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
            ["git", "-C", str(work), "commit", "-m", "Initial native-arkui OpenHarmony application"],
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


def build_dev_desktop_bare_repo(dest_bare: Path, agentclient_so: Path | None = None) -> None:
    """Package owned Dev Desktop source as a standalone OpenHarmony candidate repo."""
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp) / "dev-desktop"
        shutil.copytree(
            AGENT_CHAT_SRC,
            work,
            ignore=shutil.ignore_patterns(".hvigor", "build", "oh_modules", ".DS_Store", ".cxx"),
        )
        # Remove CMakeLists/cpp source so on-device ARM64 Hvigor builds pure ArkTS with
        # prebuilt arm64-v8a libagentclient.so without needing x86_64 NDK clang, while
        # keeping entry/src/main/cpp/types/libagentclient and oh-package-lock.json5 so
        # Hvigor marks libagentclient.so as isSO=true in pkgContextInfo.json.
        cpp_types = work / "entry/src/main/cpp/types/libagentclient"
        oh_mod_dst = work / "entry/oh_modules/libagentclient.so"
        oh_mod_dst.mkdir(parents=True, exist_ok=True)
        if cpp_types.is_dir():
            for f in cpp_types.iterdir():
                if f.is_file():
                    shutil.copy2(f, oh_mod_dst / f.name)
        (work / "entry/src/main/cpp/CMakeLists.txt").unlink(missing_ok=True)
        (work / "entry/src/main/cpp/agentclient.cpp").unlink(missing_ok=True)

        # Stage prebuilt arm64-v8a native libs (libagentclient.so + libc++_shared.so) when provided.
        if agentclient_so:
            libs_dir = work / "entry/libs/arm64-v8a"
            if agentclient_so.is_dir():
                libs_dir.mkdir(parents=True, exist_ok=True)
                for so_file in sorted(agentclient_so.glob("*.so")):
                    shutil.copy2(so_file, libs_dir / so_file.name)
            elif agentclient_so.is_file():
                libs_dir.mkdir(parents=True, exist_ok=True)
                shutil.copy2(agentclient_so, libs_dir / agentclient_so.name)

        # Retarget candidate manifest strictly to com.sunfmin.agent.candidate (never stable).
        (work / "AppScope/app.json5").write_text(
            json.dumps({
                "app": {
                    "bundleName": "com.sunfmin.agent.candidate",
                    "vendor": "sunfmin",
                    "versionCode": 2000001,
                    "versionName": "1.0.1",
                    "icon": "$media:agent",
                    "label": "$string:app_name",
                }
            }, indent=2) + "\n",
            encoding="utf-8",
        )
        (work / "build-profile.json5").write_text(
            json.dumps({
                "app": {
                    "products": [{
                        "name": "default",
                        "compileSdkVersion": "26.0.0",
                        "compatibleSdkVersion": 24,
                        "targetSdkVersion": "26.0.0",
                        "runtimeOS": "OpenHarmony",
                        "buildOption": {
                            "strictMode": {
                                "caseSensitiveCheck": True,
                                "useNormalizedOHMUrl": True,
                            }
                        },
                    }],
                    "buildModeSet": [{"name": "debug"}],
                },
                "modules": [{
                    "name": "entry",
                    "srcPath": "./entry",
                    "targets": [{"name": "default", "applyToProducts": ["default"]}],
                }],
            }, indent=2) + "\n",
            encoding="utf-8",
        )
        (work / "entry/build-profile.json5").write_text(
            json.dumps({
                "apiType": "stageMode",
                "targets": [{"name": "default"}],
            }, indent=2) + "\n",
            encoding="utf-8",
        )
        (work / "entry/oh-package.json5").write_text(
            json.dumps({
                "name": "entry",
                "version": "1.0.1",
                "description": "OpenHarmony Dev Desktop Candidate Channel",
                "dependencies": {
                    "libagentclient.so": "file:./src/main/cpp/types/libagentclient",
                },
            }, indent=2) + "\n",
            encoding="utf-8",
        )
        (work / "entry/src/main/module.json5").write_text(
            json.dumps({
                "module": {
                    "name": "entry",
                    "type": "entry",
                    "mainElement": "EntryAbility",
                    "deviceTypes": ["default", "tablet"],
                    "deliveryWithInstall": True,
                    "installationFree": False,
                    "pages": "$profile:main_pages",
                    "abilities": [{
                        "name": "EntryAbility",
                        "srcEntry": "./ets/EntryAbility.ets",
                        "icon": "$media:agent",
                        "label": "$string:app_name",
                        "startWindowIcon": "$media:agent",
                        "startWindowBackground": "$color:background",
                        "exported": True,
                    }],
                }
            }, indent=2) + "\n",
            encoding="utf-8",
        )
        (work / "hvigor/hvigor-config.json5").write_text(
            json.dumps({"modelVersion": "26.0.0", "dependencies": {}}, indent=2) + "\n",
            encoding="utf-8",
        )
        (work / "hvigorfile.ts").write_text(
            "import { appTasks } from '@ohos/hvigor-ohos-plugin';\nexport default { system: appTasks, plugins: [] };\n",
            encoding="utf-8",
        )
        (work / "entry/hvigorfile.ts").write_text(
            "import { hapTasks } from '@ohos/hvigor-ohos-plugin';\nexport default { system: hapTasks, plugins: [] };\n",
            encoding="utf-8",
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
        subprocess.run(["git", "-C", str(work), "add", "-f", "."], check=True, env=env)
        subprocess.run(
            ["git", "-C", str(work), "commit", "-m", "Initial owned dev-desktop candidate source"],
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


def fetch_or_load_alpine_apks(
    cache_dir: Path,
    allow_fetch: bool,
    roots: tuple[str, ...] = ALPINE_ROOTS,
) -> list[Path]:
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
        if valid and paths:
            return paths
    if not allow_fetch:
        raise SystemExit(
            f"Pinned Alpine aarch64 APKs missing from {cache_dir}; pass --fetch to download"
        )

    def load_index(repo: str) -> tuple[dict[str, dict], dict[str, str]]:
        url = f"https://dl-cdn.alpinelinux.org/alpine/edge/{repo}/aarch64/APKINDEX.tar.gz"
        data = urllib.request.urlopen(url, timeout=30).read()
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tf:
            txt = tf.extractfile("APKINDEX").read().decode("utf-8")
        pkgs, prov = {}, {}
        for block in txt.strip().split("\n\n"):
            d: dict[str, str] = {}
            for line in block.splitlines():
                if ":" in line:
                    k, v = line.split(":", 1)
                    d[k] = v
            if "P" not in d:
                continue
            p = d["P"]
            d["_repo"] = repo
            pkgs[p] = d
            prov[p] = p
            for item in d.get("p", "").split():
                prov.setdefault(item.split("=")[0], p)
        return pkgs, prov

    mp, mpr = load_index("main")
    cp, cpr = load_index("community")
    pkgs = {**cp, **mp}
    prov = {**cpr, **mpr}

    seen: set[str] = set()
    queue = list(roots)
    while queue:
        name = queue.pop(0)
        if name in seen or name not in pkgs:
            continue
        seen.add(name)
        for dep in pkgs[name].get("D", "").split():
            if dep.startswith("!"):
                continue
            key = dep.split("=")[0].split(">")[0].split("<")[0].split("~")[0]
            target = prov.get(key)
            if target and target not in seen:
                queue.append(target)

    records = []
    paths = []
    for name in sorted(seen):
        d = pkgs[name]
        fn = f"{name}-{d['V']}.apk"
        dest = cache_dir / fn
        if not dest.is_file():
            url = f"https://dl-cdn.alpinelinux.org/alpine/edge/{d['_repo']}/aarch64/{fn}"
            tmp = cache_dir / f"{fn}.tmp"
            subprocess.run(["curl", "-fsSL", "--retry", "4", "--retry-delay", "1", "-o", str(tmp), url], check=True)
            tmp.replace(dest)
        records.append({
            "repo": d["_repo"],
            "pkg": name,
            "version": d["V"],
            "file": fn,
            "sha256": sha256_file(dest),
        })
        paths.append(dest)
    manifest.write_text(json.dumps(records, indent=2), encoding="utf-8")
    return paths


def extract_apk(apk_path: Path, dest_dir: Path) -> None:
    dest_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["bsdtar", "-xkf", str(apk_path), "-C", str(dest_dir), "--exclude=.*", "--no-same-owner"],
        check=True,
        stderr=subprocess.DEVNULL,
    )


def write_ndk_clang_wrapper(dest: Path, is_cxx: bool) -> None:
    real_bin = f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/{'clang++' if is_cxx else 'clang'}"
    cxx_flag = "1" if is_cxx else "0"
    script = f"""#!/bin/sh
# ARM64 OpenHarmony NDK Clang wrapper targeting aarch64-linux-ohos inside ohdev.
set -eu

REAL_BIN="{real_bin}"
IS_CXX="{cxx_flag}"
NATIVE="/opt/ohsdk/sdk/default/openharmony/native"
RES_DIR="/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/lib/clang/{NDK_LLVM_MAJOR}"

for arg in "$@"; do
  case "$arg" in
    --version|-dumpversion|-dumpmachine|--help)
      exec "$REAL_BIN" "$@"
      ;;
  esac
done

compile_only=0
has_sysroot=0
has_nostdincxx=0
has_nostdlib=0
has_nostdlibxx=0
expect_target=0

# Normalize versioned OHOS targets (e.g. aarch64-linux-ohos26.0.0 -> aarch64-linux-ohos)
# and inspect compile/link mode without mutating user argument order.
nargs=0
set -- "$@" --OHSDK_END_MARK--
while [ "$1" != "--OHSDK_END_MARK--" ]; do
  a="$1"
  shift
  if [ "$expect_target" = "1" ]; then
    expect_target=0
    case "$a" in
      aarch64-linux-ohos[0-9]*) a="aarch64-linux-ohos" ;;
    esac
  else
    case "$a" in
      -target) expect_target=1 ;;
      --target=aarch64-linux-ohos[0-9]*) a="--target=aarch64-linux-ohos" ;;
      -c|-S|-E|-M|-MM|-fsyntax-only) compile_only=1 ;;
      --sysroot=*|--sysroot) has_sysroot=1 ;;
      -nostdinc++) has_nostdincxx=1 ;;
      -nostdlib) has_nostdlib=1 ;;
      -nostdlib++) has_nostdlibxx=1 ;;
    esac
  fi
  set -- "$@" "$a"
done
shift

extra=""
add_flag() {{
  extra="$extra $1"
}}

add_flag "-resource-dir=$RES_DIR"
add_flag "-B$NATIVE/llvm/bin"
add_flag "-B$NATIVE/sysroot/usr/lib/aarch64-linux-ohos"
if [ "$has_sysroot" = "0" ]; then
  add_flag "--sysroot=$NATIVE/sysroot"
fi
if [ "$IS_CXX" = "1" ] && [ "$has_nostdincxx" = "0" ]; then
  add_flag "-nostdinc++"
  add_flag "-isystem"
  add_flag "$NATIVE/llvm/include/libcxx-ohos/include/c++/v1"
fi
if [ "$compile_only" = "0" ]; then
  if [ "$IS_CXX" = "1" ] && [ "$has_nostdlib" = "0" ] && [ "$has_nostdlibxx" = "0" ]; then
    add_flag "-stdlib=libc++"
  fi
  add_flag "-L$NATIVE/llvm/lib/aarch64-linux-ohos"
  add_flag "-L$NATIVE/llvm/lib/clang/{NDK_OHOS_CLANG_RT_VER}/lib/aarch64-linux-ohos"
  add_flag "-L$NATIVE/sysroot/usr/lib/aarch64-linux-ohos"
fi

# shellcheck disable=SC2086
exec "$REAL_BIN" $extra "$@"
"""
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text(script, encoding="utf-8")
    dest.chmod(0o755)


def stage_arm64_ndk(src_sdk: Path, ohsdk: Path, sdk_oh: Path, ndk_apks: list[Path]) -> None:
    src_native = src_sdk / "native"
    if not (src_native / "sysroot/usr/lib/aarch64-linux-ohos/libace_napi.z.so").is_file():
        raise SystemExit(f"OpenHarmony native sysroot missing under {src_native}")

    for apk in ndk_apks:
        extract_apk(apk, ohsdk)

    native_dst = sdk_oh / "native"
    native_dst.mkdir(parents=True, exist_ok=True)
    for fn in (
        "oh-uni-package.json",
        "compatible_config.json",
        "nativeapi_syscap_config.json",
        "ndk_system_capability.json",
    ):
        src_f = src_native / fn
        if src_f.is_file():
            shutil.copy2(src_f, native_dst / fn)

    # Stage CMake toolchain files + Platform/OHOS.cmake for upstream Alpine CMake
    cmake_tc_dst = native_dst / "build/cmake"
    shutil.copytree(src_native / "build/cmake", cmake_tc_dst)
    cmake_platform_dir = ohsdk / "usr/share/cmake/Modules/Platform"
    if cmake_platform_dir.is_dir():
        ohos_platform_candidates = list((src_native / "build-tools/cmake/share").glob("cmake-*/Modules/Platform/OHOS.cmake"))
        if ohos_platform_candidates:
            shutil.copy2(ohos_platform_candidates[0], cmake_platform_dir / "OHOS.cmake")
        else:
            (cmake_platform_dir / "OHOS.cmake").write_text("include(Platform/Linux)\n", encoding="utf-8")

    # Stage aarch64-linux-ohos sysroot headers & target stubs
    sysroot_dst = native_dst / "sysroot/usr"
    sysroot_dst.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_native / "sysroot/usr/include", sysroot_dst / "include")
    shutil.copytree(
        src_native / "sysroot/usr/lib/aarch64-linux-ohos",
        sysroot_dst / "lib/aarch64-linux-ohos",
    )
    # Alpine's patched Clang driver appends -lssp_nonshared on musl targets, while
    # OpenHarmony's musl libc.so already provides __stack_chk_fail directly. Provide
    # an empty archive (same pattern as libpthread.a/libdl.a in OHOS sysroot) so
    # -fstack-protector-strong links cleanly against OHOS libc.so.
    ssp_stub = sysroot_dst / "lib/aarch64-linux-ohos/libssp_nonshared.a"
    if not ssp_stub.exists():
        ssp_stub.write_bytes(b"!<arch>\n")

    # Stage OpenHarmony libc++ headers & aarch64-linux-ohos target C++/unwind/compiler-rt libraries
    llvm_dst = native_dst / "llvm"
    (llvm_dst / "include").mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_native / "llvm/include/libcxx-ohos", llvm_dst / "include/libcxx-ohos")
    if (src_native / "llvm/include/c++").is_dir():
        shutil.copytree(src_native / "llvm/include/c++", llvm_dst / "include/c++")

    target_lib_dst = llvm_dst / "lib/aarch64-linux-ohos"
    target_lib_dst.mkdir(parents=True, exist_ok=True)
    src_target_lib = src_native / "llvm/lib/aarch64-linux-ohos"
    for item in (
        "libc++.so",
        "libc++.a",
        "libc++_shared.so",
        "libc++_static.a",
        "libc++abi.a",
        "libc++experimental.a",
        "libunwind.a",
    ):
        src_item = src_target_lib / item
        if src_item.is_file():
            shutil.copy2(src_item, target_lib_dst / item)
    if (src_target_lib / "c++").is_dir():
        shutil.copytree(src_target_lib / "c++", target_lib_dst / "c++")

    rt_dst = llvm_dst / f"lib/clang/{NDK_OHOS_CLANG_RT_VER}/lib/aarch64-linux-ohos"
    rt_dst.mkdir(parents=True, exist_ok=True)
    src_rt = src_native / f"llvm/lib/clang/{NDK_OHOS_CLANG_RT_VER}/lib/aarch64-linux-ohos"
    for rt_file in ("libclang_rt.builtins.a", "clang_rt.crtbegin.o", "clang_rt.crtend.o"):
        if (src_rt / rt_file).is_file():
            shutil.copy2(src_rt / rt_file, rt_dst / rt_file)

    # Link OHOS compiler-rt into Alpine Clang 21's resource directory so --rtlib=compiler-rt resolves
    clang21_rt_lib = ohsdk / f"usr/lib/llvm{NDK_LLVM_MAJOR}/lib/clang/{NDK_LLVM_MAJOR}/lib"
    clang21_rt_lib.mkdir(parents=True, exist_ok=True)
    ohos_rt_rel = f"../../../../../../../sdk/default/openharmony/native/llvm/lib/clang/{NDK_OHOS_CLANG_RT_VER}/lib/aarch64-linux-ohos"
    ohos_rt_link = clang21_rt_lib / "aarch64-linux-ohos"
    if not ohos_rt_link.exists() and not ohos_rt_link.is_symlink():
        os.symlink(ohos_rt_rel, ohos_rt_link)
    linux_rt_dir = clang21_rt_lib / "linux"
    linux_rt_dir.mkdir(exist_ok=True)
    linux_builtins = linux_rt_dir / "libclang_rt.builtins-aarch64.a"
    if not linux_builtins.exists() and not linux_builtins.is_symlink():
        os.symlink("../aarch64-linux-ohos/libclang_rt.builtins.a", linux_builtins)

    # Wire ARM64 Clang/LLD/LLVM/CMake/Ninja into standard OpenHarmony NDK paths
    llvm_bin = llvm_dst / "bin"
    llvm_bin.mkdir(parents=True, exist_ok=True)
    write_ndk_clang_wrapper(llvm_bin / "clang", is_cxx=False)
    write_ndk_clang_wrapper(llvm_bin / "clang++", is_cxx=True)
    for name, target in (
        ("ld.lld", "/opt/ohsdk/usr/bin/ld.lld"),
        ("lld", "/opt/ohsdk/usr/bin/lld"),
        ("llvm-ar", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-ar"),
        ("llvm-ranlib", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-ranlib"),
        ("llvm-strip", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-strip"),
        ("llvm-objcopy", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-objcopy"),
        ("llvm-readelf", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-readelf"),
        ("llvm-nm", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-nm"),
    ):
        link = llvm_bin / name
        if link.exists() or link.is_symlink():
            link.unlink()
        os.symlink(target, link)

    cmake_bin = native_dst / "build-tools/cmake/bin"
    cmake_bin.mkdir(parents=True, exist_ok=True)
    for name, target in (
        ("cmake", "/opt/ohsdk/usr/bin/cmake"),
        ("ninja", "/opt/ohsdk/usr/lib/ninja-build/bin/ninja"),
    ):
        link = cmake_bin / name
        if link.exists() or link.is_symlink():
            link.unlink()
        os.symlink(target, link)

    # Expose convenient PATH symlinks under /opt/ohsdk/bin
    ohsdk_bin = ohsdk / "bin"
    ohsdk_bin.mkdir(exist_ok=True)
    for name, target in (
        ("clang", "/opt/ohsdk/sdk/default/openharmony/native/llvm/bin/clang"),
        ("clang++", "/opt/ohsdk/sdk/default/openharmony/native/llvm/bin/clang++"),
        ("ld.lld", "/opt/ohsdk/usr/bin/ld.lld"),
        ("llvm-ar", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-ar"),
        ("llvm-ranlib", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-ranlib"),
        ("llvm-strip", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-strip"),
        ("llvm-readelf", f"/opt/ohsdk/usr/lib/llvm{NDK_LLVM_MAJOR}/bin/llvm-readelf"),
        ("cmake", "/opt/ohsdk/usr/bin/cmake"),
        ("ninja", "/opt/ohsdk/usr/lib/ninja-build/bin/ninja"),
    ):
        link = ohsdk_bin / name
        if link.exists() or link.is_symlink():
            link.unlink()
        os.symlink(target, link)


def locate_native_arm64_bins(native_cache: Path) -> tuple[Path, Path, Path]:
    restool = native_cache / "restool"
    es2abc = native_cache / "es2abc"
    syscap = native_cache / "syscap_tool"
    missing = [str(p) for p in (restool, es2abc, syscap) if not p.is_file()]
    if missing:
        raise SystemExit(
            f"Static ARM64 OpenHarmony 7.0 native compiler binaries missing: {', '.join(missing)}; "
            f"pass --native-bin-dir with compiled aarch64-linux-musl restool, es2abc, syscap_tool"
        )
    return restool, es2abc, syscap


def write_install_script(dest: Path) -> None:
    script = """#!/bin/sh
# On-device installer for the optional ARM64 OpenHarmony ArkUI SDK runtime.
# Preserves /data/dev/projects and all protected system/desktop/terminal apps.
set -eu

SRC_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
DEV_ROOT="${OHDEV_ROOT:-/data/dev}"
RUNTIME="$DEV_ROOT/runtime"
OHSDK="$RUNTIME/ohsdk"
SOURCES="$DEV_ROOT/sources"

mkdir -p "$DEV_ROOT" "$RUNTIME/bin" "$RUNTIME/.mnt" "$SOURCES" /data/tools
chmod 0755 "$DEV_ROOT" "$RUNTIME" "$RUNTIME/bin" "$SOURCES"
chmod 0700 "$RUNTIME/.mnt"

if [ -x "$SRC_DIR/runtime/bin/ohdev-enter" ]; then
  cp "$SRC_DIR/runtime/bin/ohdev-enter" "$RUNTIME/bin/ohdev-enter"
  chmod 0755 "$RUNTIME/bin/ohdev-enter"
fi
if [ -x "$SRC_DIR/runtime/bin/ohapp" ]; then
  cp "$SRC_DIR/runtime/bin/ohapp" "$RUNTIME/bin/ohapp"
  chmod 0755 "$RUNTIME/bin/ohapp"
fi
cp "$SRC_DIR/runtime/bin/ohhap-ctl" "$RUNTIME/bin/ohhap-ctl"
cp "$SRC_DIR/runtime/bin/ohhap" "$RUNTIME/bin/ohhap"
chmod 0755 "$RUNTIME/bin/ohhap-ctl" "$RUNTIME/bin/ohhap"
ln -sf "$RUNTIME/bin/ohhap" /data/tools/ohhap
if [ -x "$SRC_DIR/runtime/bin/ohdesktop" ]; then
  cp "$SRC_DIR/runtime/bin/ohdesktop" "$RUNTIME/bin/ohdesktop"
  chmod 0755 "$RUNTIME/bin/ohdesktop"
  ln -sf "$RUNTIME/bin/ohdesktop" /data/tools/ohdesktop
fi

rm -rf "$OHSDK"
cp -RP "$SRC_DIR/runtime/ohsdk" "$OHSDK"
chown -R 0:0 "$OHSDK" "$RUNTIME/bin/ohhap" "$RUNTIME/bin/ohhap-ctl"
if [ -x "$RUNTIME/bin/ohdesktop" ]; then
  chown 0:0 "$RUNTIME/bin/ohdesktop"
fi
chmod -R a+rX,go-w "$OHSDK"
if [ -x "$OHSDK/bin/hdc" ]; then
  ln -sf "$OHSDK/bin/hdc" /data/tools/hdc
fi

if [ -d "$RUNTIME/base/usr/share" ] && [ -d "$OHSDK/usr/share/icu" ]; then
  rm -rf "$RUNTIME/base/usr/share/icu"
  ln -s /opt/ohsdk/usr/share/icu "$RUNTIME/base/usr/share/icu"
fi

if [ -d "$SRC_DIR/sources/native-arkui.git" ]; then
  rm -rf "$SOURCES/native-arkui.git"
  cp -RP "$SRC_DIR/sources/native-arkui.git" "$SOURCES/native-arkui.git"
  chown -R 0:0 "$SOURCES/native-arkui.git"
  chmod -R a+rX,go-w "$SOURCES/native-arkui.git"
fi

if [ -d "$SRC_DIR/sources/dev-desktop.git" ]; then
  rm -rf "$SOURCES/dev-desktop.git"
  cp -RP "$SRC_DIR/sources/dev-desktop.git" "$SOURCES/dev-desktop.git"
  chown -R 0:0 "$SOURCES/dev-desktop.git"
  chmod -R a+rX,go-w "$SOURCES/dev-desktop.git"
fi

printf 'installed ARM64 OpenHarmony ArkUI SDK runtime at %s\\n' "$OHSDK"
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
    deveco = locate_deveco_contents(Path(args.deveco_contents) if args.deveco_contents else None)
    apk_cache = Path(args.apk_cache).expanduser()
    ndk_apk_cache = Path(args.ndk_apk_cache).expanduser()
    native_cache = Path(args.native_bin_dir).expanduser()

    restool_bin, es2abc_bin, syscap_bin = locate_native_arm64_bins(native_cache)
    hdc_bin = native_cache / "hdc"
    if args.build_hdc and not hdc_bin.is_file():
        cmd = [sys.executable, str(HERE / "build_ohsdk_hdc.py"), "--output", str(hdc_bin)]
        if args.fetch:
            cmd.append("--fetch")
        subprocess.run(cmd, check=True)
    if args.require_hdc and not hdc_bin.is_file():
        raise SystemExit(
            f"Static ARM64 hdc binary missing at {hdc_bin}; run Mac/Guest/devspace/build_ohsdk_hdc.py --fetch or pass --build-hdc"
        )

    apks = fetch_or_load_alpine_apks(apk_cache, allow_fetch=args.fetch, roots=ALPINE_ROOTS)
    ndk_apks: list[Path] = []
    if args.with_ndk:
        ndk_apks = fetch_or_load_alpine_apks(ndk_apk_cache, allow_fetch=args.fetch, roots=ALPINE_NDK_ROOTS)

    with tempfile.TemporaryDirectory(prefix="ohsdk-stage-") as tmp:
        stage = Path(tmp)
        rt_bin = stage / "runtime/bin"
        ohsdk = stage / "runtime/ohsdk"
        rt_bin.mkdir(parents=True)
        ohsdk.mkdir(parents=True)

        # Build static ARM64 helpers
        build_static_c(HERE / "ohdev-enter.c", rt_bin / "ohdev-enter")
        build_static_c(HERE / "ohhap-ctl.c", rt_bin / "ohhap-ctl")
        shutil.copy2(HERE / "ohhap", rt_bin / "ohhap")
        (rt_bin / "ohhap").chmod(0o755)
        shutil.copy2(HERE / "ohdesktop", rt_bin / "ohdesktop")
        (rt_bin / "ohdesktop").chmod(0o755)
        shutil.copy2(HERE / "ohapp", rt_bin / "ohapp")
        (rt_bin / "ohapp").chmod(0o755)

        # Extract pinned Alpine aarch64 Node.js + OpenJDK 17 JRE + zip/unzip
        for apk in apks:
            extract_apk(apk, ohsdk)

        bin_dir = ohsdk / "bin"
        bin_dir.mkdir(exist_ok=True)
        for src_bin, name in ((restool_bin, "restool"), (es2abc_bin, "es2abc"), (syscap_bin, "syscap_tool")):
            shutil.copy2(src_bin, bin_dir / name)
            (bin_dir / name).chmod(0o755)
        if hdc_bin.is_file():
            shutil.copy2(hdc_bin, bin_dir / "hdc")
            (bin_dir / "hdc").chmod(0o755)

        # Stage OpenHarmony API 26 SDK (architecture-independent + ARM64 native compilers)
        src_sdk = deveco / "sdk/default/openharmony"
        sdk_default = ohsdk / "sdk/default"
        sdk_oh = sdk_default / "openharmony"
        sdk_oh.mkdir(parents=True)
        shutil.copy2(deveco / "sdk/default/sdk-pkg.json", sdk_default / "sdk-pkg.json")

        # Symlink API 26 paths required by runtimeOS: "OpenHarmony"
        os.symlink("default/openharmony", ohsdk / "sdk/26.0.0")
        os.symlink("default/openharmony", ohsdk / "sdk/26")

        tc_dst = sdk_oh / "toolchains"
        tc_dst.mkdir()
        shutil.copy2(restool_bin, tc_dst / "restool")
        (tc_dst / "restool").chmod(0o755)
        shutil.copy2(syscap_bin, tc_dst / "syscap_tool")
        (tc_dst / "syscap_tool").chmod(0o755)
        if hdc_bin.is_file():
            shutil.copy2(hdc_bin, tc_dst / "hdc")
            (tc_dst / "hdc").chmod(0o755)
        for fn in ("id_defined.json", "oh-uni-package.json", "restool_faq.json"):
            shutil.copy2(src_sdk / "toolchains" / fn, tc_dst / fn)
        shutil.copytree(src_sdk / "toolchains/lib", tc_dst / "lib")
        for sub in ("configcheck", "modulecheck", "rescheck", "syscapcheck"):
            src_sub = src_sdk / "toolchains" / sub
            if src_sub.is_dir():
                shutil.copytree(src_sub, tc_dst / sub)

        ets_dst = sdk_oh / "ets"
        ets_dst.mkdir()
        shutil.copy2(src_sdk / "ets/oh-uni-package.json", ets_dst / "oh-uni-package.json")
        for sub in ("api", "arkts", "component", "kits"):
            shutil.copytree(src_sdk / "ets" / sub, ets_dst / sub)

        shutil.copytree(
            src_sdk / "ets/build-tools/ets-loader",
            ets_dst / "build-tools/ets-loader",
            ignore=lambda _d, names: [n for n in names if should_ignore_sdk_entry(n)],
        )
        ark_bin = ets_dst / "build-tools/ets-loader/bin/ark/build/bin"
        ark_bin.mkdir(parents=True, exist_ok=True)
        shutil.copy2(es2abc_bin, ark_bin / "es2abc")
        (ark_bin / "es2abc").chmod(0o755)

        if args.with_ndk:
            stage_arm64_ndk(src_sdk, ohsdk, sdk_oh, ndk_apks)

        # Component metadata stubs for unused optional components (js, previewer, and native if --with-ndk omitted)
        stub_components = [("js", "Js"), ("previewer", "Previewer")]
        if not args.with_ndk:
            stub_components.append(("native", "Native"))
        for comp_path, disp in stub_components:
            comp_dir = sdk_oh / comp_path
            comp_dir.mkdir(exist_ok=True)
            (comp_dir / "oh-uni-package.json").write_text(
                json.dumps({
                    "apiVersion": "26",
                    "displayName": disp,
                    "meta": {"metaVersion": "3.0.2"},
                    "path": comp_path,
                    "platformVersion": "26.0.0",
                    "releaseType": "Release",
                    "version": "26.0.0.105",
                }, indent=2) + "\n",
                encoding="utf-8",
            )

        # Stage Hvigor 6.26.8 (keeping linux-arm64-musl oxc-resolver) + offline NODE_PATH symlinks
        shutil.copytree(
            deveco / "tools/hvigor",
            ohsdk / "hvigor",
            ignore=lambda _d, names: [n for n in names if should_ignore_hvigor_entry(n)],
        )
        nm_ohos = ohsdk / "node_modules/@ohos"
        nm_ohos.mkdir(parents=True)
        os.symlink("../../hvigor/hvigor", nm_ohos / "hvigor")
        os.symlink("../../hvigor/hvigor-ohos-plugin", nm_ohos / "hvigor-ohos-plugin")

        # Build read-only bare git repos for native-arkui sample app and owned dev-desktop candidate
        build_native_arkui_bare_repo(stage / "sources/native-arkui.git")
        agentclient_so = Path(args.agentclient_so).expanduser() if getattr(args, "agentclient_so", None) else None
        build_dev_desktop_bare_repo(stage / "sources/dev-desktop.git", agentclient_so=agentclient_so)

        write_install_script(stage / "install.sh")
        pack_padded_tar(stage, output_tar)

    print(f"built {output_tar} ({output_tar.stat().st_size // (1024 * 1024)} MiB)")
    return output_tar


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_build = sub.add_parser("build", help="build the ARM64 OpenHarmony ArkUI SDK runtime bundle tar")
    p_build.add_argument(
        "--output",
        default=str(MAC_DIR / ".build/ohsdk/ohsdk-bundle.tar"),
        help="output padded tar path",
    )
    p_build.add_argument("--deveco-contents", help="path to DevEco-Studio.app/Contents")
    p_build.add_argument(
        "--apk-cache",
        default="~/.cache/ohos-vz/ohsdk-apks",
        help="cache directory for pinned Alpine edge aarch64 APKs",
    )
    p_build.add_argument(
        "--ndk-apk-cache",
        default="~/.cache/ohos-vz/ohsdk-ndk-apks",
        help="cache directory for pinned Alpine edge aarch64 NDK APKs (clang21/lld21/llvm21/cmake/ninja-build)",
    )
    p_build.add_argument(
        "--native-bin-dir",
        default="~/.cache/ohos-vz/ohsdk-native/v7.0",
        help="directory holding static aarch64-linux-musl restool, es2abc, syscap_tool, and optional hdc",
    )
    p_build.add_argument(
        "--with-ndk",
        action="store_true",
        help="include optional ARM64 C/C++ NDK (clang/lld/llvm/cmake/ninja + OpenHarmony API 26 sysroot)",
    )
    p_build.add_argument(
        "--build-hdc",
        action="store_true",
        help="automatically build static ARM64 hdc via build_ohsdk_hdc.py if missing from --native-bin-dir",
    )
    p_build.add_argument(
        "--require-hdc",
        action="store_true",
        help="fail if static ARM64 hdc is absent from --native-bin-dir",
    )
    p_build.add_argument("--fetch", action="store_true", help="allow downloading pinned APKs if missing from cache")
    p_build.add_argument(
        "--agentclient-so",
        help="optional prebuilt arm64-v8a libagentclient.so staged into dev-desktop.git",
    )
    p_build.set_defaults(func=cmd_build)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()

#!/usr/bin/env bash
# Offline guest-side tests that run on macOS without a VM, SDK download or private image.
# Future guest logic tests extend this script.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
mac=$(cd "$here/../.." && pwd)
out="$mac/.build/guest-tests"
mkdir -p "$out"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 "$here/rfb_test.cpp" -o "$out/rfb_test"
"$out/rfb_test"

clang -std=c11 -Wall -Wextra -Werror -Wno-unknown-warning-option -Wno-unterminated-string-initialization -O2 "$here/audio_adapter_test.c" -o "$out/audio_adapter_test"
"$out/audio_adapter_test"

clang -std=c11 -Wall -Wextra -Werror -O2 "$here/devspace_test.c" -o "$out/devspace_test"
"$out/devspace_test"

clang -std=c11 -Wall -Wextra -Werror -O2 "$here/app_release_test.c" -o "$out/app_release_test"
"$out/app_release_test"

clang -std=c11 -Wall -Wextra -Werror -O2 "$here/hap_policy_test.c" -o "$out/hap_policy_test"
"$out/hap_policy_test"

clang -std=c11 -Wall -Wextra -Werror -O2 "$mac/Guest/devspace/ohhap-ctl.c" -o "$out/ohhap-ctl"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 "$mac/Guest/agent/ohdev-guard.cpp" -o "$out/ohdev-guard"
"$out/ohdev-guard" --check "zig build test" >/dev/null
if "$out/ohdev-guard" --check "git push origin main" >/dev/null 2>&1; then
	echo "ohdev-guard failed to block git push" >&2
	exit 1
fi
if "$out/ohdev-guard" --check "cat /run/codex-home/auth.json" >/dev/null 2>&1; then
	echo "ohdev-guard failed to block auth.json read" >&2
	exit 1
fi
if "$out/ohdev-guard" --check "sh -c 'git push origin main'" >/dev/null 2>&1; then
	echo "ohdev-guard failed to block nested sh -c git push" >&2
	exit 1
fi
if "$out/ohdev-guard" --check "echo '{}' > .ohdev/policy.json" >/dev/null 2>&1; then
	echo "ohdev-guard failed to block policy file tamper" >&2
	exit 1
fi
if "$out/ohdev-guard" --check "ohdesktop build-and-try p1 a1" >/dev/null 2>&1; then
	echo "ohdev-guard failed to block ohdesktop system command" >&2
	exit 1
fi
if "$out/ohdev-guard" --check "cat /data/dev/agent/desktop_self_update.json" >/dev/null 2>&1; then
	echo "ohdev-guard failed to block desktop_self_update.json access" >&2
	exit 1
fi

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/agent_test.cpp" -o "$out/agent_test"
"$out/agent_test" "$mac/Tests/standins/codex-standin" "$out/ohdev-guard"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/selection_handoff_test.cpp" -o "$out/selection_handoff_test"
"$out/selection_handoff_test"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/fullstack_test.cpp" -o "$out/fullstack_test"
"$out/fullstack_test" "$mac/Tests/standins/codex-standin" "$out/ohdev-guard"

clang -std=c11 -Wall -Wextra -Werror -O2 "$here/autonomous_boot_test.c" -o "$out/autonomous_boot_test"
"$out/autonomous_boot_test"

clang -std=c11 -Wall -Wextra -Werror -O2 "$mac/Guest/boot/ohdev-doctor.c" -o "$out/ohdev-doctor"
"$out/ohdev-doctor" --json --root /nonexistent >/dev/null 2>&1 || true

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/coordinator_test.cpp" -o "$out/coordinator_test"
"$out/coordinator_test" "$out/ohdev-guard"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/dev_desktop_test.cpp" -o "$out/dev_desktop_test"
"$out/dev_desktop_test" "$out/ohdev-guard"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/desktop_self_update_test.cpp" -o "$out/desktop_self_update_test"
"$out/desktop_self_update_test"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/power_scheduler_test.cpp" -o "$out/power_scheduler_test"
"$out/power_scheduler_test"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread "$here/system_capture_test.cpp" -o "$out/system_capture_test"
"$out/system_capture_test" "$mac/Tests/standins/codex-standin" "$mac/Tests/standins/whisper-standin" "$out/ohdev-guard"

# Check syntax of guest POSIX shell scripts without executing them.
for script in \
	"$mac/Guest/build.sh" \
	"$mac/Guest/check-pointer.sh" \
	"$mac/Guest/agent/ohagent-ctl" \
	"$mac/Guest/agent/ohcapture" \
	"$mac/Guest/boot/ohdev-bootd" \
	"$mac/Guest/devspace/ohdev" \
	"$mac/Guest/devspace/ohsvc" \
	"$mac/Guest/devspace/ohapp" \
	"$mac/Guest/devspace/ohhap" \
	"$mac/Guest/devspace/ohdesktop" \
	"$mac/Guest/ghostty/enter" \
	"$mac/Guest/ghostty/launch" \
	"$mac/Guest/ghostty/session" \
	"$mac/Guest/ghostty/start" \
	"$mac/Guest/ghostty/startghost" \
	"$mac/Guest/ghostty/talk"; do
	sh -n "$script"
done

# Check syntax of guest Python preparation scripts without writing __pycache__ into the tree.
python3 -B - "$out" "$mac/Guest/Audio/prepare.py" "$mac/Guest/Launcher/prepare.py" "$mac/Guest/boot/prepare_vendor.py" "$mac/Guest/devspace/prepare.py" "$mac/Guest/devspace/prepare-toolchains.py" "$mac/Guest/devspace/prepare_ohsdk.py" "$mac/Guest/devspace/build_ohsdk_hdc.py" "$mac/Guest/agent/prepare.py" "$mac/Tests/standins/codex-standin" "$mac/Tests/standins/whisper-standin" "$mac/../scripts/verify-circle-to-fix.py" "$mac/../scripts/verify-coordinator-handoff.py" "$mac/../scripts/verify-dev-desktop.py" "$mac/../scripts/verify-system-capture-voice.py" "$mac/../scripts/verify-autonomous-boot.py" "$mac/../scripts/verify-lockscreen-power.py" "$mac/../scripts/verify-native-arkui.py" "$mac/../scripts/verify-fullstack.py" "$mac/../scripts/verify-ohsdk-optional.py" "$mac/../scripts/verify-desktop-self-update.py" <<'PY'
import os
import py_compile
import sys

out_dir = sys.argv[1]
for index, path in enumerate(sys.argv[2:]):
    cfile = os.path.join(out_dir, f"guest_script_{index}.pyc")
    py_compile.compile(path, cfile=cfile, doraise=True)
PY

# Verify devspace helper logic and sample bare repo generation offline.
python3 -B - "$mac/Guest/devspace" <<'PY'
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

devspace_dir = Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("devspace_prepare", devspace_dir / "prepare.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

assert mod.apk_package_name("bash-5.3.9-r2.apk") == "bash"
assert mod.apk_package_name("bash-binsh-5.3.9-r2.apk") == "bash-binsh"
assert mod.apk_package_name("git-2.56.1-r0.apk") == "git"
assert mod.apk_package_name("git-init-template-2.56.1-r0.apk") == "git-init-template"
assert mod.apk_package_name("ca-certificates-bundle-20261020-r0.apk") == "ca-certificates-bundle"
assert mod.apk_package_name("not-an-apk") is None

with tempfile.TemporaryDirectory() as tmp:
    bare = Path(tmp) / "zig-math.git"
    mod.build_sample_bare_repo(bare)
    assert (bare / "HEAD").is_file()
    files = subprocess.check_output(
        ["git", "--git-dir", str(bare), "ls-tree", "-r", "--name-only", "main"],
        text=True,
    ).splitlines()
    assert "build.zig" in files and "src/math.zig" in files

    focus_bare = Path(tmp) / "focus-timer.git"
    mod.build_focus_timer_bare_repo(focus_bare)
    assert (focus_bare / "HEAD").is_file()
    focus_files = subprocess.check_output(
        ["git", "--git-dir", str(focus_bare), "ls-tree", "-r", "--name-only", "main"],
        text=True,
    ).splitlines()
    for needed in ("build.zig", "src/main.zig", "src/timer.zig", "src/ui.zig", "src/rfb.zig", "src/png.zig"):
        assert needed in focus_files, f"missing {needed} in focus-timer.git"

    inst = Path(tmp) / "install.sh"
    mod.write_install_script(inst)
    subprocess.run(["sh", "-n", str(inst)], check=True)
print("guest devspace packaging checks passed")
PY
python3 -B - "$mac/Guest/agent" <<'PY'
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

agent_dir = Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("agent_prepare", agent_dir / "prepare.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

with tempfile.TemporaryDirectory() as tmp:
    inst = Path(tmp) / "install.sh"
    mod.write_install_script(inst)
    subprocess.run(["sh", "-n", str(inst)], check=True)
print("guest agent packaging checks passed")
PY
python3 -B - "$mac/Guest/boot" <<'PY'
import importlib.util
from pathlib import Path
import sys

boot_dir = Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("boot_prepare_vendor", boot_dir / "prepare_vendor.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
cfg = mod.validate_init_cfg(boot_dir / "ohdev_boot.cfg")
assert cfg["services"][0]["name"] == "ohdev_boot"
print("guest boot init cfg checks passed")
PY
if command -v zig >/dev/null 2>&1; then
	(cd "$mac/Guest/devspace/focus-timer" && zig build test --cache-dir "$out/focus-zig-cache")
	echo "focus-timer zig unit tests passed"
fi
python3 -B - "$mac/Guest/devspace" <<'PY'
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

devspace_dir = Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("ohsdk_prepare", devspace_dir / "prepare_ohsdk.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

assert mod.should_ignore_sdk_entry("build-mac")
assert mod.should_ignore_sdk_entry("libhilog.dylib")
assert not mod.should_ignore_sdk_entry("ark_utils.js")
assert mod.should_ignore_hvigor_entry("resolver.darwin-arm64.node")
assert not mod.should_ignore_hvigor_entry("resolver.linux-arm64-musl.node")
assert not mod.should_ignore_hvigor_entry("win32.js")

with tempfile.TemporaryDirectory() as tmp:
    bare = Path(tmp) / "native-arkui.git"
    mod.build_native_arkui_bare_repo(bare)
    assert (bare / "HEAD").is_file()
    files = subprocess.check_output(
        ["git", "--git-dir", str(bare), "ls-tree", "-r", "--name-only", "main"],
        text=True,
    ).splitlines()
    for needed in (
        "AppScope/app.json5",
        "build-profile.json5",
        "entry/src/main/module.json5",
        "entry/src/main/ets/entryability/EntryAbility.ets",
        "entry/src/main/ets/model/WorkshopModel.ets",
        "entry/src/main/ets/pages/Index.ets",
        "tests/model.test.mjs",
    ):
        assert needed in files, f"missing {needed} in native-arkui.git"
    desktop_bare = Path(tmp) / "dev-desktop.git"
    mod.build_dev_desktop_bare_repo(desktop_bare)
    assert (desktop_bare / "HEAD").is_file()
    dfiles = subprocess.check_output(
        ["git", "--git-dir", str(desktop_bare), "ls-tree", "-r", "--name-only", "main"],
        text=True,
    ).splitlines()
    for needed in (
        "AppScope/app.json5",
        "build-profile.json5",
        "entry/src/main/module.json5",
        "entry/src/main/ets/EntryAbility.ets",
        "entry/src/main/ets/DesktopTaskSort.ets",
        "entry/src/main/ets/Home.ets",
        "entry/oh_modules/libagentclient.so/index.d.ts",
        "tests/desktop_model.test.mjs",
    ):
        assert needed in dfiles, f"missing {needed} in dev-desktop.git"
    inst = Path(tmp) / "install.sh"
    mod.write_install_script(inst)
    subprocess.run(["sh", "-n", str(inst)], check=True)
    assert "/data/tools/hdc" in inst.read_text(encoding="utf-8")

    # Verify ARM64 NDK clang / clang++ wrappers pass syntax checks and normalize flags properly.
    clang_w = Path(tmp) / "clang"
    clangxx_w = Path(tmp) / "clang++"
    mod.write_ndk_clang_wrapper(clang_w, is_cxx=False)
    mod.write_ndk_clang_wrapper(clangxx_w, is_cxx=True)
    subprocess.run(["sh", "-n", str(clang_w)], check=True)
    subprocess.run(["sh", "-n", str(clangxx_w)], check=True)

    # Execute generated wrapper against a local arg-echo stand-in.
    fake_real = Path(tmp) / "fake-clang"
    fake_real.write_text("#!/bin/sh\nprintf '%s\\n' \"$@\"\n", encoding="utf-8")
    fake_real.chmod(0o755)
    test_cxx = Path(tmp) / "test-clang++"
    test_cxx.write_text(
        clangxx_w.read_text(encoding="utf-8").replace(
            'REAL_BIN="/opt/ohsdk/usr/lib/llvm21/bin/clang++"',
            f'REAL_BIN="{fake_real}"',
        ),
        encoding="utf-8",
    )
    test_cxx.chmod(0o755)
    ver_out = subprocess.check_output([str(test_cxx), "--version"], text=True).splitlines()
    assert ver_out == ["--version"], f"unexpected --version passthrough: {ver_out}"
    compile_out = subprocess.check_output(
        [str(test_cxx), "--target=aarch64-linux-ohos26.0.0", "-c", "foo.cpp"], text=True
    ).splitlines()
    assert "--target=aarch64-linux-ohos" in compile_out
    assert "-nostdinc++" in compile_out
    assert any("libcxx-ohos/include/c++/v1" in a for a in compile_out)
    assert not any(a.startswith("-L") for a in compile_out)
    link_out = subprocess.check_output(
        [str(test_cxx), "-target", "aarch64-linux-ohos26.0.0", "foo.o", "-o", "libfoo.so"], text=True
    ).splitlines()
    assert "aarch64-linux-ohos" in link_out
    assert "-stdlib=libc++" in link_out
    assert any(a.endswith("/llvm/lib/aarch64-linux-ohos") for a in link_out)

    # Verify static ARM64 hdc builder metadata and ELF checker offline.
    hdc_spec = importlib.util.spec_from_file_location("ohsdk_hdc", devspace_dir / "build_ohsdk_hdc.py")
    hdc_mod = importlib.util.module_from_spec(hdc_spec)
    hdc_spec.loader.exec_module(hdc_mod)
    assert len(hdc_mod.SRC_ARCHIVES) >= 3
    for _fname, (_url, digest) in hdc_mod.SRC_ARCHIVES.items():
        assert len(digest) == 64 and all(c in "0123456789abcdef" for c in digest)
    good_elf = Path(tmp) / "good.elf"
    good_elf.write_bytes(b"\x7fELF\x02\x01\x01" + b"\x00" * 11 + (183).to_bytes(2, "little") + b"\x00" * 44)
    hdc_mod.verify_static_aarch64_elf(good_elf)
    bad_elf = Path(tmp) / "bad.elf"
    bad_elf.write_bytes(b"\x7fELF\x02\x01\x01" + b"\x00" * 11 + (62).to_bytes(2, "little") + b"\x00" * 44)
    try:
        hdc_mod.verify_static_aarch64_elf(bad_elf)
        raise AssertionError("expected x86_64 ELF to be rejected")
    except SystemExit:
        pass
print("guest ohsdk packaging checks passed")
PY
# Verify ohhap loopback hdc routing and exit-code propagation offline with stand-ins.
python3 -B - "$mac/Guest/devspace/ohhap" <<'PY'
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ohhap = Path(sys.argv[1])
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    bin_dir = t / "bin"
    bin_dir.mkdir()
    log = t / "hdc.log"
    # Fake bm that simulates fTokenId=0 failure on direct invocation
    fake_bm = bin_dir / "bm"
    fake_bm.write_text("#!/bin/sh\necho 'error: failed to get information and the parameters may be wrong.' >&2\nexit 1\n", encoding="utf-8")
    fake_bm.chmod(0o755)
    # Fake hdc that handles tconn and shell commands with CRLF + sentinel
    fake_hdc = bin_dir / "hdc"
    fake_hdc.write_text(
        f"""#!/bin/sh
printf '%s\\n' "$*" >> "{log}"
for a in "$@"; do
  case "$a" in
    tconn) printf 'Connect OK\\r\\n'; exit 0 ;;
  esac
done
while [ $# -gt 0 ]; do
  if [ "$1" = "shell" ]; then
    shift
    case "$1" in
      *"'fail-case'"*) printf 'simulated fail\\r\\n__OHHAP_RC=7__\\r\\n'; exit 0 ;;
      *) printf 'routed-ok: %s\\r\\n__OHHAP_RC=0__\\r\\n' "$1"; exit 0 ;;
    esac
  fi
  shift
done
exit 0
""",
        encoding="utf-8",
    )
    fake_hdc.chmod(0o755)
    # Source only helper functions from ohhap (everything before dispatch at `sub="${1:-}"`)
    src = ohhap.read_text(encoding="utf-8").split('\nsub="${1:-}"', 1)[0]
    helper = t / "ohhap_helpers.sh"
    helper.write_text(src + "\n", encoding="utf-8")
    env = {
        **os.environ,
        "PATH": f"{bin_dir}:{os.environ.get('PATH', '')}",
        "OHDEV_ROOT": str(t / "dev"),
        "OHHAP_HDC_BIN": str(fake_hdc),
        "OHHAP_HDC_HOME": str(t / "hdc-home"),
        "OHHAP_TMP_DIR": str(t),
    }
    # Use a local tmp path override if /data/local/tmp isn't writable on macOS
    patched = src.replace("/data/local/tmp", str(t))
    helper.write_text(patched + "\n", encoding="utf-8")
    out = subprocess.check_output(
        ["sh", "-eu", "-c", f'. "{helper}"; run_bm dump -n com.sunfmin.ohoslab'],
        env=env,
        text=True,
    )
    assert "routed-ok:" in out and "com.sunfmin.ohoslab" in out, f"unexpected output: {out}"
    assert "\r" not in out
    rc = subprocess.run(
        ["sh", "-eu", "-c", f'. "{helper}"; run_bm dump -n fail-case'],
        env=env,
        capture_output=True,
        text=True,
    ).returncode
    assert rc == 7, f"expected propagated rc=7, got {rc}"
    assert "127.0.0.1:55555" in log.read_text(encoding="utf-8")
print("guest ohhap loopback hdc routing checks passed")
PY
if command -v node >/dev/null 2>&1; then
	node --test "$mac/Guest/devspace/native-arkui/tests/model.test.mjs"
	echo "native-arkui unit tests passed"
	node --test "$mac/Guest/AgentChat/tests/desktop_model.test.mjs"
	echo "dev-desktop unit tests passed"
fi
echo "guest script syntax checks passed"

#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for authorized Dev Desktop self-modification.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest), optional HTTPS proxy
tunnel (hdc rport for real Codex API), and observation (snapshot_display / dumpLayout).
ZERO Mac ArkUI builds occur for candidate desktop edits: all AI edits, regression tests
(`node --test`), ARM64 Hvigor + restool + syscap_tool + es2abc + packing + hap-sign-tool.jar,
manifest/signer checks, native `bm install` of `com.sunfmin.agent.candidate`, trial, keep,
manual undo, reboot persistence, and all 4 failure auto-recoveries execute inside the isolated
ARM64 OpenHarmony 7.0 guest clone (never touching user devices or the active daily desktop).
"""

from __future__ import annotations

import argparse
import base64
import importlib.util
import json
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import zipfile

REPO_ROOT = Path(__file__).resolve().parent.parent
MAC_DIR = REPO_ROOT / "Mac"


def load_vm_helpers():
    spec = importlib.util.spec_from_file_location(
        "verify_circle_to_fix", REPO_ROOT / "scripts/verify-circle-to-fix.py"
    )
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def ohagent_call(vm, payload: dict, timeout: int = 180) -> dict:
    raw = json.dumps(payload, ensure_ascii=False)
    b64 = base64.b64encode(raw.encode("utf-8")).decode("ascii")
    out = vm.shell(f"printf '%s' '{b64}' | base64 -d | /data/tools/ohagent -", timeout=timeout)
    out = out.strip()
    idx = out.find("{")
    if idx < 0:
        raise RuntimeError(f"Non-JSON ohagent output: {out[:400]}")
    return json.loads(out[idx:])


def wait_for_desktop_ui(vm, helpers, bundle: str, *, extra_params: str = "", timeout_s: float = 45.0) -> dict:
    cmd = f"aa start -b {bundle} -a EntryAbility {extra_params}".strip()
    deadline = time.monotonic() + timeout_s
    attempt = 0
    last_aa = ""
    while time.monotonic() < deadline:
        if attempt % 4 == 0:
            last_aa = vm.shell(cmd, check=False)
        attempt += 1
        time.sleep(1.3)
        try:
            tree = vm.dump_layout()
            if bundle == "com.sunfmin.agent.candidate":
                if (helpers.find_node(tree, node_id="badge_candidate_channel") is not None
                        or helpers.find_node(tree, node_id="banner_candidate_trial") is not None):
                    time.sleep(0.8)
                    return tree
            elif (helpers.find_node(tree, node_id="btn_self_modify_desktop") is not None
                    or helpers.find_node(tree, node_id="text_header_project") is not None
                    or helpers.find_node(tree, node_id="text_self_mod_title") is not None):
                time.sleep(0.8)
                return tree
        except Exception:
            pass
    diag = vm.shell("hilog -x 2>/dev/null | grep -iE 'agent|sunfmin|JsError|TypeError|crash' | tail -n 25 || true", check=False)
    raise RuntimeError(f"{bundle} failed to reach foreground: {last_aa}\nHILOG:\n{diag}")


def tap_node(vm, helpers, tree: dict, **kwargs) -> bool:
    node = helpers.find_node(tree, **kwargs)
    if node is None:
        return False
    b = helpers.parse_bounds((node.get("attributes") or {}).get("bounds", ""))
    if not b:
        return False
    cx = (b[0] + b[2]) // 2
    cy = (b[1] + b[3]) // 2
    vm.shell(f"uitest uiInput click {cx} {cy}", check=False)
    time.sleep(0.9)
    return True


def collect_task_button_y(node: dict, out: dict[str, int], helpers) -> None:
    attrs = node.get("attributes") or {}
    nid = attrs.get("id") or ""
    if nid.startswith("btn_open_task_"):
        b = helpers.parse_bounds(attrs.get("bounds", ""))
        if b:
            out[nid] = b[1]
    for ch in node.get("children") or []:
        collect_task_button_y(ch, out, helpers)


def capture_screen(vm, out_dir: Path, filename: str, screen: str, state: str,
                   appearance: str, orientation: str, width: int, height: int,
                   manifest_images: dict[str, dict], report_shots: list[dict]) -> Path:
    dest = out_dir / filename
    vm.snapshot_png(dest)
    manifest_images[filename] = {
        "screen": screen,
        "state": state,
        "variants": {
            "appearance": appearance,
            "orientation": orientation,
            "size": f"{width}x{height}",
            "width": "wide" if width >= 720 and width > height else "narrow",
        },
        "scale": 1,
    }
    report_shots.append({
        "file": filename,
        "screen": screen,
        "state": state,
        "appearance": appearance,
        "orientation": orientation,
        "size": f"{width}x{height}",
    })
    return dest


def ensure_artifacts(tmp_root: Path, reuse_bundles: bool = False) -> tuple[Path, Path, Path, Path]:
    ohvz = REPO_ROOT / ".build/release/ohvz"
    if not ohvz.is_file():
        subprocess.run([str(REPO_ROOT / "scripts/build-launcher.sh")], check=True)

    agent_hap = MAC_DIR / "Guest/AgentChat/entry/build/default/outputs/default/entry-default-unsigned.hap"
    if not agent_hap.is_file():
        raise SystemExit(f"Stable AgentChat HAP missing at {agent_hap}; build Mac/Guest/AgentChat first")

    # Extract prebuilt arm64-v8a native libs (libagentclient.so + libc++_shared.so) from baseline
    # AgentChat HAP so on-device ARM64 Hvigor builds pure ArkTS candidate edits without x86_64 NDK.
    extracted_libs = tmp_root / "arm64-v8a"
    extracted_libs.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(agent_hap, "r") as zf:
        for name in zf.namelist():
            if name.startswith("libs/arm64-v8a/") and name.endswith(".so"):
                (extracted_libs / Path(name).name).write_bytes(zf.read(name))

    devspace_tar = MAC_DIR / ".build/devspace/devspace-standalone.tar"
    if not devspace_tar.is_file():
        subprocess.run(
            ["python3", str(MAC_DIR / "Guest/devspace/prepare.py"), "build",
             "--standalone-base", "--fetch", "--output", str(devspace_tar)],
            check=True,
        )

    agent_tar = MAC_DIR / ".build/agent/agent-bundle.tar"
    if not (reuse_bundles and agent_tar.is_file()):
        subprocess.run(
            ["python3", str(MAC_DIR / "Guest/agent/prepare.py"), "build", "--output", str(agent_tar)],
            check=True,
        )

    ohsdk_tar = MAC_DIR / ".build/ohsdk/ohsdk-bundle.tar"
    if not (reuse_bundles and ohsdk_tar.is_file()):
        subprocess.run(
            ["python3", str(MAC_DIR / "Guest/devspace/prepare_ohsdk.py"), "build",
             "--output", str(ohsdk_tar), "--agentclient-so", str(extracted_libs)],
            check=True,
        )

    return devspace_tar, agent_tar, ohsdk_tar, agent_hap


def main() -> None:
    helpers = load_vm_helpers()
    main_repo = helpers.find_main_repo()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", default=str(main_repo / "build/oniro/img/images"),
                        help="read-only directory with clean factory Oniro ARM64 images")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/desktop-self-update"),
                        help="directory for rendered screenshots, lightbox.json, and report.json")
    parser.add_argument("--auth-file", default=str(Path.home() / ".codex/auth.json"))
    parser.add_argument("--proxy-port", type=int, default=7890)
    parser.add_argument("--hdc-port", type=int, default=58591)
    parser.add_argument("--revtun-port", type=int, default=59591)
    parser.add_argument("--real-model", action="store_true", default=True,
                        help="use real Codex model inside non-privileged ohdev sandbox")
    parser.add_argument("--no-real-model", dest="real_model", action="store_false")
    parser.add_argument("--reuse-bundles", action="store_true",
                        help="reuse existing Mac/.build/{agent,ohsdk} tarballs if already built")
    args = parser.parse_args()

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    images_dir = helpers.locate_images_dir(args.images_dir)
    hdc_bin = helpers.locate_hdc()
    auth_file = Path(args.auth_file)
    if args.real_model and not auth_file.is_file():
        raise SystemExit(f"Codex auth file missing at {auth_file}; pass --no-real-model or configure auth")

    report: dict = {
        "environment": "Apple Silicon Virtualization.framework isolated APFS clone (Oniro 7.0 ARM64 VM, NOT physical device)",
        "real_model": args.real_model,
        "timings_sec": {},
        "checks": {},
        "recoveries": {},
        "screenshots": [],
    }
    manifest_images: dict[str, dict] = {}
    t_all = time.monotonic()

    with tempfile.TemporaryDirectory(prefix="ohos-desktop-selfmod-") as tmp_str:
        tmp_root = Path(tmp_str)
        t0 = time.monotonic()
        print("[1/10] Packaging ARM64 devspace, agent, and ohsdk (with dev-desktop.git)...", flush=True)
        devspace_tar, agent_tar, ohsdk_tar, agent_hap = ensure_artifacts(tmp_root, reuse_bundles=args.reuse_bundles)
        report["timings_sec"]["prepare_bundles"] = round(time.monotonic() - t0, 2)

        revtun_bin = tmp_root / "revtun"
        helpers.build_revtun(revtun_bin)
        setup_tar = tmp_root / "setup.tar"
        helpers.pack_setup_tar(setup_tar, [(revtun_bin, "revtun"), (agent_hap, "agent.hap")])

        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.bind(("127.0.0.1", 0))
            hdc_server_port = s.getsockname()[1]
        hdc_wrapper = tmp_root / "hdc-iso"
        hdc_wrapper.write_text(
            f"#!/bin/sh\nexec '{hdc_bin}' -s 127.0.0.1:{hdc_server_port} \"$@\"\n",
            encoding="utf-8",
        )
        hdc_wrapper.chmod(0o755)
        subprocess.run([str(hdc_wrapper), "start"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        vm = helpers.IsolatedVM(
            tmp_root, images_dir, str(hdc_wrapper), args.hdc_port, args.revtun_port,
            [setup_tar, devspace_tar, agent_tar, ohsdk_tar],
        )

        try:
            # ---- Phase 1: Boot isolated Landscape VM (1280x800) & Install ----
            print("[2/10] Booting isolated landscape VM (1280x800) from factory clone...", flush=True)
            report["timings_sec"]["boot_landscape_vm"] = vm.boot(1280, 800, attach_setup=True)

            t0 = time.monotonic()
            print("[3/10] Installing devspace, ohsdk, agent runtime & stable com.sunfmin.agent inside guest...", flush=True)
            # Extract, install, and remove each bundle sequentially to keep peak /data usage low.
            vm.shell(
                "mkdir -p /data/local/tmp/ds && tar -xf /dev/block/vdf -C /data/local/tmp/ds && "
                "sh /data/local/tmp/ds/install.sh --no-enable && rm -rf /data/local/tmp/ds",
                timeout=120,
            )
            vm.shell(
                "mkdir -p /data/local/tmp/ag && tar -xf /dev/block/vdg -C /data/local/tmp/ag && "
                "sh /data/local/tmp/ag/install.sh --no-start && rm -rf /data/local/tmp/ag",
                timeout=120,
            )
            vm.shell(
                "mkdir -p /data/local/tmp/sdk && tar -xf /dev/block/vdh -C /data/local/tmp/sdk && "
                "sh /data/local/tmp/sdk/install.sh && rm -rf /data/local/tmp/sdk",
                timeout=150,
            )
            vm.shell(
                "mkdir -p /data/local/tmp/setup && tar -xf /dev/block/vde -C /data/local/tmp/setup",
                timeout=60,
            )
            install_out = vm.shell("bm install -r -p /data/local/tmp/setup/agent.hap", timeout=60)
            assert "install bundle successfully" in install_out, f"Stable agent install failed: {install_out}"
            vm.shell("rm -rf /data/local/tmp/setup")

            # Initialize isolated dev-desktop project, ordinary focus-timer project, and agent daemon.
            vm.shell(
                "/data/tools/ohdesktop init && "
                "/data/tools/ohapp init focus-timer && "
                "/data/tools/ohdev exec focus-timer -- sh -c 'printf \"precious-project-file\\n\" > /workspace/focus-timer/KEEP_ME.txt' && "
                "/data/tools/ohagent-ctl enable-dev-desktop && "
                "/data/tools/ohagent-ctl start",
                timeout=90,
            )
            if auth_file.is_file():
                vm.send_file(auth_file, "/data/dev/auth/codex/auth.json")
                vm.shell("chmod 0600 /data/dev/auth/codex/auth.json")
            else:
                vm.shell("printf '{\"tokens\":{\"access_token\":\"local-marker\"}}\\n' > /data/dev/auth/codex/auth.json && chmod 0600 /data/dev/auth/codex/auth.json")
            if args.real_model and helpers.port_open("127.0.0.1", args.proxy_port):
                vm.rport(17890, args.proxy_port)
                vm.shell("printf 'http://127.0.0.1:17890\\n' > /data/dev/auth/codex/proxy && chmod 0600 /data/dev/auth/codex/proxy")
            report["timings_sec"]["guest_install_and_init"] = round(time.monotonic() - t0, 2)

            # Verify ordinary HAP protection (desktop, ghostty, agent, agent.candidate all blocked by ohhap-ctl validate-manifest).
            print("[4/10] Verifying ordinary HAP protection & sandbox boundaries...", flush=True)
            for protected_b in ("com.sunfmin.desktop", "com.sunfmin.ghostty", "com.sunfmin.agent", "com.sunfmin.agent.candidate"):
                chk = vm.shell(
                    f"printf '{{\"app\":{{\"bundleName\":\"{protected_b}\",\"versionCode\":9}},\"module\":{{\"type\":\"entry\",\"mainElement\":\"EntryAbility\"}}}}' > /data/local/tmp/p.json && "
                    "/data/dev/runtime/bin/ohhap-ctl validate-manifest /data/local/tmp/p.json >/dev/null 2>&1 && echo ALLOWED || echo BLOCKED",
                    check=False,
                )
                assert "BLOCKED" in chk, f"Ordinary ohhap-ctl failed to block {protected_b}: {chk}"
            for bad_cand in ("com.sunfmin.desktop", "com.sunfmin.ghostty", "com.sunfmin.agent"):
                chk = vm.shell(
                    f"printf '{{\"app\":{{\"bundleName\":\"{bad_cand}\",\"versionCode\":9}},\"module\":{{\"type\":\"entry\",\"mainElement\":\"EntryAbility\"}}}}' > /data/local/tmp/p.json && "
                    "/data/dev/runtime/bin/ohhap-ctl validate-desktop-candidate-manifest /data/local/tmp/p.json >/dev/null 2>&1 && echo ALLOWED || echo BLOCKED",
                    check=False,
                )
                assert "BLOCKED" in chk, f"Candidate validator failed to block {bad_cand}: {chk}"
            guard_chk = vm.shell(
                "/data/dev/runtime/agent/bin/ohdev-guard --check 'ohdesktop build-and-try p a' >/dev/null 2>&1 && echo ALLOWED || echo BLOCKED",
                check=False,
            )
            assert "BLOCKED" in guard_chk, f"ohdev-guard failed to block ohdesktop: {guard_chk}"
            vm.shell("rm -f /data/local/tmp/p.json")
            report["checks"]["ordinary_hap_and_sandbox_protection"] = "passed"

            # Create two Coordinator tasks: normal task first, waiting_human task second (so sorting visibly moves task 2 above task 1!).
            t_norm = ohagent_call(vm, {
                "op": "create_task",
                "project": "focus-timer",
                "title": "常规计时器样式整理",
                "goal": "整理倒计时字体间距",
                "coordinator_managed": True,
            })
            t_wait = ohagent_call(vm, {
                "op": "create_task",
                "project": "focus-timer",
                "title": "需人工拍板的推送确认任务",
                "goal": "等待人工确认外部推送规则",
                "coordinator_managed": True,
            })
            tid_norm = t_norm["task"]["task_id"]
            tid_wait = t_wait["task"]["task_id"]
            # Put tid_wait into waiting_human via a real external_write policy check (git push -> pending confirmation!).
            ohagent_call(vm, {
                "op": "check_policy",
                "task_id": tid_wait,
                "command": "git push origin main",
                "request_approval": True,
                "timeout_ms": 600000,
            })
            coord_check = ohagent_call(vm, {"op": "get_coordinator"})
            assert coord_check["counts"]["waiting_human"] >= 1, f"Expected waiting_human task, got {coord_check['counts']}"
            report["checks"]["tasks_created"] = {"normal": tid_norm, "waiting_human": tid_wait}

            # ---- Phase 2: Same-UI Circle Selection + Real AI Self-Modification + Regression ----
            print("[5/10] Opening stable Dev Desktop, circling coord_task_header & running AI self-modification...", flush=True)
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent", extra_params="--ps theme light --ps selfModSelect yes")
            time.sleep(1.0)
            capture_screen(
                vm, out_dir, "desktop-selfmod-select-landscape-light.png",
                "desktop-self-update", "circle-select", "light", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )

            # Prepare proposal from circled coord_task_header + prompt.
            prep = ohagent_call(vm, {
                "op": "desktop_self_update_prepare",
                "prompt": "给我一个按需确认排序的任务入口",
                "has_selection": True,
                "x": 80,
                "y": 420,
                "w": 640,
                "h": 140,
                "viewport_width": 1280,
                "viewport_height": 800,
            })
            assert prep["ok"], f"Prepare failed: {prep}"
            prop_id = prep["proposal"]["proposal_id"]
            assert prep["proposal"]["control_id"] == "coord_task_header"
            assert prep["proposal"]["proof"]["proved"] is True, f"Recoverability proof failed: {prep['proposal']['proof']}"
            report["checks"]["recoverability_proof"] = prep["proposal"]["proof"]

            # Run AI modification (real Codex inside non-privileged ohdev) + regression tests!
            t0 = time.monotonic()
            if args.real_model:
                gen = ohagent_call(vm, {
                    "op": "desktop_self_update_generate",
                    "proposal_id": prop_id,
                    "prompt": (
                        "给我一个按需确认排序的任务入口。"
                        "请编辑 entry/src/main/ets/DesktopTaskSort.ets：把 DESKTOP_RELEASE_TAG 改为 'cand-v1.0.1'，"
                        "把 CONFIRM_SORT_ENTRY_ENABLED 改为 true，并在 sortTasksForDesktop 中实现当 sortMode === 'confirm_first' 时"
                        "将 isTaskPendingConfirmation(item) 为 true 的任务稳定排在前面（关闭时保持原顺序），"
                        "同时确保 node --test tests/desktop_model.test.mjs 全部通过。严禁改动 AppScope/app.json5 的 bundleName。"
                    ),
                }, timeout=240)
            else:
                vm.shell(
                    "/data/tools/ohdev exec dev-desktop -- sh -c '"
                    "cat > /workspace/dev-desktop/entry/src/main/ets/DesktopTaskSort.ets <<\"EOF\"\n"
                    "export interface SortableTaskItem {\n"
                    "  task_id: string\n"
                    "  status: string\n"
                    "  needs_human: boolean\n"
                    "  waiting_reason: string\n"
                    "  updated_at?: number\n"
                    "}\n"
                    "export const DESKTOP_RELEASE_TAG: string = \"cand-v1.0.1\"\n"
                    "export const CONFIRM_SORT_ENTRY_ENABLED: boolean = true\n"
                    "export const CONFIRM_SORT_BUTTON_LABEL: string = \"按需确认排序\"\n"
                    "export const CONFIRM_SORT_ACTIVE_LABEL: string = \"已按确认置顶\"\n"
                    "export const CONFIRM_SORT_BADGE_TEXT: string = \"待确认优先\"\n"
                    "export function isTaskPendingConfirmation(item: SortableTaskItem): boolean {\n"
                    "  return item.needs_human || item.status === \"waiting_human\" || item.waiting_reason.length > 0\n"
                    "}\n"
                    "export function sortTasksForDesktop<T extends SortableTaskItem>(tasks: T[], sortMode: string): T[] {\n"
                    "  const copy: T[] = tasks.slice()\n"
                    "  if (sortMode === \"confirm_first\" && CONFIRM_SORT_ENTRY_ENABLED) {\n"
                    "    copy.sort((a: T, b: T) => (isTaskPendingConfirmation(b) ? 1 : 0) - (isTaskPendingConfirmation(a) ? 1 : 0))\n"
                    "  }\n"
                    "  return copy\n"
                    "}\n"
                    "EOF'"
                )
                gen = ohagent_call(vm, {
                    "op": "desktop_self_update_generate",
                    "proposal_id": prop_id,
                    "skip_model": True,
                }, timeout=90)
            report["timings_sec"]["ai_generate_and_regression"] = round(time.monotonic() - t0, 2)
            assert gen["ok"] and gen["test_exit_code"] == 0, f"AI generate/regression failed: {gen}"
            prop = gen["proposal"]
            assert prop["status"] == "ready_for_auth", f"Expected ready_for_auth, got {prop}"
            assert prop["diff_text"], "Expected non-empty git diff from AI modification"
            auth_id = prop["auth_request_id"]
            diff_sha = prop["diff_sha256"]
            report["checks"]["ai_changed_files"] = prop["changed_files"]
            report["checks"]["ai_test_exit_code"] = gen["test_exit_code"]

            # Render Separate System Authorization modal in Light & Dark Landscape!
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent", extra_params="--ps theme light --ps selfModSelect no --ps openSelfMod yes")
            time.sleep(1.0)
            capture_screen(
                vm, out_dir, "desktop-selfmod-auth-landscape-light.png",
                "desktop-self-update", "separate-auth-diff", "light", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent", extra_params="--ps theme dark --ps openSelfMod yes")
            time.sleep(1.0)
            capture_screen(
                vm, out_dir, "desktop-selfmod-auth-landscape-dark.png",
                "desktop-self-update", "separate-auth-diff", "dark", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )

            # ---- Phase 3: Separate Authorization Hard Enforcement ----
            print("[6/10] Verifying ordinary project policy & global recommended settings CANNOT authorize...", flush=True)
            for label, extra in (
                ("via_project_policy", {"via_project_policy": True, "explicit_system_confirm": True}),
                ("via_global_recommended", {"via_global_recommended": True, "explicit_system_confirm": True}),
                ("missing_explicit_confirm", {"explicit_system_confirm": False}),
            ):
                denied = ohagent_call(vm, {
                    "op": "desktop_self_update_authorize",
                    "proposal_id": prop_id,
                    "auth_request_id": auth_id,
                    "action": "approve",
                    "diff_sha256": diff_sha,
                    **extra,
                })
                assert not denied["ok"] and denied.get("error_code") == "desktop_auth_denied", f"{label} was NOT denied: {denied}"
            report["checks"]["separate_auth_bypass_blocked"] = ["via_project_policy", "via_global_recommended", "missing_explicit_confirm"]

            # ---- Phase 4: Explicit Separate Authorization -> On-Device ARM64 Candidate Build/Sign/Install & Trial ----
            print("[7/10] Granting separate system authorization -> on-device ARM64 candidate build/sign/install & live trial...", flush=True)
            t0 = time.monotonic()
            auth_ok = ohagent_call(vm, {
                "op": "desktop_self_update_authorize",
                "proposal_id": prop_id,
                "auth_request_id": auth_id,
                "action": "approve",
                "explicit_system_confirm": True,
                "diff_sha256": diff_sha,
                "startup_timeout_ms": 25000,
                "hang_timeout_ms": 25000,
            }, timeout=240)
            report["timings_sec"]["on_device_candidate_build_and_try"] = round(time.monotonic() - t0, 2)
            assert auth_ok["ok"], f"Candidate build/try failed: {auth_ok}"
            cand_rel = auth_ok["release_id"]
            report["checks"]["candidate_release"] = cand_rel

            # Wait for candidate Dev Desktop UI to render and send healthy heartbeat!
            tree_cand = wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent.candidate", extra_params="--ps theme light --ps openSelfMod no")
            hb_deadline = time.monotonic() + 20.0
            while time.monotonic() < hb_deadline:
                st = ohagent_call(vm, {"op": "desktop_self_update_status"})
                if st["desktop_self_update"]["first_frame_ok"]:
                    break
                time.sleep(1.0)
            st = ohagent_call(vm, {"op": "desktop_self_update_status"})
            if not st["desktop_self_update"]["first_frame_ok"]:
                diag = vm.shell(
                    "ls -la /data/app/el2/100/base/com.sunfmin.agent.candidate/haps/entry/files 2>&1 || true; "
                    "echo '---HAP---'; unzip -l /data/dev/projects/dev-desktop/app/releases/*/entry-signed.hap 2>&1 | grep -E 'so|abc|json' | head -n 30 || true; "
                    "echo '---LOG---'; tail -n 20 /data/dev/agent/ohagentd.log 2>&1 || true; "
                    "echo '---HILOG---'; hilog -x 2>/dev/null | grep -iE 'agentclient|sunfmin|JsError|dlopen|napi|socket' | tail -n 25 || true",
                    check=False,
                )
                raise AssertionError(f"Candidate never sent healthy heartbeat: {st}\nDIAG:\n{diag}")

            # Verify the AI-added on-demand confirmation sort button ('btn_confirm_sort_tasks') works LIVE!
            assert helpers.find_node(tree_cand, node_id="btn_confirm_sort_tasks") is not None, "btn_confirm_sort_tasks missing in candidate UI"
            ys_before: dict[str, int] = {}
            collect_task_button_y(tree_cand, ys_before, helpers)
            assert tap_node(vm, helpers, tree_cand, node_id="btn_confirm_sort_tasks"), "Failed to tap btn_confirm_sort_tasks"
            time.sleep(0.8)
            tree_sorted = vm.dump_layout()
            ys_after: dict[str, int] = {}
            collect_task_button_y(tree_sorted, ys_after, helpers)
            key_norm = f"btn_open_task_{tid_norm}"
            key_wait = f"btn_open_task_{tid_wait}"
            assert key_wait in ys_after and key_norm in ys_after, f"Tasks missing after sort: {ys_after}"
            assert ys_after[key_wait] < ys_after[key_norm], (
                f"waiting_human task did not sort above normal task: before={ys_before}, after={ys_after}"
            )
            report["checks"]["live_confirm_sort_verified"] = {"before_y": ys_before, "after_y": ys_after}

            capture_screen(
                vm, out_dir, "desktop-candidate-trial-landscape-light.png",
                "desktop-self-update", "candidate-trial-sorted", "light", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent.candidate", extra_params="--ps theme dark")
            time.sleep(0.8)
            capture_screen(
                vm, out_dir, "desktop-candidate-trial-landscape-dark.png",
                "desktop-self-update", "candidate-trial-sorted", "dark", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )

            # ---- Phase 5: Keep ("保留") + Portrait Cold Reboot Persistence ----
            print("[8/10] Keeping candidate via UI & rebooting in Portrait (800x1280) to verify persistence...", flush=True)
            tree_k = wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent.candidate", extra_params="--ps theme light")
            assert tap_node(vm, helpers, tree_k, node_id="btn_desktop_keep"), "Failed to tap btn_desktop_keep"
            time.sleep(1.0)
            st_kept = ohagent_call(vm, {"op": "desktop_self_update_status"})
            assert not st_kept["desktop_self_update"]["trial_pending"]
            assert st_kept["desktop_self_update"]["kept_release"] == cand_rel

            report["timings_sec"]["reboot_portrait_kept"] = vm.boot(800, 1280, attach_setup=False)
            vm.shell("/data/tools/ohagent-ctl start", timeout=30)
            st_after_reboot = ohagent_call(vm, {"op": "desktop_self_update_status"})
            assert st_after_reboot["desktop_self_update"]["active_channel"] == "candidate"
            assert st_after_reboot["desktop_self_update"]["kept_release"] == cand_rel

            tree_port = wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent.candidate", extra_params="--ps theme light")
            assert helpers.find_node(tree_port, node_id="btn_confirm_sort_tasks") is not None
            capture_screen(
                vm, out_dir, "desktop-candidate-kept-portrait-light.png",
                "desktop-self-update", "candidate-kept", "light", "portrait", 800, 1280,
                manifest_images, report["screenshots"],
            )
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent.candidate", extra_params="--ps theme dark")
            time.sleep(0.8)
            capture_screen(
                vm, out_dir, "desktop-candidate-kept-portrait-dark.png",
                "desktop-self-update", "candidate-kept", "dark", "portrait", 800, 1280,
                manifest_images, report["screenshots"],
            )

            # ---- Phase 6: Manual Undo ("手动撤销") + Reboot Persistence ----
            print("[9/10] Performing Manual Undo via UI & rebooting to verify stable restoration...", flush=True)
            tree_u = wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent.candidate", extra_params="--ps theme light")
            assert tap_node(vm, helpers, tree_u, node_id="btn_desktop_undo"), "Failed to tap btn_desktop_undo"
            time.sleep(1.5)
            st_undo = ohagent_call(vm, {"op": "desktop_self_update_status"})
            assert st_undo["desktop_self_update"]["active_channel"] == "stable"
            report["recoveries"]["manual_undo"] = st_undo["desktop_self_update"]["last_recovery"]

            report["timings_sec"]["reboot_landscape_after_undo"] = vm.boot(1280, 800, attach_setup=False)
            vm.shell("/data/tools/ohagent-ctl start", timeout=30)
            st_undo_reboot = ohagent_call(vm, {"op": "desktop_self_update_status"})
            assert st_undo_reboot["desktop_self_update"]["active_channel"] == "stable"
            assert st_undo_reboot["desktop_self_update"]["active_bundle"] == "com.sunfmin.agent"

            # ---- Phase 7: Simulate ALL 4 Failure Modes & Auto-Recovery WITHOUT Entering Bad Desktop ----
            print("[10/10] Simulating build_failed, launch_crash, unresponsive, and update_interrupted recoveries...", flush=True)

            # 7a. Build failure (syntax error in owned DesktopTaskSort.ets -> build rejected, stable untouched).
            vm.shell(
                "cp /data/dev/projects/dev-desktop/workspace/dev-desktop/entry/src/main/ets/DesktopTaskSort.ets /data/local/tmp/DesktopTaskSort.good.ets && "
                "printf 'export const BROKEN_SYNTAX = {{{;\n' >> /data/dev/projects/dev-desktop/workspace/dev-desktop/entry/src/main/ets/DesktopTaskSort.ets"
            )
            gen_bad = ohagent_call(vm, {"op": "desktop_self_update_generate", "skip_model": True}, timeout=60)
            assert gen_bad["test_exit_code"] != 0 and gen_bad["proposal"]["status"] == "test_failed"
            assert gen_bad["desktop_self_update"]["active_channel"] == "stable"
            report["recoveries"]["build_failed"] = {
                "test_exit_code": gen_bad["test_exit_code"],
                "active_channel": gen_bad["desktop_self_update"]["active_channel"],
                "entered_bad_desktop": False,
            }
            # Restore valid edited DesktopTaskSort.ets for runtime fault simulations.
            vm.shell(
                "cp /data/local/tmp/DesktopTaskSort.good.ets /data/dev/projects/dev-desktop/workspace/dev-desktop/entry/src/main/ets/DesktopTaskSort.ets && "
                "rm -f /data/local/tmp/DesktopTaskSort.good.ets"
            )

            # 7b. Launch crash (candidate terminates in onWindowStageCreate before sending heartbeat -> watchdog auto-recovers!).
            gen_c = ohagent_call(vm, {"op": "desktop_self_update_generate", "skip_model": True}, timeout=60)
            assert gen_c["proposal"]["status"] == "ready_for_auth"
            au_c = ohagent_call(vm, {
                "op": "desktop_self_update_authorize",
                "proposal_id": gen_c["proposal"]["proposal_id"],
                "auth_request_id": gen_c["proposal"]["auth_request_id"],
                "action": "approve",
                "explicit_system_confirm": True,
                "diff_sha256": gen_c["proposal"]["diff_sha256"],
                "fault_mode": "crash",
                "startup_timeout_ms": 6000,
                "hang_timeout_ms": 6000,
            }, timeout=240)
            assert au_c["ok"], f"Crash fault trial setup failed: {au_c}"
            deadline_c = time.monotonic() + 25.0
            rec_crash = None
            while time.monotonic() < deadline_c:
                st_c = ohagent_call(vm, {"op": "desktop_self_update_status"})
                if st_c["desktop_self_update"]["active_channel"] == "stable" and \
                   st_c["desktop_self_update"]["last_recovery"].get("reason") == "launch_crash":
                    rec_crash = st_c["desktop_self_update"]["last_recovery"]
                    break
                time.sleep(1.0)
            assert rec_crash is not None, f"Launch crash did not auto-recover: {ohagent_call(vm, {'op': 'desktop_self_update_status'})}"
            assert rec_crash["entered_bad_desktop"] is False
            report["recoveries"]["launch_crash"] = rec_crash

            # Render failure/recovery state in Landscape Light & Dark!
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent", extra_params="--ps theme light")
            time.sleep(0.8)
            capture_screen(
                vm, out_dir, "desktop-recovery-failure-landscape-light.png",
                "desktop-self-update", "auto-recovered-failure", "light", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )
            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent", extra_params="--ps theme dark")
            time.sleep(0.8)
            capture_screen(
                vm, out_dir, "desktop-recovery-failure-landscape-dark.png",
                "desktop-self-update", "auto-recovered-failure", "dark", "landscape", 1280, 800,
                manifest_images, report["screenshots"],
            )

            # 7c. Unresponsive / Hang (candidate stops heartbeating -> watchdog kills & auto-recovers without user touching bad desktop!).
            gen_h = ohagent_call(vm, {"op": "desktop_self_update_generate", "skip_model": True}, timeout=60)
            au_h = ohagent_call(vm, {
                "op": "desktop_self_update_authorize",
                "proposal_id": gen_h["proposal"]["proposal_id"],
                "auth_request_id": gen_h["proposal"]["auth_request_id"],
                "action": "approve",
                "explicit_system_confirm": True,
                "diff_sha256": gen_h["proposal"]["diff_sha256"],
                "fault_mode": "hang",
                "startup_timeout_ms": 6000,
                "hang_timeout_ms": 6000,
            }, timeout=240)
            assert au_h["ok"], f"Hang fault trial setup failed: {au_h}"
            # Simulate initial frame mounted then frozen/unresponsive (no further heartbeats).
            ohagent_call(vm, {
                "op": "desktop_self_update_heartbeat",
                "bundle": "com.sunfmin.agent.candidate",
                "release_id": au_h["release_id"],
            })
            deadline_h = time.monotonic() + 25.0
            rec_hang = None
            while time.monotonic() < deadline_h:
                st_h = ohagent_call(vm, {"op": "desktop_self_update_status"})
                if st_h["desktop_self_update"]["active_channel"] == "stable" and \
                   st_h["desktop_self_update"]["last_recovery"].get("reason") == "unresponsive":
                    rec_hang = st_h["desktop_self_update"]["last_recovery"]
                    break
                time.sleep(1.0)
            assert rec_hang is not None, f"Unresponsive hang did not auto-recover: {ohagent_call(vm, {'op': 'desktop_self_update_status'})}"
            assert rec_hang["entered_bad_desktop"] is False
            report["recoveries"]["unresponsive"] = rec_hang

            # 7d. Update interrupted (dirty desktop-tx.state + candidate active -> cold reboot recovers BEFORE entering bad desktop!).
            vm.shell(
                f"printf 'phase=installing\\ncandidate_release={cand_rel}\\n' > /data/dev/agent/desktop-tx.state && "
                "printf 'com.sunfmin.agent.candidate\\n' > /data/dev/agent/desktop-active.bundle && sync"
            )
            report["timings_sec"]["reboot_portrait_interrupted_recovery"] = vm.boot(800, 1280, attach_setup=False)
            # Run independent boot recovery directly (as ohdev-bootd does on cold boot) without entering candidate!
            rec_tx_out = vm.shell("/data/tools/ohdesktop recover --reason update_interrupted && /data/tools/ohagent-ctl start", timeout=40)
            assert "recovered=1" in rec_tx_out, f"Interrupted update recovery failed: {rec_tx_out}"
            last_rec_json = json.loads(vm.shell("cat /data/dev/agent/last-desktop-recovery.json"))
            assert last_rec_json["reason"] == "update_interrupted"
            assert last_rec_json["to_bundle"] == "com.sunfmin.agent"
            assert last_rec_json["entered_bad_desktop"] is False
            report["recoveries"]["update_interrupted"] = last_rec_json

            wait_for_desktop_ui(vm, helpers, "com.sunfmin.agent", extra_params="--ps theme light")
            time.sleep(0.8)
            capture_screen(
                vm, out_dir, "desktop-recovery-failure-portrait-light.png",
                "desktop-self-update", "auto-recovered-failure", "light", "portrait", 800, 1280,
                manifest_images, report["screenshots"],
            )

            # Verify zero data loss: user project marker, dev-desktop edits, and Codex account all intact!
            keep_me = vm.shell("cat /data/dev/projects/focus-timer/workspace/focus-timer/KEEP_ME.txt").strip()
            assert keep_me == "precious-project-file", f"User project file lost: {keep_me}"
            auth_exists = vm.shell("test -s /data/dev/auth/codex/auth.json && echo OK || echo MISSING").strip()
            assert auth_exists == "OK", "Codex auth file lost!"
            edit_intact = vm.shell("grep -c 'CONFIRM_SORT_ENTRY_ENABLED.*true' /data/dev/projects/dev-desktop/workspace/dev-desktop/entry/src/main/ets/DesktopTaskSort.ets").strip()
            assert int(edit_intact) >= 1, "dev-desktop project edit lost!"
            stable_bm = vm.shell("bm dump -n com.sunfmin.agent | head -n 5")
            assert "com.sunfmin.agent" in stable_bm
            report["checks"]["projects_and_accounts_intact"] = True
            report["checks"]["stable_desktop_intact"] = True

            # Write lightbox.json manifest & report.json
            (out_dir / "lightbox.json").write_text(
                json.dumps({"kind": "lightbox.manifest", "version": 1, "images": manifest_images},
                           indent=2, ensure_ascii=False) + "\n",
                encoding="utf-8",
            )
            report["timings_sec"]["total"] = round(time.monotonic() - t_all, 2)
            (out_dir / "report.json").write_text(
                json.dumps(report, indent=2, ensure_ascii=False) + "\n",
                encoding="utf-8",
            )
            print(f"SUCCESS: isolated VM acceptance completed in {report['timings_sec']['total']}s", flush=True)
            print(json.dumps(report, indent=2, ensure_ascii=False), flush=True)
        finally:
            vm.stop()
            subprocess.run([str(hdc_wrapper), "kill"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


if __name__ == "__main__":
    main()

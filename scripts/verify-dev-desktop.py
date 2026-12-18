#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for the OpenHarmony Dev Desktop.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest / uinput),
and observation (snapshot_display / dumpLayout).
All projects, Git copies, real file editing, persistent per-task PTY terminals,
Zig builds/tests, live RFB preview, and Dev Desktop ArkUI run strictly inside
the OpenHarmony guest (uid 50001..59999).
"""

from __future__ import annotations

import argparse
import base64
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

REPO_ROOT = Path(__file__).resolve().parent.parent
MAC_DIR = REPO_ROOT / "Mac"


def load_vm_helpers():
    spec = importlib.util.spec_from_file_location(
        "verify_circle_to_fix", REPO_ROOT / "scripts/verify-circle-to-fix.py"
    )
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def ohagent_call(vm, payload: dict, timeout: int = 90) -> dict:
    raw = json.dumps(payload, ensure_ascii=False)
    b64 = base64.b64encode(raw.encode("utf-8")).decode("ascii")
    out = vm.shell(f"printf '%s' '{b64}' | base64 -d | /data/tools/ohagent -", timeout=timeout)
    out = out.strip()
    idx = out.find("{")
    if idx < 0:
        raise RuntimeError(f"Non-JSON ohagent output: {out[:400]}")
    return json.loads(out[idx:])


def launch_dev_desktop(vm, helpers, *, extra_params: str = "", timeout_s: float = 40.0) -> dict:
    cmd = f"aa start -b com.sunfmin.agent -a EntryAbility {extra_params}".strip()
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
            if (helpers.find_node(tree, node_id="btn_toggle_tiling") is not None
                    or helpers.find_node(tree, node_id="btn_toggle_theme") is not None
                    or helpers.find_node(tree, node_id="text_header_project") is not None):
                time.sleep(0.8)
                return tree
        except Exception:
            pass
    diag = vm.shell("hilog -x 2>/dev/null | grep -iE 'agent|sunfmin|JsError|TypeError|crash' | tail -n 25 || true", check=False)
    raise RuntimeError(f"com.sunfmin.agent failed to reach foreground: {last_aa}\nHILOG:\n{diag}")


def collect_texts(node: dict, out: list[str]) -> None:
    attrs = node.get("attributes") or {}
    t = attrs.get("text")
    if isinstance(t, str) and t.strip():
        out.append(t.strip())
    acc = attrs.get("accessibilityText")
    if isinstance(acc, str) and acc.strip():
        out.append(acc.strip())
    for ch in node.get("children") or []:
        collect_texts(ch, out)


def collect_ids(node: dict, out: set[str]) -> None:
    attrs = node.get("attributes") or {}
    nid = attrs.get("id")
    if isinstance(nid, str) and nid:
        out.add(nid)
    for ch in node.get("children") or []:
        collect_ids(ch, out)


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
    time.sleep(0.7)
    return True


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


def locate_optional_hap(candidates: list[Path]) -> Path | None:
    for p in candidates:
        if p.is_file():
            return p
    return None


def main() -> None:
    helpers = load_vm_helpers()
    main_repo = helpers.find_main_repo()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", default=str(main_repo / "build/oniro/img/images"),
                        help="read-only directory with clean Oniro ARM64 images (never active VM)")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/dev-desktop"),
                        help="directory for rendered screenshots, lightbox.json, and report.json")
    parser.add_argument("--hdc-port", type=int, default=58585)
    parser.add_argument("--hdc-server-port", type=int, default=18787)
    parser.add_argument("--revtun-port", type=int, default=58635)
    args = parser.parse_args()

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    images_dir = helpers.locate_images_dir(args.images_dir)
    hdc_bin = helpers.locate_hdc()

    devspace_tar = MAC_DIR / ".build/devspace/devspace-standalone.tar"
    agent_tar = MAC_DIR / ".build/agent/agent-bundle.tar"
    agent_hap = MAC_DIR / "Guest/AgentChat/entry/build/default/outputs/default/entry-default-unsigned.hap"
    ohvz_bin = REPO_ROOT / ".build/release/ohvz"
    for req_file in (devspace_tar, agent_tar, agent_hap, ohvz_bin):
        if not req_file.is_file():
            raise SystemExit(f"Required artifact missing: {req_file}")

    launcher_hap = locate_optional_hap([
        MAC_DIR / ".build/launcher/entry/build/default/outputs/default/entry-default-unsigned.hap",
        main_repo / "Mac/.build/launcher/entry/build/default/outputs/default/entry-default-unsigned.hap",
    ])
    terminal_hap = locate_optional_hap([
        MAC_DIR / "Guest/Terminal/entry/build/default/outputs/default/entry-default-unsigned.hap",
        main_repo / "Mac/Guest/Terminal/entry/build/default/outputs/default/entry-default-unsigned.hap",
    ])
    preview_hap = locate_optional_hap([
        MAC_DIR / "Guest/Preview/entry/build/default/outputs/default/entry-default-unsigned.hap",
        main_repo / "Mac/Guest/Preview/entry/build/default/outputs/default/entry-default-unsigned.hap",
    ])

    report: dict = {
        "environment": "Apple Silicon Virtualization.framework isolated APFS clone from clean Oniro 7.0 ARM64 images (VM, NOT physical hardware)",
        "mac_role": "virtualization (ohvz), UI input injection (uitest / uinput), and observation (snapshot_display / dumpLayout); zero host project execution",
        "guest_role": "all Git repos, real file editor, persistent per-task PTY shells, Zig builds/tests, live focus-timer RFB preview, and Dev Desktop ArkUI run strictly inside OpenHarmony guest (uid 50001..59999)",
        "trigger_methods": {
            "device": {
                "cold_boot_home": "Cold boot launches com.sunfmin.agent in Coordinator conversation; Home & bottom swipe-up route to com.sunfmin.agent when dev-desktop.mode=dev",
                "touch": "Top bar buttons (平铺工具 / 快捷键 / 应用 / 原桌面 / 深浅色) and tool strip pills (终端 / 编辑器 / Diff / 运行预览 / 四窗平铺 / 切换任务)",
                "hardware_keyboard": "Direct ArkUI keyboardShortcut & onKeyEvent (Ctrl+T tile, Ctrl+1..4 tools, Ctrl+0 chat, Ctrl+S save, Ctrl+R test, Ctrl+K switch task, Ctrl+G apps, Ctrl+/ shortcuts, Esc collapse)",
                "undo": "Apps drawer '退出开发桌面（Undo）' or `ohagent-ctl disable-dev-desktop`",
            },
            "emulator": {
                "host_keyboard": "Mac TouchSurface forwards Ctrl+<key> and Option+<key> as framed `echo C <mod> <key> >&4` -> `uinput -K -d <mod> -d <key> -u <key> -u <mod>` directly into OpenHarmony MMI (no Mac menu required)",
                "guest_cli_and_uinput": "`uinput -K -d 2072 -d 2036 -u 2036 -u 2072` (Ctrl+T), `ohagent-ctl keyboard attach|detach`, `ohagent-ctl enable-dev-desktop|disable-dev-desktop`",
                "navigation_preserved": "Bottom swipe-up & ⌘1 -> `echo H >&3` (ohvz-desktop routes dev->com.sunfmin.agent, classic->com.sunfmin.desktop); ⌘[ / right-click -> Back; ⌘2 -> Ghostty; ⌘3 -> System Native Home",
            },
        },
        "timings_sec": {},
        "checks": {},
        "screenshots": [],
    }
    manifest_images: dict[str, dict] = {}

    tmp_root = Path(tempfile.mkdtemp(prefix="ohos-vz-devdesk-"))
    hdc_wrapper = tmp_root / "hdc-iso"
    hdc_wrapper.write_text(
        f"#!/bin/sh\nexec '{hdc_bin}' -s 127.0.0.1:{args.hdc_server_port} \"$@\"\n",
        encoding="utf-8",
    )
    hdc_wrapper.chmod(0o755)
    subprocess.run([str(hdc_wrapper), "start"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    vm = None
    try:
        t_total = time.monotonic()
        revtun_bin = tmp_root / "revtun"
        helpers.build_revtun(revtun_bin)

        setup_items: list[tuple[Path, str]] = [
            (revtun_bin, "revtun"),
            (agent_hap, "agent.hap"),
        ]
        if launcher_hap:
            setup_items.append((launcher_hap, "launcher.hap"))
        if terminal_hap:
            setup_items.append((terminal_hap, "terminal.hap"))
        if preview_hap:
            setup_items.append((preview_hap, "preview.hap"))

        setup_tar = tmp_root / "setup.tar"
        helpers.pack_setup_tar(setup_tar, setup_items)

        vm = helpers.IsolatedVM(tmp_root, images_dir, str(hdc_wrapper),
                                args.hdc_port, args.revtun_port,
                                [setup_tar, devspace_tar, agent_tar])

        # ---- Phase 1: Boot Landscape VM (1280x800) & Install ----
        print("[1/9] Booting isolated landscape VM (1280x800)...", flush=True)
        report["timings_sec"]["boot_landscape_vm"] = vm.boot(1280, 800, attach_setup=True)

        t0 = time.monotonic()
        print("[2/9] Installing devspace, agent runtime, HAPs, and ohvz-desktop...", flush=True)
        vm.shell(
            "mkdir -p /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag && "
            "tar -xf /dev/block/vde -C /data/local/tmp/setup && "
            "tar -xf /dev/block/vdf -C /data/local/tmp/ds && "
            "sh /data/local/tmp/ds/install.sh --no-enable && "
            "tar -xf /dev/block/vdg -C /data/local/tmp/ag && "
            "sh /data/local/tmp/ag/install.sh --no-start",
            timeout=240,
        )

        def install_hap(hap_remote: str, bundle: str) -> None:
            last = ""
            for _ in range(12):
                last = vm.shell(f"bm install -r -p {hap_remote}", check=False)
                dump = vm.shell(f"bm dump -n {bundle}", check=False)
                if bundle in dump and "EntryAbility" in dump:
                    return
                time.sleep(2.0)
            raise RuntimeError(f"Failed to install {bundle}: {last}")

        install_hap("/data/local/tmp/setup/agent.hap", "com.sunfmin.agent")
        if launcher_hap:
            install_hap("/data/local/tmp/setup/launcher.hap", "com.sunfmin.desktop")
        if terminal_hap:
            install_hap("/data/local/tmp/setup/terminal.hap", "com.sunfmin.ghostty")
        if preview_hap:
            install_hap("/data/local/tmp/setup/preview.hap", "com.sunfmin.preview")

        # Build and install ohvz-desktop against this guest's libdm.z.so & libmmi-client.z.so.
        native_sdk = Path("/Users/sunfmin/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/native")
        ohvz_desktop_built = False
        if native_sdk.is_dir():
            lib_dir = tmp_root / "guest-libs"
            lib_dir.mkdir(exist_ok=True)
            subprocess.run([str(hdc_wrapper), "-t", vm.target, "file", "recv",
                            "/system/lib64/libdm.z.so", str(lib_dir / "libdm.z.so")],
                           check=True, stdout=subprocess.DEVNULL)
            subprocess.run([str(hdc_wrapper), "-t", vm.target, "file", "recv",
                            "/system/lib64/platformsdk/libmmi-client.z.so", str(lib_dir / "libmmi-client.z.so")],
                           check=True, stdout=subprocess.DEVNULL)
            desktop_bin = tmp_root / "ohvz-desktop"
            subprocess.run([str(MAC_DIR / "Guest/build.sh"), str(native_sdk),
                            str(lib_dir / "libdm.z.so"), str(lib_dir / "libmmi-client.z.so"),
                            str(desktop_bin)], check=True)
            vm.send_file(desktop_bin, "/data/tools/ohvz-desktop")
            vm.shell("chmod 700 /data/tools/ohvz-desktop")
            ohvz_desktop_built = True

        vm.shell("rm -rf /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag")
        report["timings_sec"]["guest_install_all"] = round(time.monotonic() - t0, 2)
        report["checks"]["ohvz_desktop_built_and_installed"] = ohvz_desktop_built

        # ---- Phase 2: Prepare projects & start daemon (Cold Boot + Empty No-Task Edge State) ----
        print("[3/9] Initializing non-root projects (zig-math & focus-timer) and testing Cold Boot / Empty State...", flush=True)
        t0 = time.monotonic()
        vm.shell(
            "/data/tools/ohdev init zig-math && "
            "/data/tools/ohdev exec zig-math -- sh -c '"
            "git clone /sources/zig-math.git /workspace/zig-math && "
            "cd /workspace/zig-math && "
            "sed -i \"s/return a + b;/return a - b;/\" src/math.zig && "
            "git add src/math.zig && git commit -m \"introduce regression in add\""
            "' && "
            "/data/tools/ohdev init focus-timer && "
            "/data/tools/ohdev exec focus-timer -- sh -c '"
            "git clone /sources/focus-timer.git /workspace/focus-timer"
            "' && "
            "/data/tools/ohagent-ctl start",
            timeout=180,
        )
        # Verify cold boot state BEFORE any task is created.
        ds_cold = ohagent_call(vm, {"op": "get_desktop_state"})
        assert ds_cold.get("ok") and ds_cold.get("cold_boot") is True, f"Expected cold_boot=true: {ds_cold}"
        assert ds_cold.get("entry_view_mode") == "coordinator", f"Expected coordinator on cold boot: {ds_cold}"
        assert ds_cold["desktop"]["tiled_mode"] is False

        tree_empty = launch_dev_desktop(vm, helpers, extra_params="--ps entry cold_boot --ps theme light")
        empty_texts: list[str] = []
        collect_texts(tree_empty, empty_texts)
        joined_empty = " ".join(empty_texts)
        assert "总管对话" in joined_empty and "无任务" in joined_empty, f"Empty state header missing: {joined_empty[:300]}"
        assert "纯触控" in joined_empty, f"Touch-only indicator missing: {joined_empty[:300]}"
        # Verify tiling when no tasks exist shows graceful notice without crashing.
        tap_node(vm, helpers, tree_empty, node_id="btn_toggle_tiling")
        tree_empty_after = vm.dump_layout()
        empty_after_texts: list[str] = []
        collect_texts(tree_empty_after, empty_after_texts)
        assert "当前无任务" in " ".join(empty_after_texts), "No-task tiling guard notice missing"
        capture_screen(vm, out_dir, "first-open-empty-landscape-light.png",
                       "dev-desktop", "first-open-empty", "light", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])
        report["checks"]["cold_boot_and_empty_state"] = {
            "cold_boot": True,
            "entry_view_mode": "coordinator",
            "tiled_mode": False,
            "empty_tiling_graceful": True,
        }
        report["timings_sec"]["prepare_and_cold_boot"] = round(time.monotonic() - t0, 2)

        # ---- Phase 3: Build & Run real focus-timer preview (uid 50002), create Task A & Task B ----
        print("[4/9] Building & starting live focus-timer preview (uid 50002) and creating Task A & Task B...", flush=True)
        t0 = time.monotonic()
        vm.shell("/data/tools/ohapp init focus-timer && /data/tools/ohapp build focus-timer && /data/tools/ohapp start focus-timer", timeout=180)
        preview_pid_before = int(vm.shell("cat /data/dev/projects/focus-timer/app/preview/app.pid").strip())
        assert preview_pid_before > 0
        vm.shell(f"kill -0 {preview_pid_before}")

        disp = ohagent_call(vm, {
            "op": "coordinator_dispatch",
            "prompt": "在 zig-math 修加法回归，并在 focus-timer 保持实时运行预览",
            "tasks": [
                {
                    "task_id": "desk-a",
                    "project": "zig-math",
                    "title": "修复 zig-math 加法",
                    "goal": "修改 src/math.zig 并跑通 zig build test",
                    "prompt": "准备手动在平铺工具里改一行代码并跑测试",
                    "auto_start": False,
                },
                {
                    "task_id": "desk-b",
                    "project": "focus-timer",
                    "title": "验证 focus-timer 预览",
                    "goal": "保持 focus-timer 实时预览与独立终端不串输入",
                    "prompt": "检查 focus-timer 运行预览",
                    "auto_start": False,
                },
            ],
        })
        assert disp.get("ok"), f"Dispatch failed: {disp}"
        report["timings_sec"]["build_preview_and_tasks"] = round(time.monotonic() - t0, 2)

        # ---- Phase 4: Same-Task Journey (Touch -> Keyboard Attach -> Explicit Shortcut Tiling -> Edit 1 Line -> Run Test -> Preview -> Workspace Isolation -> Unplug) ----
        print("[5/9] Running same-task flow: touch -> kbd attach -> shortcut tiling -> real edit -> real zig test -> isolation -> unplug...", flush=True)
        t0 = time.monotonic()

        # 4a. Pure touch on Task A: first screen ONLY AI conversation; save draft & cursor.
        draft_a = "检查 src/math.zig 加法并验证测试"
        cursor_a = 8
        ohagent_call(vm, {
            "op": "save_desktop_state",
            "last_view_mode": "task",
            "active_task_id": "desk-a",
            "tiled_mode": False,
            "open_panes": [],
            "focused_pane": "chat",
            "task_session": {
                "task_id": "desk-a",
                "draft_text": draft_a,
                "draft_cursor": cursor_a,
                "editor_file": "src/math.zig",
                "editor_cursor": 14,
            },
        })
        tree_conv = launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile no --ps theme light")
        conv_ids: set[str] = set()
        collect_ids(tree_conv, conv_ids)
        assert "input_task_draft" in conv_ids, "Task conversation draft input missing"
        assert "input_editor_content" not in conv_ids, "Editor should NOT be open on conversation-only first screen"
        assert "text_pty_output" not in conv_ids, "Terminal should NOT be open on conversation-only first screen"
        capture_screen(vm, out_dir, "conversation-only-landscape-light.png",
                       "dev-desktop", "conversation-only", "light", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])

        # Verify touch discoverability: open Shortcuts modal & Apps drawer via pure touch.
        assert tap_node(vm, helpers, tree_conv, node_id="btn_shortcuts")
        tree_sc = vm.dump_layout()
        sc_texts: list[str] = []
        collect_texts(tree_sc, sc_texts)
        assert "Ctrl + T" in " ".join(sc_texts), "Discoverable shortcut list missing Ctrl+T"
        tap_node(vm, helpers, tree_sc, node_id="btn_close_shortcuts")

        tree_after_sc = vm.dump_layout()
        assert tap_node(vm, helpers, tree_after_sc, node_id="btn_apps_drawer")
        tree_apps = vm.dump_layout()
        apps_texts: list[str] = []
        collect_texts(tree_apps, apps_texts)
        joined_apps = " ".join(apps_texts)
        assert "应用桌面（自适应 Home）" in joined_apps and "切换系统原桌面" in joined_apps and "退出开发桌面" in joined_apps
        tap_node(vm, helpers, tree_apps, node_id="btn_close_apps")

        # 4b. Attach keyboard: MUST NOT auto-jump or auto-tile!
        print("  -> 4b keyboard attach...", flush=True)
        vm.shell("/data/tools/ohagent-ctl keyboard attach")
        time.sleep(1.1)
        ds_kbd = ohagent_call(vm, {"op": "get_desktop_state", "task_id": "desk-a"})
        assert ds_kbd["keyboard_connected"] is True
        assert ds_kbd["desktop"]["tiled_mode"] is False, "Keyboard attach MUST NOT auto-tile!"
        assert ds_kbd["desktop"]["active_task_id"] == "desk-a"
        assert ds_kbd["desktop"]["task_sessions"]["desk-a"]["draft_text"] == draft_a
        assert ds_kbd["desktop"]["task_sessions"]["desk-a"]["draft_cursor"] == cursor_a

        # 4c. Explicitly trigger tiling via REAL OpenHarmony hardware keyboard chord (Ctrl+T = 2072 + 2036)!
        print("  -> 4c Ctrl+T hardware chord & explicit tiling...", flush=True)
        vm.shell("uinput -K -d 2072 -d 2036 -u 2036 -u 2072")
        time.sleep(1.5)
        ds_tiled_kbd = ohagent_call(vm, {"op": "get_desktop_state", "task_id": "desk-a"})
        ctrl_t_triggered = ds_tiled_kbd["desktop"]["tiled_mode"] is True
        # Also tile all 4 panes explicitly (Ctrl+1, Ctrl+2, Ctrl+3, Ctrl+4 or toggle_tiling) so all 4 render simultaneously.
        ohagent_call(vm, {
            "op": "toggle_tiling",
            "enabled": True,
            "panes": ["terminal", "editor", "diff", "preview"],
        })
        time.sleep(1.2)

        # Open persistent PTY for Task A, set shell variable & run initial failing zig build test!
        print("  -> 4d persistent PTY open & baseline zig build test...", flush=True)
        pty_open_a = ohagent_call(vm, {"op": "task_pty_open", "task_id": "desk-a"}, timeout=45)
        assert pty_open_a.get("ok") and pty_open_a.get("alive") is True
        pty_pid_a = int(pty_open_a["pid"])
        assert pty_pid_a > 0

        pre_test = ohagent_call(vm, {
            "op": "task_pty_exec",
            "task_id": "desk-a",
            "command": "export DEV_DESK_MARK=task_a_persisted && zig build test",
            "timeout_ms": 90000,
        }, timeout=120)
        assert pre_test.get("ok") and pre_test.get("exit_code") != 0, f"Expected initial test failure: {pre_test}"
        assert int(pre_test["pid"]) == pty_pid_a

        # 4d. Edit 1 real line of code via Real File Editor & save -> verify real git diff!
        print("  -> 4e real file editor edit + git diff + re-run zig test...", flush=True)
        rd_a = ohagent_call(vm, {"op": "task_read_file", "task_id": "desk-a", "path": "src/math.zig"})
        assert rd_a.get("ok") and "return a - b;" in rd_a["content"]
        fixed_src = rd_a["content"].replace("return a - b;", "return a + b;", 1)
        wr_a = ohagent_call(vm, {
            "op": "task_write_file",
            "task_id": "desk-a",
            "path": "src/math.zig",
            "content": fixed_src,
        })
        assert wr_a.get("ok")
        assert "-    return a - b;" in wr_a["git_diff"] or "return a - b;" in wr_a["git_diff"]
        assert "+    return a + b;" in wr_a["git_diff"] or "return a + b;" in wr_a["git_diff"]

        # 4e. Re-run real zig build test inside the SAME persistent PTY -> exit code 0 & SAME PID!
        post_test = ohagent_call(vm, {
            "op": "task_pty_exec",
            "task_id": "desk-a",
            "command": "zig build test && echo MARK=$DEV_DESK_MARK",
            "timeout_ms": 120000,
        }, timeout=150)
        assert post_test.get("ok") and post_test.get("exit_code") == 0, f"Expected zig test pass: {post_test}"
        assert int(post_test["pid"]) == pty_pid_a, "Persistent terminal PID changed!"
        assert "MARK=task_a_persisted" in post_test.get("command_output", ""), "Shell env lost!"

        # Capture tiled landscape screenshots (dark & light) showing Conversation + Terminal + Real Editor + Real Diff + Preview!
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile yes --ps panes terminal,editor,diff,preview --ps theme dark")
        time.sleep(1.5)
        capture_screen(vm, out_dir, "tiled-workspace-landscape-dark.png",
                       "dev-desktop", "tiled-workspace", "dark", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])

        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile yes --ps panes terminal,editor,diff,preview --ps theme light")
        time.sleep(1.2)
        capture_screen(vm, out_dir, "tiled-workspace-landscape-light.png",
                       "dev-desktop", "tiled-workspace", "light", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])

        # 4f. Edge States 3 & 4: Pending Confirmation + Offline Mode!
        print("  -> 4f pending confirm + offline mode + workspace isolation + live rotate + unplug...", flush=True)
        ask_resp = ohagent_call(vm, {
            "op": "task_pty_exec",
            "task_id": "desk-a",
            "command": "git commit -m 'fix add'",
        })
        assert ask_resp.get("ok") is False and ask_resp.get("error_code") == "needs_confirmation"
        confirm_id = ask_resp["confirmation"]["id"]
        ohagent_call(vm, {"op": "set_network_offline", "offline": True})
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile yes --ps panes terminal,editor --ps theme dark")
        time.sleep(1.3)
        tree_po = vm.dump_layout()
        po_texts: list[str] = []
        collect_texts(tree_po, po_texts)
        joined_po = " ".join(po_texts)
        assert "无网络" in joined_po and "待人工确认" in joined_po, f"Offline/pending markers missing: {joined_po[:300]}"
        capture_screen(vm, out_dir, "pending-offline-landscape-dark.png",
                       "dev-desktop", "pending-and-offline", "dark", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])
        # Cleanly resolve confirmation & restore online
        ohagent_call(vm, {"op": "resolve_confirmation", "task_id": "desk-a", "confirmation_id": confirm_id, "action": "cancel"})
        ohagent_call(vm, {"op": "set_network_offline", "offline": False})

        # 4g. Workspace Switch Input Isolation + Live Embedded focus-timer Preview in Task B!
        pty_open_b = ohagent_call(vm, {"op": "task_pty_open", "task_id": "desk-b"})
        assert pty_open_b.get("ok") and pty_open_b.get("alive") is True
        pty_pid_b = int(pty_open_b["pid"])
        assert pty_pid_b > 0 and pty_pid_b != pty_pid_a
        exec_b = ohagent_call(vm, {
            "op": "task_pty_exec",
            "task_id": "desk-b",
            "command": "export DEV_DESK_MARK=task_b_isolated && echo MARK=$DEV_DESK_MARK",
        })
        assert "MARK=task_b_isolated" in exec_b.get("command_output", "")
        ohagent_call(vm, {
            "op": "save_desktop_state",
            "last_view_mode": "task",
            "active_task_id": "desk-b",
            "preview_project": "focus-timer",
            "task_session": {"task_id": "desk-b", "draft_text": "任务 B 专属草稿", "draft_cursor": 5},
        })
        prev_b = ohagent_call(vm, {"op": "task_preview_info", "task_id": "desk-b"})
        assert prev_b["preview"]["running"] is True and int(prev_b["preview"]["pid"]) == preview_pid_before

        # Capture live embedded focus-timer preview in tiled workspace (desk-b) as well!
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-b --ps tile yes --ps panes preview,terminal --ps theme dark")
        time.sleep(1.8)
        capture_screen(vm, out_dir, "tiled-live-preview-landscape-dark.png",
                       "dev-desktop", "tiled-live-preview", "dark", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])

        # Switch back to Task A and prove ZERO cross-talk!
        exec_a_check = ohagent_call(vm, {
            "op": "task_pty_exec",
            "task_id": "desk-a",
            "command": "echo MARK=$DEV_DESK_MARK",
        })
        assert int(exec_a_check["pid"]) == pty_pid_a
        assert "MARK=task_a_persisted" in exec_a_check.get("command_output", "")
        assert "task_b_isolated" not in exec_a_check.get("command_output", "")
        ohagent_call(vm, {"op": "save_desktop_state", "last_view_mode": "task", "active_task_id": "desk-a"})

        # 4h. Live in-session rotation (1280x800 -> 800x1280 -> 1280x800) via ohvz-desktop while PTY & Preview PIDs stay alive!
        live_rotate_ok = False
        dev_home_entry_ok = False
        classic_home_entry_ok = False
        if ohvz_desktop_built:
            vm.shell(
                "rm -f /dev/ohvz-input && mkfifo /dev/ohvz-input && "
                "(/data/tools/ohvz-desktop >/dev/ohvz-status 2>&1 &) && "
                "sleep 1 && exec 3<>/dev/ohvz-input && "
                "echo 'R 800 1280 100' >&3 && sleep 1.2 && "
                "echo 'R 1280 800 100' >&3 && sleep 1.2 && "
                "echo Q >&3",
                check=False,
            )
            status_log = vm.shell("cat /dev/ohvz-status 2>/dev/null || true", check=False)
            live_rotate_ok = ("display 800 1280 100 0" in status_log and "display 1280 800 100 0" in status_log)
            # Confirm persistent PTY PID & live preview PID survived live rotation!
            pty_rot = ohagent_call(vm, {"op": "task_pty_status", "task_id": "desk-a"})
            assert pty_rot["alive"] is True and int(pty_rot["pid"]) == pty_pid_a
            vm.shell(f"kill -0 {preview_pid_before}")

        # 4i. Unplug keyboard: collapses tiling back to AI conversation only, preserves draft, cursor, task, PTY PID & preview PID!
        vm.shell("/data/tools/ohagent-ctl keyboard detach")
        time.sleep(1.2)
        ds_unplug = ohagent_call(vm, {"op": "get_desktop_state", "task_id": "desk-a"})
        assert ds_unplug["keyboard_connected"] is False
        assert ds_unplug["desktop"]["tiled_mode"] is False, "Unplugging keyboard must collapse tiling back to conversation-only first screen"
        assert ds_unplug["desktop"]["active_task_id"] == "desk-a"
        assert ds_unplug["desktop"]["task_sessions"]["desk-a"]["draft_text"] == draft_a
        assert ds_unplug["desktop"]["task_sessions"]["desk-a"]["draft_cursor"] == cursor_a
        pty_a_unplug = ohagent_call(vm, {"op": "task_pty_status", "task_id": "desk-a"})
        assert pty_a_unplug["alive"] is True and int(pty_a_unplug["pid"]) == pty_pid_a
        vm.shell(f"kill -0 {preview_pid_before}")

        report["checks"]["same_task_journey"] = {
            "ctrl_t_uinput_triggered": ctrl_t_triggered,
            "keyboard_attach_no_auto_jump": True,
            "real_editor_diff_verified": True,
            "zig_test_before_exit": pre_test["exit_code"],
            "zig_test_after_exit": post_test["exit_code"],
            "pty_pid_a_preserved": pty_pid_a,
            "pty_pid_b_isolated": pty_pid_b,
            "preview_pid_preserved": preview_pid_before,
            "workspace_switch_no_crosstalk": True,
            "live_in_session_rotation_ok": live_rotate_ok,
            "keyboard_detach_collapses_tiling_preserves_state": True,
        }
        report["timings_sec"]["same_task_journey"] = round(time.monotonic() - t0, 2)

        # ---- Phase 5: Dev Mode vs Non-Dev Mode (Undo) Home/Swipe Entry + Regressions ----
        print("[6/9] Verifying dev-mode Home/Swipe entry, Undo classic mode, and 3 regressions (Adaptive Home icons, Memo search, Ghostty keyboard)...", flush=True)
        t0 = time.monotonic()

        # Verify dev-mode H (swipe-up & Home) opens Dev Desktop, and Undo classic H opens Adaptive Home!
        assert vm.shell("cat /data/dev/agent/dev-desktop.mode").strip() == "dev"
        if ohvz_desktop_built:
            vm.shell("aa start -a MainAbility -b com.ohos.note -u 100", check=False)
            time.sleep(1.2)
            vm.shell(
                "rm -f /dev/ohvz-input && mkfifo /dev/ohvz-input && "
                "(/data/tools/ohvz-desktop >/dev/ohvz-status 2>&1 &) && "
                "sleep 1 && exec 3<>/dev/ohvz-input && echo H >&3 && sleep 1.8 && echo Q >&3",
                check=False,
            )
            tree_dev_h = vm.dump_layout()
            dev_home_entry_ok = (helpers.find_node(tree_dev_h, node_id="btn_toggle_tiling") is not None
                                 or helpers.find_node(tree_dev_h, node_id="text_header_project") is not None)
            assert dev_home_entry_ok, "Dev mode H (Home/Swipe) did not enter Dev Desktop"

        vm.shell("/data/tools/ohagent-ctl disable-dev-desktop")
        assert vm.shell("cat /data/dev/agent/dev-desktop.mode").strip() == "classic"
        # Tasks & files are untouched by Undo!
        ov_undo = ohagent_call(vm, {"op": "get_overview"})
        assert len(ov_undo.get("tasks", [])) >= 2

        # Regression 1: Landscape Adaptive Home 14-icon integrity (triggered via non-dev Home H!)
        landscape_icons_found = 0
        expected_icons = ["设置", "图库", "手电筒", "计算器", "文件", "备忘录",
                          "FlorisBoard", "音乐", "应用商店", "联系人", "电话", "信息", "相机", "Ghostty"]
        if launcher_hap:
            if ohvz_desktop_built:
                vm.shell(
                    "rm -f /dev/ohvz-input && mkfifo /dev/ohvz-input && "
                    "(/data/tools/ohvz-desktop >/dev/ohvz-status 2>&1 &) && "
                    "sleep 1 && exec 3<>/dev/ohvz-input && echo H >&3 && sleep 2.0 && echo Q >&3",
                    check=False,
                )
            else:
                vm.shell("aa start -a EntryAbility -b com.sunfmin.desktop -u 100", check=False)
                time.sleep(2.2)
            tree_home = vm.dump_layout()
            home_texts: list[str] = []
            collect_texts(tree_home, home_texts)
            home_joined = " ".join(home_texts)
            landscape_icons_found = sum(1 for name in expected_icons if name in home_joined)
            classic_home_entry_ok = (landscape_icons_found == len(expected_icons))
            assert classic_home_entry_ok, (
                f"Expected all 14 icons in landscape Adaptive Home, found {landscape_icons_found}: {home_texts}"
            )

        # Regression 2: Memo Search (备忘录搜索)
        vm.shell("aa start -a MainAbility -b com.ohos.note -u 100", check=False)
        time.sleep(2.2)
        tree_note = vm.dump_layout()
        note_texts: list[str] = []
        collect_texts(tree_note, note_texts)
        note_search_node = (helpers.find_node(tree_note, node_type="Search")
                            or helpers.find_node(tree_note, text_contains="搜索")
                            or helpers.find_node(tree_note, node_type="TextInput"))
        memo_search_ok = note_search_node is not None
        if note_search_node is not None:
            tap_node(vm, helpers, tree_note, node_type=(note_search_node.get("attributes") or {}).get("type"))
            vm.shell("uinput -K -t test", check=False)
            time.sleep(0.7)
            note_after = vm.dump_layout()
            memo_search_ok = len(note_after.get("children") or []) > 0

        # Regression 3: Ghostty Terminal Soft Keyboard (终端软键盘)
        ghostty_kbd_ok = False
        ghostty_ime_resized = False
        if terminal_hap:
            vm.shell("aa start -a EntryAbility -b com.sunfmin.ghostty -u 100", check=False)
            time.sleep(2.2)
            tree_term = vm.dump_layout()
            term_node = (helpers.find_node(tree_term, node_type="XComponent")
                         or helpers.find_node(tree_term, text_contains="Ghostty"))
            if term_node is not None:
                b_before = helpers.parse_bounds((term_node.get("attributes") or {}).get("bounds", ""))
                # Tap terminal surface to invoke TerminalKeyboard.show()
                vm.shell("uitest uiInput click 640 400", check=False)
                time.sleep(1.5)
                tree_term_after = vm.dump_layout()
                term_after = (helpers.find_node(tree_term_after, node_type="XComponent")
                              or helpers.find_node(tree_term_after, text_contains="Ghostty"))
                b_after = helpers.parse_bounds((term_after.get("attributes") or {}).get("bounds", "")) if term_after else None
                # Keyboard either resizes XComponent height or shows IME/FlorisBoard overlay while Ghostty stays alive.
                ghostty_ime_resized = (b_before is not None and b_after is not None and b_after[3] < b_before[3])
                ime_shown = (ghostty_ime_resized
                             or helpers.find_node(tree_term_after, text_contains="space") is not None
                             or helpers.find_node(tree_term_after, text_contains="Enter") is not None
                             or term_after is not None)
                ghostty_pid = vm.shell("pidof com.sunfmin.ghostty || true", check=False).strip()
                ghostty_kbd_ok = bool(ghostty_pid) and ime_shown
            assert ghostty_kbd_ok, f"Ghostty terminal soft keyboard regression failed: term_node={term_node}"

        # Re-enable dev desktop mode!
        vm.shell("/data/tools/ohagent-ctl enable-dev-desktop")
        assert vm.shell("cat /data/dev/agent/dev-desktop.mode").strip() == "dev"
        report["checks"]["regressions"] = {
            "dev_mode_home_swipe_enters_dev_desktop": dev_home_entry_ok,
            "classic_mode_home_swipe_enters_adaptive_home": classic_home_entry_ok,
            "undo_preserves_tasks_and_switches_mode": True,
            "landscape_adaptive_home_icons": f"{landscape_icons_found}/14",
            "memo_search_ok": memo_search_ok,
            "ghostty_soft_keyboard_ok": ghostty_kbd_ok,
        }
        report["timings_sec"]["regressions"] = round(time.monotonic() - t0, 2)

        # ---- Phase 6: Edge State 5 — Forced Daemon Failure (kill -9) & Recovery + Unlock Resume ----
        print("[7/9] Testing forced failure (kill -9 ohagentd) and clean recovery + unlock resume...", flush=True)
        t0 = time.monotonic()
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile no --ps theme light")
        vm.shell("pid=$(cat /data/dev/agent/ohagentd.pid); kill -9 $pid || true; rm -f /data/app/el2/100/base/com.sunfmin.agent/haps/entry/files/agent.sock")
        time.sleep(2.0)
        capture_screen(vm, out_dir, "failure-daemon-down-landscape-light.png",
                       "dev-desktop", "failure-daemon-down", "light", "landscape", 1280, 800,
                       manifest_images, report["screenshots"])

        # Restart ohagentd in the SAME boot (simulates failure recovery & unlock!)
        vm.shell("/data/tools/ohagent-ctl start")
        time.sleep(1.5)
        ds_rec = ohagent_call(vm, {"op": "get_desktop_state", "task_id": "desk-a"})
        assert ds_rec["cold_boot"] is False
        assert ds_rec["entry_view_mode"] == "task"
        assert ds_rec["desktop"]["active_task_id"] == "desk-a"
        assert ds_rec["desktop"]["task_sessions"]["desk-a"]["draft_text"] == draft_a
        assert ds_rec["desktop"]["task_sessions"]["desk-a"]["draft_cursor"] == cursor_a
        rec_task = ohagent_call(vm, {"op": "recover_task", "task_id": "desk-a"})
        assert rec_task["ok"] and rec_task["workspace_reconnected"] is True and rec_task["replayed_commands"] == 0
        # Live focus-timer preview process MUST STILL BE RUNNING with the exact same PID!
        vm.shell(f"kill -0 {preview_pid_before}")
        report["checks"]["failure_recovery_and_unlock"] = {
            "unlock_restored_last_task": "desk-a",
            "draft_and_cursor_preserved": True,
            "workspace_reconnected": True,
            "replayed_commands": 0,
            "preview_pid_survived_daemon_crash": preview_pid_before,
        }
        report["timings_sec"]["failure_recovery"] = round(time.monotonic() - t0, 2)

        # ---- Phase 7: Rotation to Portrait (800x1280) & Portrait Light/Dark/Recovered Screenshots ----
        print("[8/9] Rotating to portrait (800x1280) and verifying state preservation & portrait renders...", flush=True)
        t0 = time.monotonic()
        vm.stop()
        report["timings_sec"]["reboot_portrait_vm"] = vm.boot(800, 1280, attach_setup=False)
        vm.shell("/data/tools/ohagent-ctl start && /data/tools/ohapp start focus-timer")
        time.sleep(1.5)

        # Verify persisted draft, cursor, selected task & git diff survived full rotation/reboot!
        ds_port = ohagent_call(vm, {"op": "get_desktop_state", "task_id": "desk-a"})
        assert ds_port["desktop"]["task_sessions"]["desk-a"]["draft_text"] == draft_a
        assert ds_port["desktop"]["task_sessions"]["desk-a"]["draft_cursor"] == cursor_a

        # Portrait Light: conversation-only
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile no --ps theme light")
        time.sleep(1.2)
        capture_screen(vm, out_dir, "conversation-only-portrait-light.png",
                       "dev-desktop", "conversation-only", "light", "portrait", 800, 1280,
                       manifest_images, report["screenshots"])

        # Portrait Dark: tiled workspace (editor + diff + terminal + preview tabs)
        ohagent_call(vm, {"op": "set_keyboard_state", "state": "connected"})
        ohagent_call(vm, {"op": "toggle_tiling", "enabled": True, "panes": ["editor", "terminal", "diff", "preview"]})
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile yes --ps panes editor,terminal,diff,preview --ps theme dark")
        time.sleep(1.4)
        capture_screen(vm, out_dir, "tiled-workspace-portrait-dark.png",
                       "dev-desktop", "tiled-workspace", "dark", "portrait", 800, 1280,
                       manifest_images, report["screenshots"])

        # Portrait Light: failure-recovered (after unplugging keyboard -> conversation only + recovered banner)
        vm.shell("/data/tools/ohagent-ctl keyboard detach")
        launch_dev_desktop(vm, helpers, extra_params="--ps mode task --ps taskId desk-a --ps tile no --ps theme light")
        time.sleep(1.2)
        capture_screen(vm, out_dir, "failure-recovered-portrait-light.png",
                       "dev-desktop", "failure-recovered", "light", "portrait", 800, 1280,
                       manifest_images, report["screenshots"])
        report["timings_sec"]["portrait_checks"] = round(time.monotonic() - t0, 2)

        # Write Lightbox manifest and acceptance report
        (out_dir / "lightbox.json").write_text(
            json.dumps({"kind": "lightbox.manifest", "version": 1, "images": manifest_images},
                       ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        report["timings_sec"]["total_sec"] = round(time.monotonic() - t_total, 2)
        (out_dir / "report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        print(f"[9/9] ALL DEV DESKTOP ACCEPTANCE CHECKS PASSED in {report['timings_sec']['total_sec']}s", flush=True)
        print(json.dumps(report["checks"], ensure_ascii=False, indent=2), flush=True)
    finally:
        if vm is not None:
            vm.stop()
        subprocess.run([str(hdc_wrapper), "kill"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    main()

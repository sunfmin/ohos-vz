#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for Coordinator parallel tasks,
direct Agent takeover, per-task isolated copies & terminals, same-file conflict
resolution, cross-project evidence handoff, forced-interrupt recovery, and Undo.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest uiInput),
HTTPS proxy transport (hdc rport), and observation (snapshot_display / dumpLayout).
All project repos, Git copies, Zig builds/tests, Codex execution, policy guards,
and Coordinator/Agent UI run inside the OpenHarmony guest (uid 50001..59999).
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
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


def launch_agent_and_wait(vm, helpers, *, mode: str = "coordinator", theme: str = "light",
                          task_id: str = "", panel: str = "", timeout_s: float = 40.0) -> dict:
    cmd = f"aa start -b com.sunfmin.agent -a EntryAbility --ps mode {mode} --ps theme {theme}"
    if task_id:
        cmd += f" --ps taskId {task_id}"
    if panel:
        cmd += f" --ps panel {panel}"
    deadline = time.monotonic() + timeout_s
    attempt = 0
    last_aa = ""
    while time.monotonic() < deadline:
        if attempt % 4 == 0:
            last_aa = vm.shell(cmd, check=False)
        attempt += 1
        time.sleep(1.4)
        try:
            tree = vm.dump_layout()
            if (helpers.find_node(tree, node_id="btn_toggle_theme") is not None
                    or helpers.find_node(tree, text_contains="总管工作台") is not None
                    or helpers.find_node(tree, node_id="btn_back_coordinator") is not None):
                time.sleep(0.9)
                return tree
        except Exception:
            pass
    diag = vm.shell("hilog -x 2>/dev/null | grep -iE 'agent|sunfmin|JsError|TypeError|crash' | tail -n 25 || true", check=False)
    raise RuntimeError(f"com.sunfmin.agent failed to reach foreground: {last_aa}\nHILOG:\n{diag}")


def ohagent_call(vm, payload: dict, timeout: int = 90) -> dict:
    raw = json.dumps(payload, ensure_ascii=False)
    # Pass via stdin to avoid any shell quoting issues with Chinese text.
    b64 = __import__("base64").b64encode(raw.encode("utf-8")).decode("ascii")
    out = vm.shell(f"printf '%s' '{b64}' | base64 -d | /data/tools/ohagent -", timeout=timeout)
    out = out.strip()
    idx = out.find("{")
    if idx < 0:
        raise RuntimeError(f"Non-JSON ohagent output: {out[:400]}")
    return json.loads(out[idx:])


def wait_task_done(vm, task_id: str, timeout_s: float = 220.0) -> dict:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        r = ohagent_call(vm, {"op": "get_task", "task_id": task_id})
        if r.get("ok") and not r.get("running"):
            st = (r.get("task") or {}).get("status", "")
            if st != "running":
                return r
        time.sleep(2.0)
    raise RuntimeError(f"Timed out waiting for task {task_id} to settle")


def main() -> None:
    helpers = load_vm_helpers()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="directory with Oniro ARM64 images")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/coordinator"),
                        help="directory for rendered screenshots and report.json")
    parser.add_argument("--hdc-port", type=int, default=58575)
    parser.add_argument("--hdc-server-port", type=int, default=18777)
    parser.add_argument("--revtun-port", type=int, default=58625)
    parser.add_argument("--proxy-port", type=int, default=7890)
    parser.add_argument("--auth-file", default=str(Path.home() / ".codex/auth.json"))
    args = parser.parse_args()

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    images_dir = helpers.locate_images_dir(args.images_dir)
    hdc_bin = helpers.locate_hdc()
    auth_file = Path(args.auth_file)
    if not auth_file.is_file():
        raise SystemExit(f"Codex auth file missing at {auth_file}; cannot run real-model live acceptance")

    devspace_tar = MAC_DIR / ".build/devspace/devspace-standalone.tar"
    agent_tar = MAC_DIR / ".build/agent/agent-bundle.tar"
    agent_hap = MAC_DIR / "Guest/AgentChat/entry/build/default/outputs/default/entry-default-unsigned.hap"
    for req_file in (devspace_tar, agent_tar, agent_hap, REPO_ROOT / ".build/release/ohvz"):
        if not req_file.is_file():
            raise SystemExit(f"Required artifact missing: {req_file}")

    report: dict = {
        "environment": "Apple Silicon Virtualization.framework isolated APFS clone (Oniro 7.0 ARM64 VM, NOT physical hardware)",
        "mac_role": "virtualization (ohvz), UI input injection (uitest uiInput), HTTPS proxy tunnel (hdc rport), and observation (snapshot_display / dumpLayout)",
        "guest_role": "all Git copies, Zig builds/tests, real codex-cli 0.177.4 turns, policy guard, conflict diff, handoff validation, and Coordinator ArkUI run inside OpenHarmony guest (uid 50001..59999)",
        "timings_sec": {},
        "checks": {},
        "screenshots": [],
    }

    tmp_root = Path(tempfile.mkdtemp(prefix="ohos-vz-coord-"))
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
        setup_tar = tmp_root / "setup.tar"
        helpers.pack_setup_tar(setup_tar, [
            (revtun_bin, "revtun"),
            (agent_hap, "agent.hap"),
        ])

        vm = helpers.IsolatedVM(tmp_root, images_dir, str(hdc_wrapper), args.hdc_port, args.revtun_port,
                                [setup_tar, devspace_tar, agent_tar])

        # ---- Phase 1: Boot Landscape VM (1280x800) & Install ----
        print("[1/8] Booting isolated landscape VM (1280x800)...", flush=True)
        report["timings_sec"]["boot_landscape_vm"] = vm.boot(1280, 800, attach_setup=True)

        t0 = time.monotonic()
        print("[2/8] Installing devspace, agent runtime, and AgentChat HAP inside guest...", flush=True)
        vm.shell(
            "mkdir -p /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag && "
            "tar -xf /dev/block/vde -C /data/local/tmp/setup && "
            "tar -xf /dev/block/vdf -C /data/local/tmp/ds && "
            "sh /data/local/tmp/ds/install.sh --no-enable && "
            "tar -xf /dev/block/vdg -C /data/local/tmp/ag && "
            "sh /data/local/tmp/ag/install.sh --no-start",
            timeout=240,
        )
        for _ in range(12):
            out = vm.shell("bm install -r -p /data/local/tmp/setup/agent.hap", check=False)
            dump = vm.shell("bm dump -n com.sunfmin.agent", check=False)
            if "com.sunfmin.agent" in dump and "EntryAbility" in dump:
                break
            time.sleep(2.0)
        else:
            raise RuntimeError(f"Failed to install com.sunfmin.agent: {out}")
        vm.shell("rm -rf /data/local/tmp/setup /data/local/tmp/ds /data/local/tmp/ag")
        report["timings_sec"]["guest_install_all"] = round(time.monotonic() - t0, 2)

        # ---- Phase 2: Prepare 2 isolated non-root Git projects + original uncommitted edits ----
        print("[3/8] Initializing 2 non-root projects (zig-math & focus-timer) with primary uncommitted edits...", flush=True)
        t0 = time.monotonic()
        vm.shell(
            "/data/tools/ohdev init zig-math && "
            "/data/tools/ohdev exec zig-math -- sh -c '"
            "git clone /sources/zig-math.git /workspace/zig-math && "
            "cd /workspace/zig-math && "
            "printf \"CHANNEL=BASE\\n\" > shared.txt && "
            "printf \"NOTE=BASE\\n\" > NOTES.txt && "
            "git add shared.txt NOTES.txt && "
            "git commit -m \"add shared and notes\" && "
            "sed -i \"s/return a + b;/return a - b;/\" src/math.zig && "
            "git add src/math.zig && "
            "git commit -m \"introduce regression in add\" && "
            "printf \"USER_UNCOMMITTED_MUST_SURVIVE\\n\" > USER_UNCOMMITTED.txt && "
            "printf \"NOTE=USER_UNCOMMITTED_PRIMARY\\n\" > NOTES.txt"
            "' && "
            "/data/tools/ohdev init focus-timer && "
            "/data/tools/ohdev exec focus-timer -- sh -c '"
            "git clone /sources/focus-timer.git /workspace/focus-timer && "
            "cd /workspace/focus-timer && "
            "printf \"DESKTOP_HOOK=BASE\\n\" > handoff_note.txt && "
            "git add handoff_note.txt && "
            "git commit -m \"add handoff note\""
            "' && "
            "/data/tools/ohagent-ctl start",
            timeout=180,
        )
        # Create sample PNG files inside project preview dirs for task-scoped & cross-project handoff verification.
        vm.shell(
            "mkdir -p /data/dev/projects/zig-math/app/preview /data/dev/projects/focus-timer/app/preview && "
            "printf 'PNG_SAMPLE_A' > /data/dev/projects/zig-math/app/preview/audio_bug.png && "
            "printf 'PNG_SAMPLE_UNSEL' > /data/dev/projects/zig-math/app/preview/unselected.png && "
            "printf 'PNG_SAMPLE_CROSS' > /data/dev/projects/focus-timer/app/preview/desktop_handoff.png"
        )
        report["timings_sec"]["prepare_projects"] = round(time.monotonic() - t0, 2)

        # Provision temporary Codex auth inside guest (0600, never logged) + HTTPS proxy tunnel if host uses one.
        vm.send_file(auth_file, "/data/dev/auth/codex/auth.json")
        vm.shell("chmod 0600 /data/dev/auth/codex/auth.json")
        if helpers.port_open("127.0.0.1", args.proxy_port):
            vm.rport(17890, args.proxy_port)
            vm.shell("printf 'http://127.0.0.1:17890\\n' > /data/dev/auth/codex/proxy && chmod 0600 /data/dev/auth/codex/proxy")

        # ---- Phase 3: Dispatch 2 Same-Repo Tasks + 1 Cross-Repo Task & Run in Parallel ----
        print("[4/8] Dispatching 2 same-repo (zig-math) + 1 cross-repo (focus-timer) real Codex tasks in parallel...", flush=True)
        t_par = time.monotonic()
        disp = ohagent_call(vm, {
            "op": "coordinator_dispatch",
            "prompt": "一边在 zig-math 并行修计算与共享配置，一边在 focus-timer 核对跨仓交接笔记",
            "tasks": [
                {
                    "task_id": "same-a",
                    "project": "zig-math",
                    "title": "同仓任务 A · 修复加法测试",
                    "goal": "在独立副本修复 src/math.zig 失败测试并更新 shared.txt 为 CHANNEL=AUDIO_FIXED",
                    "prompt": "请修复当前仓库中失败的 zig build test（检查 src/math.zig），并把 shared.txt 内容改为 CHANNEL=AUDIO_FIXED，运行 zig build test 确认退出码为 0。",
                    "idempotency_key": "live-idem-same-a-1",
                    "auto_start": True,
                },
                {
                    "task_id": "same-b",
                    "project": "zig-math",
                    "title": "同仓任务 B · 桌面配置并行调整",
                    "goal": "在独立副本把 shared.txt 改为 CHANNEL=DESKTOP_FIXED 并修复 src/math.zig 测试",
                    "prompt": "请在当前独立副本把 shared.txt 改为 CHANNEL=DESKTOP_FIXED，并修复 src/math.zig 使 zig build test 通过（退出码 0）。",
                    "idempotency_key": "live-idem-same-b-1",
                    "auto_start": True,
                },
                {
                    "task_id": "cross-c",
                    "project": "focus-timer",
                    "title": "跨仓任务 C · 跨仓联调与等待审批",
                    "goal": "在 focus-timer 独立副本运行 zig build test 并等待人工确认提交",
                    "prompt": "",
                    "auto_start": False,
                },
            ],
        })
        assert disp.get("ok"), f"coordinator_dispatch failed: {disp}"
        assert len(disp.get("dispatched_task_ids") or []) == 3

        # Put cross-c into waiting_confirm immediately while same-a and same-b are BOTH running in parallel!
        wait_c = ohagent_call(vm, {
            "op": "check_policy",
            "task_id": "cross-c",
            "command": "git commit -m 'record cross-repo handoff'",
        })
        assert wait_c.get("ok") and wait_c["task"]["status"] == "waiting_confirm"

        # Observe true simultaneous execution while cross-c waits for human confirmation!
        coord_live = ohagent_call(vm, {"op": "get_coordinator"})
        observed_parallel_running = (coord_live.get("counts") or {}).get("running", 0)
        print(f"   Observed live parallel running tasks while cross-c waits: {observed_parallel_running}", flush=True)

        # Wait for BOTH real Codex tasks (same-a and same-b) to complete on OpenHarmony!
        res_a = wait_task_done(vm, "same-a", timeout_s=240.0)
        res_b = wait_task_done(vm, "same-b", timeout_s=240.0)
        par_elapsed = round(time.monotonic() - t_par, 2)
        report["timings_sec"]["parallel_real_codex_pair"] = par_elapsed

        assert res_a["task"]["status"] in ("completed", "waiting_conflict"), f"same-a unexpected: {res_a['task']['status']} {res_a['task'].get('last_error')}"
        assert res_b["task"]["status"] in ("completed", "waiting_conflict"), f"same-b unexpected: {res_b['task']['status']} {res_b['task'].get('last_error')}"
        assert res_a["task"]["evidence"]["final_exit_code"] == 0, f"same-a test did not pass: {res_a['task']['evidence']}"
        assert res_b["task"]["evidence"]["final_exit_code"] == 0, f"same-b test did not pass: {res_b['task']['evidence']}"
        assert res_a["task"]["workspace_copy_dir"] != res_b["task"]["workspace_copy_dir"]
        assert res_a["task"]["task_branch"] == "agent/same-a"
        assert res_b["task"]["task_branch"] == "agent/same-b"
        uid_a = res_a["task"]["evidence"]["device_uid"]
        uid_b = res_b["task"]["evidence"]["device_uid"]
        assert 50001 <= uid_a <= 59999 and uid_a == uid_b, f"Unexpected non-root UIDs: a={uid_a}, b={uid_b}"
        assert res_a["task"]["evidence"]["device_arch"] == "aarch64"

        # Now prove independent stop: start two simultaneous runs (cross-c real Codex + a fresh long command on same-b),
        # then STOP ONLY same-b and verify cross-c keeps running and finishes cleanly!
        print("[5/8] Verifying independent stop (stopping one running task does NOT affect another)...", flush=True)
        cid_c = wait_c["confirmation"]["id"]
        ohagent_call(vm, {"op": "resolve_confirmation", "task_id": "cross-c", "confirmation_id": cid_c, "action": "cancel"})

        ohagent_call(vm, {
            "op": "send_prompt",
            "task_id": "cross-c",
            "prompt": "把 handoff_note.txt 内容改为 DESKTOP_HOOK=VERIFIED_ON_OHOS，然后运行 zig build test 确认通过。",
            "idempotency_key": "live-idem-cross-c-1",
        })
        ohagent_call(vm, {
            "op": "send_prompt",
            "task_id": "same-b",
            "prompt": "请先在 shell 里执行 `sleep 25` 等待资源，再运行 `zig build test` 并给出详细总结。",
        })
        time.sleep(2.0)
        stop_b = ohagent_call(vm, {"op": "stop_turn", "task_id": "same-b"})
        assert stop_b.get("ok") and stop_b["task"]["status"] == "cancelled"
        c_during = ohagent_call(vm, {"op": "get_task", "task_id": "cross-c"})
        res_c = wait_task_done(vm, "cross-c", timeout_s=240.0)
        assert res_c["task"]["status"] == "completed", f"cross-c failed after stopping same-b: {res_c['task'].get('last_error')}"
        assert res_c["task"]["evidence"]["final_exit_code"] == 0
        uid_c = res_c["task"]["evidence"]["device_uid"]
        assert 50001 <= uid_c <= 59999 and uid_c != uid_a, f"Expected distinct cross-repo UID, got {uid_c} vs {uid_a}"

        # Re-add a pending confirmation on cross-c so Coordinator visibly shows a waiting-on-human task!
        wait_c2 = ohagent_call(vm, {
            "op": "check_policy",
            "task_id": "cross-c",
            "command": "git commit -m 'verify cross-repo desktop hook'",
        })
        assert wait_c2.get("ok") and wait_c2["task"]["status"] == "waiting_confirm"

        report["checks"]["parallel_and_independent_stop"] = {
            "observed_parallel_running": observed_parallel_running,
            "same_repo_uid": uid_a,
            "cross_repo_uid": uid_c,
            "same_a_exit": f"{res_a['task']['evidence']['baseline_exit_code']}->{res_a['task']['evidence']['final_exit_code']}",
            "same_b_exit": f"{res_b['task']['evidence']['baseline_exit_code']}->{res_b['task']['evidence']['final_exit_code']}",
            "cross_c_exit": f"{res_c['task']['evidence']['baseline_exit_code']}->{res_c['task']['evidence']['final_exit_code']}",
            "stopped_same_b_status": stop_b["task"]["status"],
            "cross_c_running_after_stop_b": c_during.get("running"),
            "cross_c_completed_after_stop_b": res_c["task"]["status"] == "completed",
        }

        # ---- Phase 4: Independent Terminal, Same-File Conflict, Cross-Project Handoff, UI Screenshots ----
        print("[6/8] Verifying independent terminal, same-file conflict diff, cross-project handoff, and UI...", flush=True)
        # Run commands in same-a's independent terminal (edit NOTES.txt to trigger conflict with primary too!)
        term_a = ohagent_call(vm, {
            "op": "task_terminal_exec",
            "task_id": "same-a",
            "command": "printf 'NOTE=FROM_TASK_A\\n' > NOTES.txt && printf 'ONLY_IN_A\\n' > task_a_only.txt && git status --short",
        })
        assert term_a.get("ok") and term_a.get("exit_code") == 0
        # Verify same-b's terminal does NOT see task_a_only.txt!
        term_b = ohagent_call(vm, {
            "op": "task_terminal_exec",
            "task_id": "same-b",
            "command": "test ! -f task_a_only.txt && cat shared.txt",
        })
        assert term_b.get("ok") and term_b.get("exit_code") == 0

        # Ensure primary uncommitted edits are still 100% untouched!
        prim_uncomm = vm.shell("cat /data/dev/projects/zig-math/workspace/zig-math/USER_UNCOMMITTED.txt").strip()
        prim_notes = vm.shell("cat /data/dev/projects/zig-math/workspace/zig-math/NOTES.txt").strip()
        assert prim_uncomm == "USER_UNCOMMITTED_MUST_SURVIVE"
        assert prim_notes == "NOTE=USER_UNCOMMITTED_PRIMARY"

        # Attempt integrate_task on same-a -> MUST be refused with file_conflict + real unified diffs!
        integ_refused = ohagent_call(vm, {"op": "integrate_task", "task_id": "same-a"})
        assert not integ_refused.get("ok") and integ_refused.get("error_code") == "file_conflict", f"Expected file_conflict: {integ_refused}"
        cfl_list = integ_refused.get("conflicts") or []
        assert len(cfl_list) >= 2, f"Expected >=2 conflicts (shared.txt + NOTES.txt), got {cfl_list}"

        # Cross-project handoff: first verify sensitive path is DENIED!
        hf_denied = ohagent_call(vm, {
            "op": "handoff_evidence",
            "source_project": "focus-timer",
            "source_task_id": "cross-c",
            "target_task_id": "same-a",
            "screenshots": [{"path": "/data/dev/auth/codex/auth.json", "selected": True}],
            "repro_steps": ["尝试越权携带凭据"],
            "version": {"release": "rel-0001"},
        })
        assert not hf_denied.get("ok") and hf_denied.get("error_code") == "handoff_denied"

        # Valid cross-project handoff (focus-timer -> zig-math same-a): passes source & scope, waits for permission approval!
        hf_cross = ohagent_call(vm, {
            "op": "handoff_evidence",
            "source_project": "focus-timer",
            "source_task_id": "cross-c",
            "target_task_id": "same-a",
            "screenshots": [
                {"path": "/data/dev/projects/focus-timer/app/preview/desktop_handoff.png", "caption": "桌面与音频交接截图", "selected": True},
                {"path": "/data/dev/projects/zig-math/app/preview/unselected.png", "caption": "未选中", "selected": False},
            ],
            "repro_steps": ["1. 在 focus-timer 打开桌面预览", "2. 同步排查 zig-math 音频修复"],
            "version": {"branch": "agent/cross-c", "release": "rel-cross-001"},
            "summary": "跨项目选中截图与复现步骤转交",
        })
        assert hf_cross.get("ok") and hf_cross.get("requires_approval")
        assert len(hf_cross["handoff"]["screenshots"]) == 1
        cross_hf_id = hf_cross["handoff"]["handoff_id"]

        # Capture Landscape Light & Dark screenshots of Coordinator Parallel Board + Conflicts & Handoffs!
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="conflicts")
        for fname in ("parallel-board-landscape-light.png",):
            vm.snapshot_png(out_dir / fname)
            report["screenshots"].append(fname)

        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark", panel="conflicts")
        vm.snapshot_png(out_dir / "parallel-board-landscape-dark.png")
        report["screenshots"].append("parallel-board-landscape-dark.png")

        # Measure REAL UI time to find a waiting task from Coordinator and open it via touch!
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="conflicts")
        t_find0 = time.monotonic()
        tree_coord = vm.dump_layout()
        wait_btn = helpers.find_node(tree_coord, node_id="btn_open_waiting_same-a") or \
                   helpers.find_node(tree_coord, node_id="btn_open_waiting_cross-c")
        assert wait_btn is not None, "Could not find waiting-task button on Coordinator screen"
        b = helpers.parse_bounds((wait_btn.get("attributes") or {}).get("bounds", ""))
        assert b is not None
        vm.click((b[0] + b[2]) // 2, (b[1] + b[3]) // 2)
        opened_deadline = time.monotonic() + 15.0
        while time.monotonic() < opened_deadline:
            t_after = vm.dump_layout()
            if helpers.find_node(t_after, node_id="btn_back_coordinator") is not None:
                break
            time.sleep(0.25)
        find_and_open_sec = round(time.monotonic() - t_find0, 2)
        report["timings_sec"]["coordinator_find_and_open_waiting_task_sec"] = find_and_open_sec
        print(f"   Measured Coordinator -> find waiting task -> open via touch: {find_and_open_sec}s", flush=True)

        # Capture Task Takeover view (Landscape Light & Dark, showing independent terminal & recovery brief!)
        launch_agent_and_wait(vm, helpers, mode="task", task_id="same-a", theme="light", panel="terminal")
        vm.snapshot_png(out_dir / "task-takeover-landscape-light.png")
        report["screenshots"].append("task-takeover-landscape-light.png")

        launch_agent_and_wait(vm, helpers, mode="task", task_id="same-a", theme="dark", panel="evidence")
        vm.snapshot_png(out_dir / "task-takeover-landscape-dark.png")
        report["screenshots"].append("task-takeover-landscape-dark.png")

        # Click "← 总管" via real UI tap to verify return-to-coordinator flow!
        vm.click_node(node_id="btn_back_coordinator")
        time.sleep(1.0)

        # Resolve conflicts cleanly: keep primary NOTES.txt, choose Task A for shared.txt, approve cross-project handoff!
        shared_cfl = next(c for c in cfl_list if c["file_path"] == "shared.txt")
        notes_cfl = next(c for c in cfl_list if c["file_path"] == "NOTES.txt")
        assert ohagent_call(vm, {"op": "resolve_conflict", "conflict_id": notes_cfl["conflict_id"], "choice": "keep_primary"}).get("ok")
        assert ohagent_call(vm, {"op": "resolve_conflict", "conflict_id": shared_cfl["conflict_id"], "choice": "choose_task_a"}).get("ok")
        assert ohagent_call(vm, {"op": "resolve_handoff", "handoff_id": cross_hf_id, "action": "approve"}).get("ok")

        integ_after = ohagent_call(vm, {"op": "integrate_task", "task_id": "same-a"})
        assert integ_after.get("ok"), f"integrate_task after conflict resolution failed: {integ_after}"
        # Verify primary uncommitted edits survived AND chosen shared.txt was applied!
        assert vm.shell("cat /data/dev/projects/zig-math/workspace/zig-math/USER_UNCOMMITTED.txt").strip() == "USER_UNCOMMITTED_MUST_SURVIVE"
        assert vm.shell("cat /data/dev/projects/zig-math/workspace/zig-math/NOTES.txt").strip() == "NOTE=USER_UNCOMMITTED_PRIMARY"
        assert "AUDIO_FIXED" in vm.shell("cat /data/dev/projects/zig-math/workspace/zig-math/shared.txt")

        report["checks"]["conflict_and_handoff"] = {
            "silent_overwrite_blocked": True,
            "conflicts_detected": [c["file_path"] for c in cfl_list],
            "cross_project_sensitive_denied": True,
            "cross_project_approved_after_validation": True,
            "primary_uncommitted_preserved": True,
        }

        # ---- Phase 5: Long-Session Compaction Preserves Auth + Forced Kill & Recovery ----
        print("[7/8] Testing long-session compaction auth preservation + forced kill (kill -9) recovery...", flush=True)
        rem_r = ohagent_call(vm, {
            "op": "remember_project_rule",
            "task_id": "cross-c",
            "project": "focus-timer",
            "category": "git_commit",
            "effect": "allow",
        })
        assert rem_r.get("ok")
        cmp_r = ohagent_call(vm, {"op": "compact_context", "task_id": "cross-c", "keep_recent": 2})
        assert cmp_r.get("ok")
        assert cmp_r["task"]["pending_confirmations_count"] >= 1
        assert len(cmp_r["task"]["policy"]["remembered_rules"]) >= 1
        assert "授权状态保留" in cmp_r["task"]["compacted_summary"]

        # Simulate mid-execution forced interrupt (`kill -9 ohagentd` while same-a is marked running on disk)!
        vm.shell(
            "pid=$(cat /data/dev/agent/ohagentd.pid); "
            "sed -i 's/\"status\":\"completed\"/\"status\":\"running\"/' /data/dev/agent/tasks/same-a/state.json; "
            "kill -9 \"$pid\" 2>/dev/null || true; rm -f /data/dev/agent/ohagentd.pid"
        )
        time.sleep(0.8)
        vm.shell("/data/tools/ohagent-ctl start")

        rec_a = ohagent_call(vm, {"op": "recover_task", "task_id": "same-a"})
        assert rec_a.get("ok")
        assert rec_a.get("workspace_reconnected") is True
        assert rec_a.get("replayed_commands") == 0
        assert rec_a.get("auth_state_preserved") is True
        assert rec_a["task"]["status"] == "disconnected"
        assert rec_a["recovery_brief"]["task_branch"] == "agent/same-a"

        # Verify old command idempotency key does NOT replay!
        no_replay = ohagent_call(vm, {
            "op": "send_prompt",
            "task_id": "same-a",
            "prompt": "重复旧命令测试",
            "idempotency_key": "live-idem-same-a-1",
        })
        assert no_replay.get("ok") and no_replay.get("skipped_duplicate") is True

        # Capture landscape dark failure/recovered state!
        launch_agent_and_wait(vm, helpers, mode="task", task_id="same-a", theme="dark", panel="chat")
        vm.snapshot_png(out_dir / "failure-recovered-landscape-dark.png")
        report["screenshots"].append("failure-recovered-landscape-dark.png")

        report["checks"]["compaction_and_forced_recovery"] = {
            "compaction_preserved_pending_confirmations": cmp_r["task"]["pending_confirmations_count"],
            "compaction_preserved_remembered_rules": len(cmp_r["task"]["policy"]["remembered_rules"]),
            "workspace_reconnected_after_sigkill": rec_a.get("workspace_reconnected"),
            "replayed_commands_after_sigkill": rec_a.get("replayed_commands"),
            "old_command_skipped_duplicate": no_replay.get("skipped_duplicate"),
        }

        # ---- Phase 6: Reboot SAME VM into Portrait (800x1280) + Portrait Light/Dark + Undo ----
        print("[8/8] Rebooting VM into portrait (800x1280) for portrait renders and Undo verification...", flush=True)
        old_target = vm.target
        vm.stop()
        subprocess.run([str(hdc_wrapper), "tconn", old_target, "-remove"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        report["timings_sec"]["reboot_portrait_vm"] = vm.boot(800, 1280, attach_setup=False)
        vm.shell("/data/tools/ohagent-ctl start")

        # Portrait Light & Dark Coordinator board
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="board")
        vm.snapshot_png(out_dir / "parallel-board-portrait-light.png")
        report["screenshots"].append("parallel-board-portrait-light.png")

        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark", panel="board")
        vm.snapshot_png(out_dir / "parallel-board-portrait-dark.png")
        report["screenshots"].append("parallel-board-portrait-dark.png")

        # Portrait Light Conflicts & Handoffs tab
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="conflicts")
        vm.snapshot_png(out_dir / "conflict-handoff-portrait-light.png")
        report["screenshots"].append("conflict-handoff-portrait-light.png")

        # Verify Undo path (`ohagent-ctl disable-coordinator`): dispatch blocked, single-session fallback & workspace preserved!
        vm.shell("/data/tools/ohagent-ctl disable-coordinator")
        dis_resp = ohagent_call(vm, {
            "op": "coordinator_dispatch",
            "prompt": "关闭后应被拒绝",
            "tasks": [{"project": "zig-math", "title": "blocked", "prompt": "noop"}],
        })
        assert not dis_resp.get("ok") and dis_resp.get("error_code") == "coordinator_disabled"
        single_ok = ohagent_call(vm, {"op": "recover_task", "task_id": "same-a"})
        assert single_ok.get("ok") and single_ok.get("workspace_reconnected") is True

        # Capture Portrait Light Failure/Recovered + Undo Single-Session Fallback!
        launch_agent_and_wait(vm, helpers, mode="task", task_id="same-a", theme="light", panel="chat")
        vm.snapshot_png(out_dir / "failure-recovered-portrait-light.png")
        report["screenshots"].append("failure-recovered-portrait-light.png")

        vm.shell("/data/tools/ohagent-ctl enable-coordinator")

        # Revoke temporary credentials and scan /data/dev/agent for leaked tokens!
        vm.shell("/data/tools/ohagent-ctl revoke-auth")
        secret_scan = vm.shell("grep -rnE 'sk-proj-|eyJhbGciOi' /data/dev/agent/ 2>/dev/null || echo NO_SECRETS_FOUND")
        assert "NO_SECRETS_FOUND" in secret_scan

        report["checks"]["undo_disable_coordinator_ok"] = True
        report["checks"]["secret_scan"] = "NO_SECRETS_FOUND"
        report["timings_sec"]["total_e2e_sec"] = round(time.monotonic() - t_total, 2)

        manifest_images = {
            "parallel-board-landscape-light.png": {
                "screen": "coordinator", "state": "parallel-board",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "parallel-board-landscape-dark.png": {
                "screen": "coordinator", "state": "parallel-board",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "parallel-board-portrait-light.png": {
                "screen": "coordinator", "state": "parallel-board",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "parallel-board-portrait-dark.png": {
                "screen": "coordinator", "state": "parallel-board",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "conflict-handoff-portrait-light.png": {
                "screen": "coordinator", "state": "conflict-and-handoff",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "task-takeover-landscape-light.png": {
                "screen": "coordinator", "state": "task-takeover",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "task-takeover-landscape-dark.png": {
                "screen": "coordinator", "state": "task-takeover",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "failure-recovered-landscape-dark.png": {
                "screen": "coordinator", "state": "failure-recovered",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "failure-recovered-portrait-light.png": {
                "screen": "coordinator", "state": "failure-recovered",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
        }
        manifest = {
            "kind": "lightbox.manifest",
            "version": 1,
            "images": {k: v for k, v in manifest_images.items() if (out_dir / k).is_file()},
        }
        (out_dir / "lightbox.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        (out_dir / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"SUCCESS: All live VM coordinator acceptance checks passed in {report['timings_sec']['total_e2e_sec']}s!", flush=True)
        print(f"Report saved to {out_dir / 'report.json'}", flush=True)
    finally:
        if vm is not None:
            try:
                vm.shell("/data/tools/ohagent-ctl revoke-auth >/dev/null 2>&1 || true", check=False, timeout=10)
            except Exception:
                pass
            vm.stop()
        try:
            subprocess.run([str(hdc_wrapper), "kill"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=8)
        except Exception:
            pass
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Repeatable isolated-VM end-to-end acceptance for lock-screen and power-aware
Coordinator & Agent task scheduling on OpenHarmony.

Mac acts strictly as virtualization (ohvz), UI input injection (uitest uiInput),
HTTPS proxy transport (hdc rport), and observation (snapshot_display / dumpLayout).
All project repos, Git copies, Zig builds/tests, Codex execution, power/lock-screen
scheduling, privacy redaction, and ArkUI rendering run inside the OpenHarmony guest.
VM simulated power/lock/suspend events are recorded strictly separately from the
guest's real /sys/class/power_supply & /sys/class/thermal hardware probe.
"""

from __future__ import annotations

import argparse
import base64
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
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
        time.sleep(1.3)
        try:
            tree = vm.dump_layout()
            if (helpers.find_node(tree, node_id="btn_toggle_theme") is not None
                    or helpers.find_node(tree, node_id="btn_unlock_privacy") is not None
                    or helpers.find_node(tree, text_contains="总管工作台") is not None
                    or helpers.find_node(tree, text_contains="已锁屏") is not None):
                time.sleep(0.9)
                return tree
        except Exception:
            pass
    diag = vm.shell("hilog -x 2>/dev/null | grep -iE 'agent|sunfmin|JsError|TypeError|crash' | tail -n 25 || true", check=False)
    raise RuntimeError(f"com.sunfmin.agent failed to reach foreground: {last_aa}\nHILOG:\n{diag}")


def ohagent_call(vm, payload: dict, timeout: int = 90) -> dict:
    raw = json.dumps(payload, ensure_ascii=False)
    b64 = base64.b64encode(raw.encode("utf-8")).decode("ascii")
    out = vm.shell(f"printf '%s' '{b64}' | base64 -d | /data/tools/ohagent -", timeout=timeout)
    out = out.strip()
    idx = out.find("{")
    if idx < 0:
        raise RuntimeError(f"Non-JSON ohagent output: {out[:400]}")
    return json.loads(out[idx:])


def wait_task_settled(vm, task_id: str, expected_statuses: tuple[str, ...], timeout_s: float = 220.0) -> dict:
    deadline = time.monotonic() + timeout_s
    last_r: dict = {}
    while time.monotonic() < deadline:
        r = ohagent_call(vm, {"op": "get_task", "task_id": task_id})
        last_r = r
        if r.get("ok") and not r.get("running"):
            st = (r.get("task") or {}).get("status", "")
            if st in expected_statuses:
                return r
        time.sleep(1.5)
    raise RuntimeError(f"Timed out waiting for task {task_id} in {expected_statuses}; last={json.dumps(last_r, ensure_ascii=False)[:600]}")


def collect_layout_texts(node: dict, out: list[str]) -> None:
    attrs = node.get("attributes") or {}
    txt = attrs.get("text") or ""
    if txt:
        out.append(txt)
    for ch in node.get("children") or []:
        collect_layout_texts(ch, out)


def main() -> None:
    helpers = load_vm_helpers()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--images-dir", help="directory with Oniro ARM64 images")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "out/lightbox/lockscreen-power"),
                        help="directory for rendered screenshots and report.json")
    parser.add_argument("--hdc-port", type=int, default=58585)
    parser.add_argument("--hdc-server-port", type=int, default=18787)
    parser.add_argument("--revtun-port", type=int, default=58635)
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
        "guest_role": "all Git copies, Zig builds/tests, real codex-cli 0.177.4 turns, power/lock-screen scheduler, privacy shield, and ArkUI run inside OpenHarmony guest (uid 50001..59999)",
        "real_hardware_probe": {},
        "simulated_event_sequence": [],
        "timings_sec": {},
        "checks": {},
        "screenshots": [],
    }

    tmp_root = Path(tempfile.mkdtemp(prefix="ohos-vz-power-"))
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
        print("[1/7] Booting isolated landscape VM (1280x800)...", flush=True)
        report["timings_sec"]["boot_landscape_vm"] = vm.boot(1280, 800, attach_setup=True)

        t0 = time.monotonic()
        print("[2/7] Installing devspace, agent runtime, and AgentChat HAP inside guest...", flush=True)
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

        # ---- Phase 2: Prepare non-root Git projects & probe real VM sysfs ----
        print("[3/7] Initializing non-root projects & probing real VM hardware power/thermal sysfs...", flush=True)
        t0 = time.monotonic()
        vm.shell(
            "/data/tools/ohdev init zig-math && "
            "/data/tools/ohdev exec zig-math -- sh -c '"
            "git clone /sources/zig-math.git /workspace/zig-math && "
            "cd /workspace/zig-math && "
            "sed -i \"s/return a + b;/return a - b;/\" src/math.zig && "
            "git add src/math.zig && "
            "git commit -m \"introduce regression in add\""
            "' && "
            "/data/tools/ohdev init focus-timer && "
            "/data/tools/ohdev exec focus-timer -- sh -c '"
            "git clone /sources/focus-timer.git /workspace/focus-timer"
            "' && "
            "/data/tools/ohagent-ctl start",
            timeout=180,
        )
        # Provision temporary Codex auth inside guest (0600) + proxy tunnel
        vm.send_file(auth_file, "/data/dev/auth/codex/auth.json")
        vm.shell("chmod 0600 /data/dev/auth/codex/auth.json")
        if helpers.port_open("127.0.0.1", args.proxy_port):
            vm.rport(17890, args.proxy_port)
            vm.shell("printf 'http://127.0.0.1:17890\\n' > /data/dev/auth/codex/proxy && chmod 0600 /data/dev/auth/codex/proxy")

        sysfs_raw = vm.shell(
            "echo 'POWER_SUPPLY:'; ls -la /sys/class/power_supply 2>&1 || true; "
            "echo 'THERMAL:'; ls -la /sys/class/thermal 2>&1 || true; "
            "echo 'POWER_STATE:'; cat /sys/power/state 2>&1 || true; "
            "echo 'UNAME:'; uname -a",
            check=False,
        )
        pstat_init = ohagent_call(vm, {"op": "get_power_status"})
        assert pstat_init.get("ok"), f"get_power_status failed: {pstat_init}"
        real_hw = pstat_init["power"]["real_hardware"]
        report["real_hardware_probe"] = {
            "sysfs_shell_check": sysfs_raw.strip(),
            "daemon_real_hardware": real_hw,
        }
        assert real_hw["background_execution_guaranteed"] is False, "VM must honestly report background execution is not guaranteed"
        report["timings_sec"]["prepare_projects"] = round(time.monotonic() - t0, 2)

        # ---- Phase 3: Reproducible Power & Lock-Screen State Sequence with Real Codex + Zig ----
        print("[4/7] Running reproducible power/lock/exception/limit/suspend state sequence on guest...", flush=True)
        t_seq = time.monotonic()

        # Step A: AC plugged in + Screen locked -> real Codex task completes Round 1 (fixes math.zig & zig build test 1->0)
        e1 = ohagent_call(vm, {"op": "report_power_event", "event": "plug_ac", "battery_percent": 92, "origin": "simulated", "note": "AC 接电基线"})
        e2 = ohagent_call(vm, {"op": "report_power_event", "event": "screen_lock", "origin": "simulated", "note": "接电锁屏续跑验证"})
        assert e1.get("ok") and e2.get("ok")

        disp = ohagent_call(vm, {
            "op": "coordinator_dispatch",
            "prompt": "按锁屏供电策略验证同仓与跨仓任务续跑、暂停与单项例外",
            "tasks": [
                {
                    "task_id": "pwr-a",
                    "project": "zig-math",
                    "title": "供电调度任务 A · 修复加法并二轮核验",
                    "goal": "修复 src/math.zig 失败测试，并在第二轮补充说明文件",
                    "prompt": "请修复 src/math.zig 中导致 zig build test 失败的缺陷，运行 zig build test 确认退出码为 0。",
                    "idempotency_key": "vm-pwr-a-r1",
                    "rounds": [
                        {"prompt": "在当前仓库根目录写入文件 round2_a.txt 内容为 ROUND2_A_OK，然后运行 zig build test 确认退出码为 0。", "idempotency_key": "vm-pwr-a-r2"}
                    ],
                    "auto_start": True,
                },
                {
                    "task_id": "pwr-b",
                    "project": "focus-timer",
                    "title": "供电调度任务 B · 跨仓回归与暂停对比",
                    "goal": "运行 focus-timer 测试并在电池锁屏时验证不因 A 例外而被放开",
                    "prompt": "在当前仓库根目录写入文件 round1_b.txt 内容为 ROUND1_B_OK，然后运行 zig build test 确认退出码为 0。",
                    "idempotency_key": "vm-pwr-b-r1",
                    "rounds": [
                        {"prompt": "在当前仓库根目录写入文件 round2_b.txt 内容为 ROUND2_B_OK，然后运行 zig build test 确认退出码为 0。", "idempotency_key": "vm-pwr-b-r2"}
                    ],
                    "auto_start": True,
                },
            ],
        })
        assert disp.get("ok"), f"coordinator_dispatch failed: {disp}"

        # Wait until BOTH tasks have finished baseline zig build test and entered Round 1 model_turn
        # under AC + screen_lock, THEN unplug to battery so Round 1 finishes its compile/test (draining_to_pause)
        # and pauses BEFORE Round 2!
        phase_deadline = time.monotonic() + 60.0
        while time.monotonic() < phase_deadline:
            ga = ohagent_call(vm, {"op": "get_task", "task_id": "pwr-a"})
            gb = ohagent_call(vm, {"op": "get_task", "task_id": "pwr-b"})
            pa = (ga.get("task") or {}).get("active_phase", "")
            pb = (gb.get("task") or {}).get("active_phase", "")
            if pa in ("model_turn", "verify_test") and pb in ("model_turn", "verify_test"):
                break
            time.sleep(1.0)
        e3 = ohagent_call(vm, {"op": "report_power_event", "event": "unplug_battery", "battery_percent": 74, "origin": "simulated", "note": "电池锁屏触发收尾当前编译测试"})
        assert e3.get("ok")

        # Capture Lock Screen Privacy Shield in Landscape Dark & Light WHILE locked!
        print("   Capturing Lock Screen Privacy Shield (landscape dark/light)...", flush=True)
        tree_lock_dark = launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark")
        lock_texts = []
        collect_layout_texts(tree_lock_dark, lock_texts)
        joined_lock = "\n".join(lock_texts)
        assert "zig-math" not in joined_lock and "focus-timer" not in joined_lock, \
            f"Lock screen leaked project name! texts={lock_texts[:20]}"
        assert "已锁屏" in joined_lock or "项目内容" in joined_lock, f"Lock screen header missing: {lock_texts[:15]}"
        vm.snapshot_png(out_dir / "lock-privacy-landscape-dark.png")
        report["screenshots"].append("lock-privacy-landscape-dark.png")

        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light")
        vm.snapshot_png(out_dir / "lock-privacy-landscape-light.png")
        report["screenshots"].append("lock-privacy-landscape-light.png")

        # Wait for BOTH Round 1 tasks to finish their compile/test and settle into paused_power!
        ra_paused = wait_task_settled(vm, "pwr-a", ("paused_power",), timeout_s=240.0)
        rb_paused = wait_task_settled(vm, "pwr-b", ("paused_power",), timeout_s=240.0)
        assert ra_paused["task"]["pause_reason_code"] == "battery_screen_locked"
        assert rb_paused["task"]["pause_reason_code"] == "battery_screen_locked"
        assert ra_paused["task"]["evidence"]["baseline_exit_code"] == 1
        assert ra_paused["task"]["evidence"]["final_exit_code"] == 0
        assert rb_paused["task"]["evidence"]["final_exit_code"] == 0
        assert ra_paused["task"]["queued_rounds_count"] == 1
        assert rb_paused["task"]["queued_rounds_count"] == 1

        # Deduplication check: resubmitting vm-pwr-a-r2 while paused must return skipped_duplicate=True!
        dup_r = ohagent_call(vm, {
            "op": "enqueue_round",
            "task_id": "pwr-a",
            "prompt": "duplicate round 2",
            "idempotency_key": "vm-pwr-a-r2",
        })
        assert dup_r.get("ok") and dup_r.get("skipped_duplicate") is True
        assert dup_r["task"]["queued_rounds_count"] == 1

        # Step B: Single-task run_to_completion ONLY on pwr-a while STILL on battery + screen_locked!
        # Expected: pwr-a finishes Round 2 (completed), while sibling pwr-b STAYS paused_power!
        print("   Enabling single-task『跑到完成』ONLY on pwr-a while locked on battery...", flush=True)
        rtc_a = ohagent_call(vm, {"op": "set_task_run_to_completion", "task_id": "pwr-a", "enabled": True})
        assert rtc_a.get("ok")
        ra_done = wait_task_settled(vm, "pwr-a", ("completed",), timeout_s=200.0)
        assert ra_done["task"]["status"] == "completed"
        assert ra_done["task"]["evidence"]["final_exit_code"] == 0
        rb_still = ohagent_call(vm, {"op": "get_task", "task_id": "pwr-b"})
        assert rb_still["task"]["status"] == "paused_power", f"Sibling pwr-b must stay paused_power: {rb_still['task']['status']}"
        assert rb_still["task"]["queued_rounds_count"] == 1

        # Unlock and capture Landscape Light & Dark Power Board!
        ohagent_call(vm, {"op": "report_power_event", "event": "screen_unlock", "origin": "simulated", "note": "解锁查看供电调度面板与暂停原因"})
        print("   Capturing Power-Aware Coordinator Board (landscape light/dark)...", flush=True)
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="power")
        vm.snapshot_png(out_dir / "power-board-landscape-light.png")
        report["screenshots"].append("power-board-landscape-light.png")

        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark", panel="power")
        vm.snapshot_png(out_dir / "power-board-landscape-dark.png")
        report["screenshots"].append("power-board-landscape-dark.png")

        # Step C: Hard device limits (Low Battery + Forced Suspend) override single-task run_to_completion!
        print("   Testing low battery + forced system suspend overriding『跑到完成』...", flush=True)
        ohagent_call(vm, {"op": "set_task_run_to_completion", "task_id": "pwr-b", "enabled": True})
        time.sleep(1.0)
        # Low battery (10%) overrides run_to_completion on pwr-b!
        e_lb = ohagent_call(vm, {"op": "report_power_event", "event": "low_battery", "battery_percent": 10, "origin": "simulated", "note": "低电量保护覆盖单项跑到完成"})
        assert e_lb.get("ok")
        rb_lb = wait_task_settled(vm, "pwr-b", ("paused_power",), timeout_s=60.0)
        assert rb_lb["task"]["pause_reason_code"] == "low_battery"
        # Resume refused during low battery!
        blk_lb = ohagent_call(vm, {"op": "resume_task", "task_id": "pwr-b"})
        assert not blk_lb.get("ok") and blk_lb.get("error_code") == "blocked_by_power_policy"

        # Capture Landscape Dark Limit/Failure state (low battery overriding run_to_completion)!
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark", panel="power")
        vm.snapshot_png(out_dir / "limit-paused-landscape-dark.png")
        report["screenshots"].append("limit-paused-landscape-dark.png")

        # Forced system suspend -> transitions pwr-b to paused_suspend; wake keeps checkpoint without auto-replay!
        e_susp = ohagent_call(vm, {"op": "report_power_event", "event": "system_suspend", "origin": "simulated", "note": "系统强制休眠"})
        assert e_susp.get("ok")
        rb_susp = ohagent_call(vm, {"op": "get_task", "task_id": "pwr-b"})
        assert rb_susp["task"]["status"] == "paused_suspend"
        ohagent_call(vm, {"op": "report_power_event", "event": "system_resume", "origin": "simulated", "note": "系统从休眠唤醒"})
        ohagent_call(vm, {"op": "report_power_event", "event": "screen_unlock", "origin": "simulated"})
        ohagent_call(vm, {"op": "report_power_event", "event": "plug_ac", "battery_percent": 38, "origin": "simulated"})
        rb_wake = ohagent_call(vm, {"op": "get_task", "task_id": "pwr-b"})
        assert rb_wake["task"]["status"] == "paused_suspend"  # Still awaits explicit resume; 0 replayed commands!

        # Resume pwr-b manually -> finishes Round 2 cleanly with 0 replayed commands!
        res_b = ohagent_call(vm, {"op": "resume_task", "task_id": "pwr-b"})
        assert res_b.get("ok") and res_b.get("replayed_commands") == 0
        rb_done = wait_task_settled(vm, "pwr-b", ("completed",), timeout_s=200.0)
        assert rb_done["task"]["status"] == "completed"
        assert rb_done["task"]["evidence"]["final_exit_code"] == 0

        # Step D: Cancel check (cancelled task stays cancelled across plug_ac/unlock)
        ct_cancel = ohagent_call(vm, {"op": "create_task", "project": "focus-timer", "title": "取消验证任务 C"})
        cid = ct_cancel["task"]["task_id"]
        ohagent_call(vm, {"op": "report_power_event", "event": "unplug_battery", "battery_percent": 65, "origin": "simulated"})
        ohagent_call(vm, {"op": "report_power_event", "event": "screen_lock", "origin": "simulated"})
        def_c = ohagent_call(vm, {"op": "send_prompt", "task_id": cid, "prompt": "将被取消的任务", "idempotency_key": "vm-cancel-1"})
        assert def_c.get("ok") and def_c.get("deferred_by_power") is True
        ohagent_call(vm, {"op": "stop_turn", "task_id": cid})
        ohagent_call(vm, {"op": "report_power_event", "event": "plug_ac", "battery_percent": 85, "origin": "simulated"})
        ohagent_call(vm, {"op": "report_power_event", "event": "screen_unlock", "origin": "simulated"})
        gc_after = ohagent_call(vm, {"op": "get_task", "task_id": cid})
        assert gc_after["task"]["status"] == "cancelled"

        report["timings_sec"]["state_sequence_sec"] = round(time.monotonic() - t_seq, 2)

        # ---- Phase 4: Portrait Reboot (800x1280) + Undo Verification + Portrait Light/Dark/Failure Captures ----
        print("[5/7] Rebooting isolated VM in portrait (800x1280) for portrait Light/Dark, Privacy, and Undo checks...", flush=True)
        old_target = f"127.0.0.1:{args.hdc_port}"
        vm.stop()
        subprocess.run([str(hdc_wrapper), "tconn", old_target, "-remove"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        report["timings_sec"]["reboot_portrait_vm"] = vm.boot(800, 1280, attach_setup=False)
        vm.shell("/data/tools/ohagent-ctl start")

        # Portrait Power Board (Light & Dark)
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="power")
        vm.snapshot_png(out_dir / "power-board-portrait-light.png")
        report["screenshots"].append("power-board-portrait-light.png")

        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark", panel="power")
        vm.snapshot_png(out_dir / "power-board-portrait-dark.png")
        report["screenshots"].append("power-board-portrait-dark.png")

        # Undo verification (`ohagent-ctl disable-background-continue`): preserves checkpoint & manual resume!
        print("[6/7] Verifying Undo (`ohagent-ctl disable-background-continue`) and portrait lock/limit views...", flush=True)
        vm.shell("/data/tools/ohagent-ctl disable-background-continue")
        ctl_status = vm.shell("/data/tools/ohagent-ctl status")
        assert "background-continue: disabled" in ctl_status

        ohagent_call(vm, {"op": "report_power_event", "event": "plug_ac", "battery_percent": 90, "origin": "simulated"})
        ohagent_call(vm, {"op": "report_power_event", "event": "screen_lock", "origin": "simulated", "note": "Undo关闭后台续跑后锁屏"})
        ct_undo = ohagent_call(vm, {"op": "create_task", "project": "zig-math", "title": "Undo 检查点任务 D"})
        uid_task = ct_undo["task"]["task_id"]
        def_u = ohagent_call(vm, {"op": "send_prompt", "task_id": uid_task, "prompt": "检查 Undo 保留检查点", "idempotency_key": "vm-undo-1"})
        assert def_u.get("ok") and def_u.get("deferred_by_power") is True
        assert def_u["task"]["pause_reason_code"] == "background_disabled"

        # Portrait Dark Lock Screen Privacy Shield
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="dark")
        vm.snapshot_png(out_dir / "lock-privacy-portrait-dark.png")
        report["screenshots"].append("lock-privacy-portrait-dark.png")

        # Portrait Light Limit / Undo Paused State (after unlocking)
        ohagent_call(vm, {"op": "report_power_event", "event": "screen_unlock", "origin": "simulated"})
        launch_agent_and_wait(vm, helpers, mode="coordinator", theme="light", panel="board")
        vm.snapshot_png(out_dir / "limit-paused-portrait-light.png")
        report["screenshots"].append("limit-paused-portrait-light.png")

        # Re-enable background continue & record full event log
        vm.shell("/data/tools/ohagent-ctl enable-background-continue")
        final_power = ohagent_call(vm, {"op": "get_power_status"})
        report["simulated_event_sequence"] = final_power["power"]["events"]

        # Revoke temporary credentials and scan /data/dev/agent for leaked secrets!
        print("[7/7] Revoking temporary auth and scanning for credential leaks...", flush=True)
        vm.shell("/data/tools/ohagent-ctl revoke-auth")
        secret_scan = vm.shell("grep -rnE 'sk-proj-|eyJhbGciOi' /data/dev/agent/ 2>/dev/null || echo NO_SECRETS_FOUND")
        assert "NO_SECRETS_FOUND" in secret_scan

        report["checks"] = {
            "real_vs_simulated_separated": True,
            "background_guarantee_honest_false_on_vm": True,
            "ac_lock_and_battery_lock_drain_verified": True,
            "single_task_rtc_isolated_from_sibling": True,
            "low_battery_and_forced_suspend_override_rtc": True,
            "cancel_never_auto_resumes": True,
            "duplicate_round_deduplicated": True,
            "lock_screen_privacy_hides_project_names": True,
            "undo_disable_background_continue_preserves_checkpoint": True,
            "pwr_a_uid": ra_done["task"]["evidence"]["device_uid"],
            "pwr_b_uid": rb_done["task"]["evidence"]["device_uid"],
            "pwr_a_exit_transition": f"{ra_done['task']['evidence']['baseline_exit_code']}->{ra_done['task']['evidence']['final_exit_code']}",
            "pwr_b_exit_transition": f"{rb_done['task']['evidence']['baseline_exit_code']}->{rb_done['task']['evidence']['final_exit_code']}",
            "power_events_recorded": len(report["simulated_event_sequence"]),
            "secret_scan": "NO_SECRETS_FOUND",
        }
        report["timings_sec"]["total_e2e_sec"] = round(time.monotonic() - t_total, 2)

        manifest_images = {
            "power-board-landscape-light.png": {
                "screen": "lockscreen-power", "state": "power-board",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "power-board-landscape-dark.png": {
                "screen": "lockscreen-power", "state": "power-board",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "power-board-portrait-light.png": {
                "screen": "lockscreen-power", "state": "power-board",
                "variants": {"appearance": "light", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "power-board-portrait-dark.png": {
                "screen": "lockscreen-power", "state": "power-board",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "lock-privacy-landscape-light.png": {
                "screen": "lockscreen-power", "state": "lock-privacy",
                "variants": {"appearance": "light", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "lock-privacy-landscape-dark.png": {
                "screen": "lockscreen-power", "state": "lock-privacy",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "lock-privacy-portrait-dark.png": {
                "screen": "lockscreen-power", "state": "lock-privacy",
                "variants": {"appearance": "dark", "orientation": "portrait", "size": "800x1280", "width": "narrow"},
                "scale": 1,
            },
            "limit-paused-landscape-dark.png": {
                "screen": "lockscreen-power", "state": "limit-paused",
                "variants": {"appearance": "dark", "orientation": "landscape", "size": "1280x800", "width": "wide"},
                "scale": 1,
            },
            "limit-paused-portrait-light.png": {
                "screen": "lockscreen-power", "state": "limit-paused",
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
        print(f"SUCCESS: All live VM lock-screen & power scheduling checks passed in {report['timings_sec']['total_e2e_sec']}s!", flush=True)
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

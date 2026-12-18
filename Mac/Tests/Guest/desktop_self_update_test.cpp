#include "../../Guest/agent/agent_service.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace ohagent;

namespace {

void write_file(const fs::path& p, const std::string& content, mode_t mode = 0644) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out << content;
    out.close();
    ::chmod(p.c_str(), mode);
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void run_cmd_ok(const std::string& cmd) {
    int rc = std::system(cmd.c_str());
    assert(rc == 0);
}

class StubDesktopEngine : public EngineAdapter {
public:
    bool apply_edit = true;
    bool break_test = false;

    std::string engine_name() const override { return "stub-codex"; }

    AuthStatus check_auth(const std::string&, bool) const override {
        AuthStatus s;
        s.configured = true;
        s.method = "api_key";
        s.summary = "stub";
        return s;
    }

    EngineTurnResult run_turn(const EngineTurnRequest& req,
                              std::atomic<pid_t>&,
                              std::atomic<bool>&,
                              const std::function<void(const EngineEvent&)>& on_event) const override {
        EngineTurnResult res;
        res.ok = true;
        res.exit_code = 0;
        if (apply_edit) {
            fs::path target = fs::path(req.workspace_host_path) / req.repo_subdir /
                              "entry/src/main/ets/DesktopTaskSort.ets";
            if (break_test) {
                write_file(target,
                           "export const CONFIRM_SORT_ENTRY_ENABLED = true;\n"
                           "export function sortTasksForDesktop(tasks) { return []; }\n");
            } else {
                write_file(target,
                           "export const DESKTOP_RELEASE_TAG = 'cand-v1.0.1';\n"
                           "export const CONFIRM_SORT_ENTRY_ENABLED = true;\n"
                           "export function sortTasksForDesktop(tasks, mode) {\n"
                           "  const c = tasks.slice();\n"
                           "  if (mode !== 'confirm_first') return c;\n"
                           "  return c.sort((a, b) => (b.needs_human ? 1 : 0) - (a.needs_human ? 1 : 0));\n"
                           "}\n");
            }
        }
        EngineEvent ev;
        ev.type = "message";
        ev.text = "已为开发桌面添加按需确认排序任务入口并通过回归测试";
        if (on_event) on_event(ev);
        res.assistant_text = ev.text;
        return res;
    }
};

void init_fake_desktop_repo(const fs::path& repo) {
    fs::create_directories(repo / "entry/src/main/ets");
    fs::create_directories(repo / "tests");
    write_file(repo / "entry/src/main/ets/DesktopTaskSort.ets",
               "export const DESKTOP_RELEASE_TAG = 'stable-v1.0.0';\n"
               "export const CONFIRM_SORT_ENTRY_ENABLED = false;\n"
               "export function sortTasksForDesktop(tasks, mode) {\n"
               "  return tasks.slice();\n"
               "}\n");
    write_file(repo / "tests/desktop_model.test.mjs",
               "import assert from 'node:assert/strict';\n"
               "import test from 'node:test';\n"
               "import fs from 'node:fs';\n"
               "import path from 'node:path';\n"
               "import { fileURLToPath } from 'node:url';\n"
               "const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');\n"
               "const src = fs.readFileSync(path.join(root, 'entry/src/main/ets/DesktopTaskSort.ets'), 'utf8');\n"
               "const tmp = path.join(root, '.tmp-sort.mts');\n"
               "fs.writeFileSync(tmp, src);\n"
               "const m = await import('file://' + tmp);\n"
               "fs.rmSync(tmp, { force: true });\n"
               "test('sort works', () => {\n"
               "  const items = [\n"
               "    { task_id: 'a', needs_human: false },\n"
               "    { task_id: 'b', needs_human: true },\n"
               "  ];\n"
               "  const out = m.sortTasksForDesktop(items, 'confirm_first');\n"
               "  assert.equal(out.length, 2);\n"
               "  if (m.CONFIRM_SORT_ENTRY_ENABLED) {\n"
               "    assert.deepEqual(out.map(x => x.task_id), ['b', 'a']);\n"
               "  }\n"
               "});\n");
    run_cmd_ok("git -C '" + repo.string() + "' init -q -b main && "
               "git -C '" + repo.string() + "' config user.name test && "
               "git -C '" + repo.string() + "' config user.email test@local && "
               "git -C '" + repo.string() + "' add . && "
               "git -C '" + repo.string() + "' commit -q -m init");
}

void write_fake_ohdesktop(const fs::path& script_path, const fs::path& flag_dir) {
    std::ostringstream ss;
    ss << "#!/bin/sh\n"
       << "set -eu\n"
       << "FLAG_DIR='" << flag_dir.string() << "'\n"
       << "cmd=\"${1:-status}\"\n"
       << "shift || true\n"
       << "case \"$cmd\" in\n"
       << "  prove-recovery)\n"
       << "    if [ -f \"$FLAG_DIR/unproved\" ]; then\n"
       << "      echo 'proved=0'\n"
       << "      echo 'stable_ok=0'\n"
       << "      echo 'rescue_ok=0'\n"
       << "      exit 1\n"
       << "    fi\n"
       << "    echo 'proved=1'\n"
       << "    echo 'stable_ok=1'\n"
       << "    echo 'stable_bundle=com.sunfmin.agent'\n"
       << "    echo 'stable_version=1.0.0'\n"
       << "    echo 'rescue_ok=1'\n"
       << "    echo 'rescue_entry=com.sunfmin.desktop'\n"
       << "    echo 'cli_ok=1'\n"
       << "    echo 'snapshot_ok=1'\n"
       << "    echo 'recovery_command=/data/tools/ohdesktop recover'\n"
       << "    exit 0\n"
       << "    ;;\n"
       << "  build-and-try)\n"
       << "    if [ -f \"$FLAG_DIR/fail_build\" ]; then\n"
       << "      echo 'simulated candidate build failure' >&2\n"
       << "      exit 1\n"
       << "    fi\n"
       << "    echo 'release_id=rel-0001-aabbccddeeff'\n"
       << "    echo 'bundle=com.sunfmin.agent.candidate'\n"
       << "    echo 'version_name=1.0.1'\n"
       << "    echo 'hap_sha256=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef'\n"
       << "    exit 0\n"
       << "    ;;\n"
       << "  recover|rollback)\n"
       << "    echo 'recovered=1'\n"
       << "    echo 'to_bundle=com.sunfmin.agent'\n"
       << "    echo 'to_version=1.0.0'\n"
       << "    exit 0\n"
       << "    ;;\n"
       << "  disable-candidate|enable-candidate)\n"
       << "    exit 0\n"
       << "    ;;\n"
       << "esac\n";
    write_file(script_path, ss.str(), 0755);
}

}  // namespace

int main() {
    fs::path tmp = fs::temp_directory_path() / ("ohos-dsu-test-" + std::to_string(::getpid()));
    fs::remove_all(tmp);
    fs::path dev_root = tmp / "dev";
    fs::path state_dir = dev_root / "agent";
    fs::path auth_dir = dev_root / "auth/codex";
    fs::path flag_dir = tmp / "flags";
    fs::path ohdesktop_bin = tmp / "ohdesktop-fake";
    fs::create_directories(state_dir);
    fs::create_directories(auth_dir);
    fs::create_directories(flag_dir);
    write_file(auth_dir / "auth.json", "{\"tokens\":{\"access_token\":\"sk-test-keep\"}}\n", 0600);

    // Create an ordinary project alongside dev-desktop to verify projects are never lost.
    fs::path user_proj = dev_root / "projects/focus-timer/workspace/focus-timer";
    write_file(user_proj / "marker.txt", "precious-user-project\n");

    fs::path desktop_repo = dev_root / "projects/dev-desktop/workspace/dev-desktop";
    init_fake_desktop_repo(desktop_repo);
    write_fake_ohdesktop(ohdesktop_bin, flag_dir);

    // 1. Control mapping must resolve identically across landscape (1280x800) and portrait (800x1280).
    auto land_ctrl = DesktopSelfUpdateManager::map_selection(100, 420, 600, 120, 1280, 800);
    auto port_ctrl = DesktopSelfUpdateManager::map_selection(80, 680, 400, 160, 800, 1280);
    assert(land_ctrl.id == "coord_task_header");
    assert(port_ctrl.id == "coord_task_header");
    assert(land_ctrl.source_file == "entry/src/main/ets/DesktopTaskSort.ets");

    ServiceConfig cfg;
    cfg.dev_root = dev_root.string();
    cfg.state_dir = state_dir.string();
    cfg.auth_dir = auth_dir.string();
    cfg.ohdesktop_bin = ohdesktop_bin.string();
    cfg.direct_exec = true;

    // 2. Draft prepare + cancel must not touch active desktop.
    {
        auto eng = std::make_unique<StubDesktopEngine>();
        AgentService svc(cfg, std::move(eng));

        Json prep = Json::object();
        prep["op"] = "desktop_self_update_prepare";
        prep["prompt"] = "给我一个按需确认排序的任务入口";
        prep["has_selection"] = true;
        prep["x"] = 120;
        prep["y"] = 430;
        prep["w"] = 500;
        prep["h"] = 120;
        prep["viewport_width"] = 1280;
        prep["viewport_height"] = 800;
        Json r1 = svc.handle_request(prep);
        assert(r1.get_bool("ok"));
        std::string pid = r1["proposal"].get_string("proposal_id");
        assert(!pid.empty());
        assert(r1["proposal"]["proof"].get_bool("proved"));

        Json cancel = Json::object();
        cancel["op"] = "desktop_self_update_cancel";
        cancel["proposal_id"] = pid;
        Json r2 = svc.handle_request(cancel);
        assert(r2.get_bool("ok"));
        assert(r2["desktop_self_update"]["proposal"].get_string("status") == "cancelled");
        assert(r2["desktop_self_update"].get_string("active_channel") == "stable");
    }

    // 3. Regression test failure must block authorization and keep stable desktop untouched.
    {
        auto eng = std::make_unique<StubDesktopEngine>();
        eng->break_test = true;
        AgentService svc(cfg, std::move(eng));

        Json gen = Json::object();
        gen["op"] = "desktop_self_update_generate";
        gen["prompt"] = "给我一个按需确认排序的任务入口";
        Json r = svc.handle_request(gen);
        assert(r.get_bool("ok"));
        assert(r.get_int("test_exit_code") != 0);
        assert(r["proposal"].get_string("status") == "test_failed");
        assert(r["proposal"].get_string("auth_status") == "none");
        assert(r["desktop_self_update"].get_string("active_channel") == "stable");
    }

    // Reset repo for clean passing edit.
    run_cmd_ok("git -C '" + desktop_repo.string() + "' checkout -- .");

    // 4. Passing edit + regression + separate authorization enforcement + build failure + trial/keep/reboot/undo.
    std::string auth_id, prop_id, diff_sha;
    {
        auto eng = std::make_unique<StubDesktopEngine>();
        AgentService svc(cfg, std::move(eng));

        Json prep = Json::object();
        prep["op"] = "desktop_self_update_prepare";
        prep["prompt"] = "给我一个按需确认排序的任务入口";
        prep["control_id"] = "coord_task_header";
        Json rp = svc.handle_request(prep);
        assert(rp.get_bool("ok"));
        prop_id = rp["proposal"].get_string("proposal_id");

        Json gen = Json::object();
        gen["op"] = "desktop_self_update_generate";
        gen["proposal_id"] = prop_id;
        gen["prompt"] = "给我一个按需确认排序的任务入口";
        Json rg = svc.handle_request(gen);
        assert(rg.get_bool("ok"));
        assert(rg.get_int("test_exit_code") == 0);
        assert(rg["proposal"].get_string("status") == "ready_for_auth");
        assert(rg["proposal"].get_bool("test_passed"));
        assert(rg["proposal"]["proof"].get_bool("proved"));
        assert(!rg["proposal"].get_string("diff_text").empty());
        auth_id = rg["proposal"].get_string("auth_request_id");
        diff_sha = rg["proposal"].get_string("diff_sha256");
        assert(!auth_id.empty());

        // Ordinary project policy CANNOT authorize desktop self-modification.
        Json a_proj = Json::object();
        a_proj["op"] = "desktop_self_update_authorize";
        a_proj["proposal_id"] = prop_id;
        a_proj["auth_request_id"] = auth_id;
        a_proj["action"] = "approve";
        a_proj["via_project_policy"] = true;
        a_proj["explicit_system_confirm"] = true;
        Json r_proj = svc.handle_request(a_proj);
        assert(!r_proj.get_bool("ok"));
        assert(r_proj.get_string("error_code") == "desktop_auth_denied");

        // Global recommended settings CANNOT authorize desktop self-modification.
        Json a_glob = Json::object();
        a_glob["op"] = "desktop_self_update_authorize";
        a_glob["proposal_id"] = prop_id;
        a_glob["auth_request_id"] = auth_id;
        a_glob["action"] = "approve";
        a_glob["via_global_recommended"] = true;
        a_glob["explicit_system_confirm"] = true;
        Json r_glob = svc.handle_request(a_glob);
        assert(!r_glob.get_bool("ok"));
        assert(r_glob.get_string("error_code") == "desktop_auth_denied");

        // Missing explicit_system_confirm CANNOT authorize.
        Json a_no = Json::object();
        a_no["op"] = "desktop_self_update_authorize";
        a_no["proposal_id"] = prop_id;
        a_no["auth_request_id"] = auth_id;
        a_no["action"] = "approve";
        a_no["explicit_system_confirm"] = false;
        Json r_no = svc.handle_request(a_no);
        assert(!r_no.get_bool("ok"));
        assert(r_no.get_string("error_code") == "desktop_auth_denied");

        // Mismatched diff fingerprint CANNOT authorize.
        Json a_sha = Json::object();
        a_sha["op"] = "desktop_self_update_authorize";
        a_sha["proposal_id"] = prop_id;
        a_sha["auth_request_id"] = auth_id;
        a_sha["action"] = "approve";
        a_sha["explicit_system_confirm"] = true;
        a_sha["diff_sha256"] = "0000000000000000";
        Json r_sha = svc.handle_request(a_sha);
        assert(!r_sha.get_bool("ok"));

        // Build failure must keep stable active and record recovery event.
        write_file(flag_dir / "fail_build", "1\n");
        Json a_bf = Json::object();
        a_bf["op"] = "desktop_self_update_authorize";
        a_bf["proposal_id"] = prop_id;
        a_bf["auth_request_id"] = auth_id;
        a_bf["action"] = "approve";
        a_bf["explicit_system_confirm"] = true;
        a_bf["diff_sha256"] = diff_sha;
        Json r_bf = svc.handle_request(a_bf);
        assert(!r_bf.get_bool("ok"));
        assert(r_bf.get_string("error_code") == "desktop_build_failed");
        assert(r_bf["desktop_self_update"].get_string("active_channel") == "stable");
        assert(r_bf["desktop_self_update"]["last_recovery"].get_string("reason") == "build_failed");
        fs::remove(flag_dir / "fail_build");

        // Unproved recoverability must refuse authorization.
        write_file(flag_dir / "unproved", "1\n");
        Json gen2 = Json::object();
        gen2["op"] = "desktop_self_update_generate";
        gen2["proposal_id"] = prop_id;
        gen2["skip_model"] = true;
        Json rg2 = svc.handle_request(gen2);
        assert(rg2.get_bool("ok"));
        assert(!rg2["proposal"]["proof"].get_bool("proved"));
        std::string auth2 = rg2["proposal"].get_string("auth_request_id");
        Json a_unp = Json::object();
        a_unp["op"] = "desktop_self_update_authorize";
        a_unp["proposal_id"] = prop_id;
        a_unp["auth_request_id"] = auth2;
        a_unp["action"] = "approve";
        a_unp["explicit_system_confirm"] = true;
        Json r_unp = svc.handle_request(a_unp);
        assert(!r_unp.get_bool("ok"));
        assert(r_unp.get_string("error_code") == "desktop_auth_denied");
        fs::remove(flag_dir / "unproved");

        // Re-generate with recoverability proved, then explicitly authorize!
        Json gen3 = Json::object();
        gen3["op"] = "desktop_self_update_generate";
        gen3["proposal_id"] = prop_id;
        gen3["skip_model"] = true;
        Json rg3 = svc.handle_request(gen3);
        assert(rg3.get_bool("ok"));
        assert(rg3["proposal"]["proof"].get_bool("proved"));
        std::string auth3 = rg3["proposal"].get_string("auth_request_id");
        std::string sha3 = rg3["proposal"].get_string("diff_sha256");

        Json a_ok = Json::object();
        a_ok["op"] = "desktop_self_update_authorize";
        a_ok["proposal_id"] = prop_id;
        a_ok["auth_request_id"] = auth3;
        a_ok["action"] = "approve";
        a_ok["explicit_system_confirm"] = true;
        a_ok["diff_sha256"] = sha3;
        a_ok["startup_timeout_ms"] = 5000;
        a_ok["hang_timeout_ms"] = 5000;
        Json r_ok = svc.handle_request(a_ok);
        assert(r_ok.get_bool("ok"));
        assert(r_ok["desktop_self_update"].get_string("active_channel") == "candidate");
        assert(r_ok["desktop_self_update"].get_string("active_bundle") == "com.sunfmin.agent.candidate");
        assert(r_ok["desktop_self_update"].get_bool("trial_pending"));

        // Keep MUST fail before candidate first-frame heartbeat.
        Json keep_early = Json::object();
        keep_early["op"] = "desktop_self_update_keep";
        assert(!svc.handle_request(keep_early).get_bool("ok"));

        // Send candidate heartbeat, then Keep succeeds!
        Json hb = Json::object();
        hb["op"] = "desktop_self_update_heartbeat";
        hb["bundle"] = "com.sunfmin.agent.candidate";
        hb["release_id"] = "rel-0001-aabbccddeeff";
        Json r_hb = svc.handle_request(hb);
        assert(r_hb.get_bool("ok"));
        assert(r_hb.get_bool("accepted"));

        Json r_keep = svc.handle_request(keep_early);
        assert(r_keep.get_bool("ok"));
        assert(!r_keep["desktop_self_update"].get_bool("trial_pending"));
        assert(r_keep["desktop_self_update"].get_string("kept_release") == "rel-0001-aabbccddeeff");
    }

    // 5. Simulate reboot: new AgentService instance must remember kept candidate choice!
    {
        AgentService svc(cfg, std::make_unique<StubDesktopEngine>());
        Json req_st = Json::object();
        req_st["op"] = "desktop_self_update_status";
        Json st = svc.handle_request(req_st);
        assert(st.get_bool("ok"));
        assert(st["desktop_self_update"].get_string("active_channel") == "candidate");
        assert(st["desktop_self_update"].get_string("kept_release") == "rel-0001-aabbccddeeff");

        // Manual Undo switches back to stable while preserving project edits & accounts!
        Json req_rb = Json::object();
        req_rb["op"] = "desktop_self_update_rollback";
        Json rb = svc.handle_request(req_rb);
        assert(rb.get_bool("ok"));
        assert(rb["desktop_self_update"].get_string("active_channel") == "stable");
        assert(rb["desktop_self_update"].get_string("active_bundle") == "com.sunfmin.agent");
        assert(rb["recovery"].get_string("reason") == "manual_undo");
    }

    // Verify reboot after Undo stays on stable, and dev-desktop edits & user projects/auth remain intact!
    {
        AgentService svc(cfg, std::make_unique<StubDesktopEngine>());
        Json req_st = Json::object();
        req_st["op"] = "desktop_self_update_status";
        Json st = svc.handle_request(req_st);
        assert(st["desktop_self_update"].get_string("active_channel") == "stable");
        assert(read_file(desktop_repo / "entry/src/main/ets/DesktopTaskSort.ets").find("CONFIRM_SORT_ENTRY_ENABLED = true") != std::string::npos);
        assert(read_file(user_proj / "marker.txt") == "precious-user-project\n");
        assert(fs::exists(auth_dir / "auth.json"));
    }

    // 6. Auto-recovery simulations WITHOUT entering bad desktop: launch_crash, update_interrupted, unresponsive.
    {
        AgentService svc(cfg, std::make_unique<StubDesktopEngine>());

        auto start_trial = [&]() {
            Json gen = Json::object();
            gen["op"] = "desktop_self_update_generate";
            gen["skip_model"] = true;
            Json rg = svc.handle_request(gen);
            assert(rg.get_bool("ok"));
            Json au = Json::object();
            au["op"] = "desktop_self_update_authorize";
            au["proposal_id"] = rg["proposal"].get_string("proposal_id");
            au["auth_request_id"] = rg["proposal"].get_string("auth_request_id");
            au["action"] = "approve";
            au["explicit_system_confirm"] = true;
            au["diff_sha256"] = rg["proposal"].get_string("diff_sha256");
            au["startup_timeout_ms"] = 4000;
            au["hang_timeout_ms"] = 4000;
            Json ra = svc.handle_request(au);
            assert(ra.get_bool("ok"));
            return ra["desktop_self_update"].get_int("updated_at");
        };

        // 6a. Launch crash (candidate dead before first frame).
        int64_t t0 = start_trial();
        Json wd_crash = Json::object();
        wd_crash["op"] = "desktop_self_update_check_watchdog";
        wd_crash["now_ms"] = t0 + 2000;
        wd_crash["candidate_alive"] = false;
        Json r_crash = svc.handle_request(wd_crash);
        assert(r_crash.get_bool("ok"));
        assert(r_crash.get_bool("triggered"));
        assert(r_crash.get_string("trigger_reason") == "launch_crash");
        assert(r_crash["desktop_self_update"].get_string("active_channel") == "stable");
        assert(!r_crash["recovery"].get_bool("entered_bad_desktop"));
        assert(r_crash["recovery"].get_bool("projects_intact"));
        assert(r_crash["recovery"].get_bool("auth_intact"));

        // 6b. Update interrupted (dirty tx.state left on disk).
        int64_t t1 = start_trial();
        write_file(state_dir / "desktop-tx.state", "phase=installing\ncandidate_release=rel-0001-aabbccddeeff\n");
        Json wd_tx = Json::object();
        wd_tx["op"] = "desktop_self_update_check_watchdog";
        wd_tx["now_ms"] = t1 + 500;
        wd_tx["candidate_alive"] = true;
        Json r_tx = svc.handle_request(wd_tx);
        assert(r_tx.get_bool("triggered"));
        assert(r_tx.get_string("trigger_reason") == "update_interrupted");
        assert(r_tx["desktop_self_update"].get_string("active_channel") == "stable");
        assert(!fs::exists(state_dir / "desktop-tx.state"));

        // 6c. Unresponsive / hang (heartbeat stops past hang_timeout_ms).
        (void)start_trial();
        Json hb = Json::object();
        hb["op"] = "desktop_self_update_heartbeat";
        hb["bundle"] = "com.sunfmin.agent.candidate";
        hb["release_id"] = "rel-0001-aabbccddeeff";
        Json r_hb = svc.handle_request(hb);
        assert(r_hb.get_bool("accepted"));
        int64_t hb_ts = r_hb["desktop_self_update"].get_int("last_heartbeat_ms");
        Json wd_hang = Json::object();
        wd_hang["op"] = "desktop_self_update_check_watchdog";
        wd_hang["now_ms"] = hb_ts + 5000;
        wd_hang["candidate_alive"] = true;
        Json r_hang = svc.handle_request(wd_hang);
        assert(r_hang.get_bool("triggered"));
        assert(r_hang.get_string("trigger_reason") == "unresponsive");
        assert(r_hang["desktop_self_update"].get_string("active_channel") == "stable");
        assert(!r_hang["recovery"].get_bool("entered_bad_desktop"));

        // 6d. Candidate Undo switch disables candidate activation cleanly.
        Json req_dis = Json::object();
        req_dis["op"] = "desktop_self_update_set_candidate_enabled";
        req_dis["enabled"] = false;
        Json dis = svc.handle_request(req_dis);
        assert(dis.get_bool("ok"));
        assert(dis["desktop_self_update"].get_bool("candidate_disabled"));
        assert(fs::exists(state_dir / "desktop-candidate.disabled"));
    }

    fs::remove_all(tmp);
    std::cout << "desktop_self_update_test passed\n";
    return 0;
}

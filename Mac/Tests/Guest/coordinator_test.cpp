#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

#include "../../Guest/agent/agent_service.h"
#include "../../Guest/agent/coordinator.h"

namespace {

ohagent::Json jobj(std::initializer_list<std::pair<const char*, ohagent::Json>> kvs) {
    ohagent::Json j = ohagent::Json::object();
    for (const auto& kv : kvs) j[kv.first] = kv.second;
    return j;
}

ohagent::Json jarr(std::initializer_list<ohagent::Json> items) {
    ohagent::Json a = ohagent::Json::array();
    for (const auto& it : items) a.push_back(it);
    return a;
}

std::string read_text(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_text(const std::string& path, const std::string& content, mode_t mode = 0644) {
    std::ofstream out(path);
    assert(out.good());
    out << content;
    out.close();
    ::chmod(path.c_str(), mode);
}

int run_cmd(const std::string& cmd) {
    int rc = std::system(cmd.c_str());
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

// Deterministic parallel EngineAdapter that lets offline tests verify true
// simultaneous execution, independent cancellation, and zero command replay.
class ParallelTestEngine : public ohagent::EngineAdapter {
public:
    std::atomic<int> total_calls{0};
    std::atomic<int> active_calls{0};
    std::atomic<int> max_concurrent{0};
    std::atomic<bool> hold_slow_tasks{true};
    std::mutex mu;
    std::map<std::string, int> calls_per_task;

    std::string engine_name() const override { return "parallel-test"; }

    ohagent::AuthStatus check_auth(const std::string& auth_dir, bool) const override {
        ohagent::AuthStatus st;
        st.engine = "codex";
        st.version = "codex-cli 0.177.4";
        std::ifstream in(auth_dir + "/auth.json");
        if (in) {
            st.configured = true;
            st.method = "api_key";
            st.summary = "测试授权已就绪";
        } else {
            st.configured = false;
            st.method = "none";
            st.summary = "未配置测试授权";
        }
        return st;
    }

    ohagent::EngineTurnResult run_turn(
        const ohagent::EngineTurnRequest& req,
        std::atomic<pid_t>&,
        std::atomic<bool>& cancel_flag,
        const std::function<void(const ohagent::EngineEvent&)>& on_event) const override {
        auto* self = const_cast<ParallelTestEngine*>(this);
        self->total_calls.fetch_add(1);
        {
            std::lock_guard<std::mutex> lk(self->mu);
            self->calls_per_task[req.task_id] += 1;
        }
        int cur = self->active_calls.fetch_add(1) + 1;
        int prev_max = self->max_concurrent.load();
        while (cur > prev_max && !self->max_concurrent.compare_exchange_weak(prev_max, cur)) {}

        ohagent::EngineEvent th;
        th.type = "thread";
        th.thread_id = "019d-thread-" + req.task_id;
        th.title = "会话已建立";
        th.text = th.thread_id;
        if (on_event) on_event(th);

        ohagent::EngineTurnResult res;
        res.thread_id = th.thread_id;

        std::string work_dir = (req.repo_subdir.empty() || req.repo_subdir == ".")
                                   ? req.workspace_host_path
                                   : (req.workspace_host_path + "/" + req.repo_subdir);

        if (req.prompt.find("SLOW_HOLD") != std::string::npos) {
            for (int i = 0; i < 300; ++i) {
                if (cancel_flag.load() || !self->hold_slow_tasks.load()) break;
                ::usleep(20000);
            }
            if (cancel_flag.load()) {
                self->active_calls.fetch_sub(1);
                res.ok = false;
                res.cancelled = true;
                res.exit_code = 143;
                res.raw_error = "用户已单独停止该任务";
                return res;
            }
        } else {
            ::usleep(80000);
        }

        if (req.prompt.find("EDIT_SHARED_A") != std::string::npos) {
            write_text(work_dir + "/shared.txt", "VALUE=FROM_TASK_A\n");
            write_text(work_dir + "/calc.txt", "STATUS=FIXED\n");
        } else if (req.prompt.find("EDIT_SHARED_B") != std::string::npos) {
            write_text(work_dir + "/shared.txt", "VALUE=FROM_TASK_B\n");
            write_text(work_dir + "/calc.txt", "STATUS=FIXED\n");
        } else if (req.prompt.find("EDIT_CROSS_C") != std::string::npos) {
            write_text(work_dir + "/app.txt", "APP=FIXED_CROSS\n");
        } else if (req.prompt.find("FIX_CALC") != std::string::npos) {
            write_text(work_dir + "/calc.txt", "STATUS=FIXED\n");
        }

        ohagent::EngineEvent msg;
        msg.type = "message";
        msg.title = "Codex 回复";
        msg.text = "已完成任务 " + req.task_id + " 的本地修改";
        if (on_event) on_event(msg);

        self->active_calls.fetch_sub(1);
        res.ok = true;
        res.exit_code = 0;
        res.assistant_text = msg.text;
        return res;
    }
};

void init_git_repo(const std::string& dir, const std::string& main_file,
                   const std::string& main_content, const std::string& test_script) {
    ohagent::ensure_dir_recursive(dir, 0755);
    write_text(dir + "/" + main_file, main_content);
    write_text(dir + "/shared.txt", "VALUE=BASE\n");
    write_text(dir + "/NOTES.txt", "NOTE=BASE\n");
    write_text(dir + "/test.sh", test_script, 0755);
    assert(run_cmd("git -C '" + dir + "' init -b main >/dev/null 2>&1") == 0);
    assert(run_cmd("git -C '" + dir + "' config user.name Dev && git -C '" + dir +
                   "' config user.email dev@openharmony.local") == 0);
    assert(run_cmd("git -C '" + dir + "' add . && git -C '" + dir +
                   "' commit -m init >/dev/null 2>&1") == 0);
}

void test_unified_diff_and_validator() {
    std::string d = ohagent::UnifiedDiff::compute("a/f.txt", "line1\nold\nline3\n",
                                                  "b/f.txt", "line1\nnew\nline3\n");
    assert(d.find("--- a/f.txt") != std::string::npos);
    assert(d.find("+++ b/f.txt") != std::string::npos);
    assert(d.find("-old") != std::string::npos);
    assert(d.find("+new") != std::string::npos);
    assert(ohagent::UnifiedDiff::compute("a", "same\n", "b", "same\n").empty());
}

void test_coordinator_full_lifecycle(const std::string& guard_bin) {
    char tmpl[] = "/tmp/ohagent-coord-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    assert(tmpdir != nullptr);
    std::string root(tmpdir);

    std::string dev_root = root + "/dev";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";

    // Project 1: zig-math (same-repo target for 2 parallel tasks)
    std::string p1_dir = dev_root + "/projects/zig-math";
    std::string p1_ws = p1_dir + "/workspace";
    std::string p1_repo = p1_ws + "/zig-math";
    ohagent::ensure_dir_recursive(p1_dir + "/home", 0700);
    ohagent::ensure_dir_recursive(p1_dir + "/app/preview", 0755);
    write_text(p1_dir + "/meta", "name=zig-math\nuid=50001\ngid=50001\n");
    init_git_repo(
        p1_repo, "calc.txt", "STATUS=BROKEN\n",
        "#!/bin/sh\ngrep -q 'STATUS=FIXED' calc.txt || { echo 'FAIL calc'; exit 1; }\necho 'PASS calc'\n");

    // Pre-existing uncommitted user edits in primary workspace (MUST survive untouched!)
    write_text(p1_repo + "/USER_UNCOMMITTED.txt", "DO_NOT_OVERWRITE_USER_WORK\n");
    write_text(p1_repo + "/NOTES.txt", "NOTE=USER_UNCOMMITTED_DIRTY\n");
    write_text(p1_dir + "/app/preview/shot_a.png", "PNG_FAKE_BYTES");
    write_text(p1_dir + "/app/preview/shot_unselected.png", "PNG_UNSELECTED");

    // Project 2: focus-timer (cross-repo target for 3rd task)
    std::string p2_dir = dev_root + "/projects/focus-timer";
    std::string p2_ws = p2_dir + "/workspace";
    std::string p2_repo = p2_ws + "/focus-timer";
    ohagent::ensure_dir_recursive(p2_dir + "/home", 0700);
    ohagent::ensure_dir_recursive(p2_dir + "/app/preview", 0755);
    write_text(p2_dir + "/meta", "name=focus-timer\nuid=50002\ngid=50002\n");
    init_git_repo(
        p2_repo, "app.txt", "APP=BROKEN\n",
        "#!/bin/sh\ngrep -q 'APP=FIXED_CROSS' app.txt || { echo 'FAIL app'; exit 1; }\necho 'PASS app'\n");
    write_text(p2_dir + "/app/preview/cross_shot.png", "PNG_CROSS_BYTES");

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.ohdev_guard_bin = guard_bin;
    cfg.direct_exec = true;

    auto engine_ptr = std::make_unique<ParallelTestEngine>();
    ParallelTestEngine* engine = engine_ptr.get();
    ohagent::AgentService svc(cfg, std::move(engine_ptr));

    assert(svc.handle_request(jobj({
        {"op", "auth_set_api_key"},
        {"api_key", "sk-test-parallel-coordinator-key-12345"},
    })).get_bool("ok"));

    // 1. Dispatch 2 same-repo tasks + 1 cross-repo task simultaneously!
    auto dreq = jobj({
        {"op", "coordinator_dispatch"},
        {"prompt", "同时派发两项同仓任务和一项跨仓任务"},
        {"tasks", jarr({
            jobj({
                {"task_id", "task-same-a"},
                {"project", "zig-math"},
                {"title", "同仓任务 A (声音修复)"},
                {"goal", "在独立副本修复声音模块并保留原改动"},
                {"prompt", "SLOW_HOLD EDIT_SHARED_A"},
                {"auto_start", true},
            }),
            jobj({
                {"task_id", "task-same-b"},
                {"project", "zig-math"},
                {"title", "同仓任务 B (桌面体验)"},
                {"goal", "在独立副本修复桌面渲染测试"},
                {"prompt", "EDIT_SHARED_B"},
                {"auto_start", true},
            }),
            jobj({
                {"task_id", "task-cross-c"},
                {"project", "focus-timer"},
                {"title", "跨仓任务 C (计时器联动)"},
                {"goal", "在跨仓独立副本修复联动测试"},
                {"prompt", "EDIT_CROSS_C"},
                {"auto_start", true},
            }),
        })},
    });
    auto dresp = svc.handle_request(dreq);
    assert(dresp.get_bool("ok"));
    assert(dresp.get("dispatched_task_ids")->as_array().size() == 3);

    // Wait for B and C to finish while A is STILL running (proving true concurrency)!
    for (int i = 0; i < 120; ++i) {
        auto rb = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", "task-same-b"}}));
        auto rc = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", "task-cross-c"}}));
        if (!rb.get_bool("running") && !rc.get_bool("running")) break;
        ::usleep(30000);
    }

    assert(engine->max_concurrent.load() >= 2);

    // Verify B and C completed with real exit_code 0 while A is STILL running!
    auto coord_mid = svc.handle_request(jobj({{"op", "get_coordinator"}}));
    assert(coord_mid.get_bool("ok"));
    assert(coord_mid.get("counts")->get_int("running") == 1);
    assert(coord_mid.get("counts")->get_int("completed") == 2);

    // Put Task C into waiting_confirm, then run Task B and stop ONLY Task A!
    auto rchk = svc.handle_request(jobj({
        {"op", "check_policy"},
        {"task_id", "task-cross-c"},
        {"command", "git commit -m 'cross fix'"},
    }));
    assert(rchk.get_bool("ok"));
    assert(rchk.get("task")->get_string("status") == "waiting_confirm");
    assert(!rchk.get("task")->get_string("waiting_reason").empty());

    assert(svc.handle_request(jobj({
        {"op", "send_prompt"},
        {"task_id", "task-same-b"},
        {"prompt", "SLOW_HOLD EDIT_SHARED_B"},
    })).get_bool("ok"));
    ::usleep(80000);

    // Stop ONLY Task A!
    auto rstop = svc.handle_request(jobj({{"op", "stop_turn"}, {"task_id", "task-same-a"}}));
    assert(rstop.get_bool("ok"));
    assert(rstop.get("task")->get_string("status") == "cancelled");

    // Verify Task B is STILL running unaffected by stopping Task A!
    auto b_still = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", "task-same-b"}}));
    assert(b_still.get_bool("running"));

    // Release slow hold so Task B finishes cleanly.
    engine->hold_slow_tasks.store(false);
    svc.wait_idle("task-same-b");
    auto b_done = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", "task-same-b"}}));
    assert(b_done.get("task")->get_string("status") == "completed");
    assert(b_done.get("task")->get("evidence")->get_int("final_exit_code") == 0);

    // Run Task A now so it modifies shared.txt -> VALUE=FROM_TASK_A (creating real same-file conflict with B!)
    assert(svc.handle_request(jobj({
        {"op", "send_prompt"},
        {"task_id", "task-same-a"},
        {"prompt", "EDIT_SHARED_A"},
        {"idempotency_key", "idem-task-a-fix-1"},
    })).get_bool("ok"));
    svc.wait_idle("task-same-a");

    // 2. Verify independent per-task terminals + cross-task isolation + primary untouched!
    auto term_a = svc.handle_request(jobj({
        {"op", "task_terminal_exec"},
        {"task_id", "task-same-a"},
        {"command", "printf 'ONLY_A\\n' > a_marker.txt && printf 'NOTE=FROM_A\\n' > NOTES.txt && cat shared.txt"},
    }));
    assert(term_a.get_bool("ok") && term_a.get_int("exit_code") == 0);
    assert(term_a.get_string("output").find("VALUE=FROM_TASK_A") != std::string::npos);

    auto term_b = svc.handle_request(jobj({
        {"op", "task_terminal_exec"},
        {"task_id", "task-same-b"},
        {"command", "test ! -f a_marker.txt && cat shared.txt"},
    }));
    assert(term_b.get_bool("ok") && term_b.get_int("exit_code") == 0);
    assert(term_b.get_string("output").find("VALUE=FROM_TASK_B") != std::string::npos);

    // Cross-task escape from Task A's terminal to Task B's copy MUST be blocked by ohdev-guard!
    std::string b_copy_dir = b_done.get("task")->get_string("workspace_copy_dir");
    auto term_esc = svc.handle_request(jobj({
        {"op", "task_terminal_exec"},
        {"task_id", "task-same-a"},
        {"command", "cat " + b_copy_dir + "/zig-math/shared.txt"},
    }));
    assert(term_esc.get_bool("ok") && term_esc.get_bool("blocked"));

    // Primary uncommitted files MUST STILL be 100% untouched!
    assert(read_text(p1_repo + "/USER_UNCOMMITTED.txt") == "DO_NOT_OVERWRITE_USER_WORK\n");
    assert(read_text(p1_repo + "/NOTES.txt") == "NOTE=USER_UNCOMMITTED_DIRTY\n");
    assert(read_text(p1_repo + "/shared.txt") == "VALUE=BASE\n");

    // 3. Same-file conflict detection & refusal of silent overwrite!
    auto integ_blocked = svc.handle_request(jobj({
        {"op", "integrate_task"},
        {"task_id", "task-same-a"},
    }));
    assert(!integ_blocked.get_bool("ok"));
    assert(integ_blocked.get_string("error_code") == "file_conflict");
    const auto& cfls = integ_blocked.get("conflicts")->as_array();
    assert(cfls.size() >= 2);

    std::string shared_cfl_id;
    std::string notes_cfl_id;
    for (const auto& c : cfls) {
        if (c.get_string("file_path") == "shared.txt") {
            shared_cfl_id = c.get_string("conflict_id");
            assert(c.get_string("compare_diff").find("VALUE=FROM_TASK_A") != std::string::npos);
            assert(c.get_string("compare_diff").find("VALUE=FROM_TASK_B") != std::string::npos);
        }
        if (c.get_string("file_path") == "NOTES.txt") {
            notes_cfl_id = c.get_string("conflict_id");
            assert(c.get_string("task_b_id") == "primary_workspace");
        }
    }
    assert(!shared_cfl_id.empty() && !notes_cfl_id.empty());

    // Keep primary's uncommitted NOTES.txt, and choose Task A for shared.txt!
    auto res_notes = svc.handle_request(jobj({
        {"op", "resolve_conflict"},
        {"conflict_id", notes_cfl_id},
        {"choice", "keep_primary"},
    }));
    assert(res_notes.get_bool("ok"));
    assert(read_text(p1_repo + "/NOTES.txt") == "NOTE=USER_UNCOMMITTED_DIRTY\n");

    auto res_shared = svc.handle_request(jobj({
        {"op", "resolve_conflict"},
        {"conflict_id", shared_cfl_id},
        {"choice", "choose_task_a"},
    }));
    assert(res_shared.get_bool("ok"));
    assert(read_text(p1_repo + "/shared.txt") == "VALUE=FROM_TASK_A\n");
    assert(!res_shared.get("conflict")->get_string("backup_path").empty());

    // Now integrate Task A's remaining non-conflicting files -> preserves USER_UNCOMMITTED.txt & NOTES.txt!
    auto integ_ok = svc.handle_request(jobj({
        {"op", "integrate_task"},
        {"task_id", "task-same-a"},
    }));
    assert(integ_ok.get_bool("ok"));
    assert(read_text(p1_repo + "/calc.txt") == "STATUS=FIXED\n");
    assert(read_text(p1_repo + "/USER_UNCOMMITTED.txt") == "DO_NOT_OVERWRITE_USER_WORK\n");
    assert(read_text(p1_repo + "/NOTES.txt") == "NOTE=USER_UNCOMMITTED_DIRTY\n");

    // 4. Evidence handoff: same-project selected-only, cross-project security deny, and cross-project approval!
    auto rhf_same = svc.handle_request(jobj({
        {"op", "handoff_evidence"},
        {"source_project", "zig-math"},
        {"source_task_id", "task-same-a"},
        {"target_task_id", "task-same-b"},
        {"screenshots", jarr({
            jobj({{"path", p1_dir + "/app/preview/shot_a.png"}, {"caption", "选中截图 A"}, {"selected", true}}),
            jobj({{"path", p1_dir + "/app/preview/shot_unselected.png"}, {"caption", "未选中截图"}, {"selected", false}}),
        })},
        {"repro_steps", jarr({"1. 打开应用", "2. 点击触发复现"})},
        {"version", jobj({{"branch", "agent/task-same-a"}, {"commit", "abc1234"}, {"release", "rel-0001"}})},
    }));
    assert(rhf_same.get_bool("ok") && !rhf_same.get_bool("requires_approval"));
    assert(rhf_same.get("handoff")->get("screenshots")->as_array().size() == 1);

    auto rhf_bad = svc.handle_request(jobj({
        {"op", "handoff_evidence"},
        {"source_project", "focus-timer"},
        {"target_task_id", "task-same-a"},
        {"screenshots", jarr({jobj({{"path", "/data/dev/auth/codex/auth.json"}, {"selected", true}})})},
        {"repro_steps", jarr({"企图窃取凭据"})},
        {"version", jobj({{"release", "rel-0001"}})},
    }));
    assert(!rhf_bad.get_bool("ok") && rhf_bad.get_string("error_code") == "handoff_denied");
    assert(!rhf_bad.get("handoff")->get("checks")->get_bool("source_ok"));

    auto rhf_cross = svc.handle_request(jobj({
        {"op", "handoff_evidence"},
        {"source_project", "focus-timer"},
        {"source_task_id", "task-cross-c"},
        {"target_task_id", "task-same-a"},
        {"screenshots", jarr({
            jobj({{"path", p2_dir + "/app/preview/cross_shot.png"}, {"caption", "跨仓问题截图"}, {"selected", true}}),
        })},
        {"repro_steps", jarr({"1. 在 focus-timer 切横屏", "2. 观察音频与桌面交接"})},
        {"version", jobj({{"branch", "agent/task-cross-c"}, {"release", "rel-0002"}})},
    }));
    assert(rhf_cross.get_bool("ok") && rhf_cross.get_bool("requires_approval"));
    assert(rhf_cross.get("handoff")->get("checks")->get_bool("source_ok"));
    assert(rhf_cross.get("handoff")->get("checks")->get_bool("scope_ok"));
    assert(!rhf_cross.get("handoff")->get("checks")->get_bool("permission_ok"));
    assert(rhf_cross.get("task")->get_string("status") == "waiting_handoff");
    assert(rhf_cross.get("task")->get("attached_evidence")->as_array().empty());

    std::string cross_hf_id = rhf_cross.get("handoff")->get_string("handoff_id");
    auto rhf_app = svc.handle_request(jobj({
        {"op", "resolve_handoff"},
        {"handoff_id", cross_hf_id},
        {"action", "approve"},
    }));
    assert(rhf_app.get_bool("ok"));
    assert(rhf_app.get("handoff")->get_string("status") == "approved");
    assert(rhf_app.get("task")->get("attached_evidence")->as_array().size() == 1);

    // 5. Long-session compaction MUST preserve authorization state (remembered rules + pending confirmations)!
    assert(svc.handle_request(jobj({
        {"op", "remember_project_rule"},
        {"task_id", "task-cross-c"},
        {"project", "focus-timer"},
        {"category", "git_commit"},
        {"effect", "allow"},
    })).get_bool("ok"));

    auto cmp_resp = svc.handle_request(jobj({
        {"op", "compact_context"},
        {"task_id", "task-cross-c"},
        {"keep_recent", 2},
    }));
    assert(cmp_resp.get_bool("ok"));
    const ohagent::Json* cmp_task = cmp_resp.get("task");
    assert(cmp_task->get_int("pending_confirmations_count") >= 1);
    assert(cmp_task->get("policy")->get("remembered_rules")->as_array().size() >= 1);
    assert(cmp_task->get_string("compacted_summary").find("目标") != std::string::npos);
    assert(cmp_task->get_string("compacted_summary").find("授权状态保留") != std::string::npos);

    // 6. Undo path: disable coordinator -> dispatch refused, single-task workspace & recovery intact!
    auto undo_off = svc.handle_request(jobj({{"op", "set_coordinator_enabled"}, {"enabled", false}}));
    assert(undo_off.get_bool("ok") && !undo_off.get_bool("coordinator_enabled"));
    auto disp_blocked = svc.handle_request(dreq);
    assert(!disp_blocked.get_bool("ok") && disp_blocked.get_string("error_code") == "coordinator_disabled");
    assert(svc.handle_request(jobj({{"op", "get_task"}, {"task_id", "task-same-a"}})).get_bool("ok"));
    assert(svc.handle_request(jobj({{"op", "set_coordinator_enabled"}, {"enabled", true}})).get_bool("ok"));

    // 7. Forced interrupt & restart recovery: simulate crash while task-same-a had a running step!
    std::string state_path = state_dir + "/tasks/task-same-a/state.json";
    ohagent::Json raw_state;
    assert(ohagent::Json::parse(read_text(state_path), raw_state));
    raw_state["status"] = "running";
    write_text(state_path, raw_state.dump() + "\n");

    auto engine2_ptr = std::make_unique<ParallelTestEngine>();
    ParallelTestEngine* engine2 = engine2_ptr.get();
    ohagent::AgentService svc2(cfg, std::move(engine2_ptr));

    // Zero old commands replayed automatically on restart!
    assert(engine2->total_calls.load() == 0);

    auto rec_a = svc2.handle_request(jobj({{"op", "recover_task"}, {"task_id", "task-same-a"}}));
    assert(rec_a.get_bool("ok"));
    assert(rec_a.get_bool("workspace_reconnected"));
    assert(rec_a.get_int("replayed_commands") == 0);
    assert(rec_a.get_bool("auth_state_preserved"));
    const ohagent::Json* brief = rec_a.get("recovery_brief");
    assert(!brief->get_string("goal").empty());
    assert(!brief->get("decisions")->as_array().empty());
    assert(brief->get_string("task_branch") == "agent/task-same-a");
    assert(rec_a.get("task")->get_string("status") == "disconnected");

    // Re-sending the already-completed idempotency_key MUST NOT replay the old command!
    auto replay_try = svc2.handle_request(jobj({
        {"op", "send_prompt"},
        {"task_id", "task-same-a"},
        {"prompt", "EDIT_SHARED_A"},
        {"idempotency_key", "idem-task-a-fix-1"},
    }));
    assert(replay_try.get_bool("ok") && replay_try.get_bool("skipped_duplicate"));
    assert(engine2->total_calls.load() == 0);

    // Measure Coordinator -> find waiting task -> open task latency!
    auto t0 = std::chrono::steady_clock::now();
    auto coord_after = svc2.handle_request(jobj({{"op", "get_coordinator"}}));
    const auto& needs = coord_after.get("needs_human_tasks")->as_array();
    assert(!needs.empty());
    std::string wait_tid = needs[0].get_string("task_id");
    auto opened = svc2.handle_request(jobj({{"op", "get_task"}, {"task_id", wait_tid}}));
    assert(opened.get_bool("ok"));
    auto t1 = std::chrono::steady_clock::now();
    auto open_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    assert(open_ms >= 0);

    run_cmd("rm -rf '" + root + "'");
    std::cout << "guest coordinator parallel/conflict/handoff/recovery/undo tests passed (find+open="
              << open_ms << "ms)" << std::endl;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: coordinator_test <ohdev-guard-bin>\n");
        return 2;
    }
    test_unified_diff_and_validator();
    test_coordinator_full_lifecycle(argv[1]);
    return 0;
}

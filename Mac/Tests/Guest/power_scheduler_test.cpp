#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

#include "../../Guest/agent/agent_service.h"
#include "../../Guest/agent/power_scheduler.h"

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

// Deterministic gated EngineAdapter that lets offline tests precisely trigger
// power/lock/suspend/low-battery/thermal transitions while tasks are mid-flight,
// and verifies exact per-round invocation counts (no lost rounds, no duplicate replays).
class PowerTestEngine : public ohagent::EngineAdapter {
public:
    std::atomic<bool> gate_open{true};
    mutable std::atomic<int> in_flight{0};
    mutable std::mutex mu;
    mutable std::map<std::string, int> calls_per_task;
    mutable std::map<std::string, int> completed_per_task;
    mutable std::vector<std::string> prompt_log;

    std::string engine_name() const override { return "power-test"; }

    ohagent::AuthStatus check_auth(const std::string& auth_dir, bool) const override {
        ohagent::AuthStatus st;
        st.engine = "codex";
        st.version = "codex-cli 0.177.4";
        std::ifstream in(auth_dir + "/auth.json");
        if (in) {
            st.configured = true;
            st.method = "api_key";
            st.summary = "离线测试授权已就绪";
        } else {
            st.configured = false;
            st.method = "none";
            st.summary = "缺少授权";
        }
        return st;
    }

    int completed_for(const std::string& tid) const {
        std::lock_guard<std::mutex> lk(mu);
        auto it = completed_per_task.find(tid);
        return (it == completed_per_task.end()) ? 0 : it->second;
    }

    int calls_for(const std::string& tid) const {
        std::lock_guard<std::mutex> lk(mu);
        auto it = calls_per_task.find(tid);
        return (it == calls_per_task.end()) ? 0 : it->second;
    }

    ohagent::EngineTurnResult run_turn(
        const ohagent::EngineTurnRequest& req,
        std::atomic<pid_t>&,
        std::atomic<bool>& cancel_flag,
        const std::function<void(const ohagent::EngineEvent&)>& on_event) const override {
        ohagent::EngineTurnResult res;
        res.thread_id = "thr-" + req.task_id;
        int64_t t0 = ohagent::epoch_ms();
        {
            std::lock_guard<std::mutex> lk(mu);
            calls_per_task[req.task_id] += 1;
            prompt_log.push_back(req.task_id + "|" + req.prompt);
        }
        in_flight.fetch_add(1);

        // Hold until gate opens or cancel/suspend/hard-power-limit triggers.
        for (int i = 0; i < 400; ++i) {
            if (cancel_flag.load()) {
                in_flight.fetch_sub(1);
                res.ok = false;
                res.cancelled = true;
                res.exit_code = 130;
                res.raw_error = "interrupted_by_cancel_or_power";
                res.elapsed_ms = ohagent::epoch_ms() - t0;
                return res;
            }
            if (gate_open.load()) break;
            ::usleep(10000);
        }

        // Write a real file change in the task workspace so git evidence is live.
        std::string repo_dir = (req.repo_subdir.empty() || req.repo_subdir == ".")
                                   ? req.workspace_host_path
                                   : (req.workspace_host_path + "/" + req.repo_subdir);
        int seq = calls_for(req.task_id);
        write_text(repo_dir + "/" + req.task_id + "_round_" + std::to_string(seq) + ".txt",
                   "task=" + req.task_id + " round=" + std::to_string(seq) + "\n");

        if (on_event) {
            ohagent::EngineEvent ev;
            ev.type = "message";
            ev.title = "完成测试轮次 #" + std::to_string(seq);
            ev.text = "已执行 " + req.prompt;
            ev.thread_id = res.thread_id;
            on_event(ev);
        }

        {
            std::lock_guard<std::mutex> lk(mu);
            completed_per_task[req.task_id] += 1;
        }
        in_flight.fetch_sub(1);
        res.ok = true;
        res.exit_code = 0;
        res.assistant_text = "ok round " + std::to_string(seq);
        res.elapsed_ms = ohagent::epoch_ms() - t0;
        return res;
    }
};

void create_sample_project(const std::string& dev_root, const std::string& name, int uid) {
    std::string pdir = dev_root + "/projects/" + name;
    std::string ws = pdir + "/workspace/app";
    assert(ohagent::ensure_dir_recursive(ws, 0755));
    write_text(pdir + "/meta",
               "NAME=" + name + "\nUID=" + std::to_string(uid) + "\nGID=" + std::to_string(uid) +
                   "\nWORKSPACE=" + pdir + "/workspace\n");
    write_text(ws + "/main.txt", "hello\n");
    write_text(ws + "/test.sh", "#!/bin/sh\nexit 0\n", 0755);
    assert(run_cmd("git -C '" + ws + "' init -q && "
                   "git -C '" + ws + "' config user.name test && "
                   "git -C '" + ws + "' config user.email test@local && "
                   "git -C '" + ws + "' add . && "
                   "git -C '" + ws + "' commit -q -m init") == 0);
}

void wait_until_in_flight(const PowerTestEngine* eng, int expected, int timeout_ms = 3000) {
    for (int i = 0; i < timeout_ms / 10; ++i) {
        if (eng->in_flight.load() >= expected) return;
        ::usleep(10000);
    }
    assert(eng->in_flight.load() >= expected);
}

void wait_until_status(ohagent::AgentService& svc, const std::string& tid,
                       const std::string& expected_status, int timeout_ms = 4000) {
    for (int i = 0; i < timeout_ms / 20; ++i) {
        auto r = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", tid}}));
        if (r.get_bool("ok") && !r.get_bool("running", true)) {
            const auto* t = r.get("task");
            if (t && t->get_string("status") == expected_status) return;
        }
        ::usleep(20000);
    }
    auto r = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", tid}}));
    std::cerr << "Expected task " << tid << " status=" << expected_status
              << ", got: " << r.dump() << "\n";
    assert(false);
}

void test_real_vs_simulated_sysfs_separation(const std::string& root) {
    // 1. Empty sysfs (like Oniro VM) -> real_hardware.available=false, guarantee=false
    std::string empty_sys = root + "/sys-empty";
    assert(ohagent::ensure_dir_recursive(empty_sys + "/class/power_supply", 0755));
    auto vm_hw = ohagent::RealHardwarePower::probe(empty_sys);
    assert(!vm_hw.available);
    assert(vm_hw.power_source == "unknown");
    assert(vm_hw.battery_percent == -1);
    assert(!vm_hw.background_execution_guaranteed);
    assert(!vm_hw.guarantee_note.empty());

    // 2. Populated real hardware sysfs -> accurate AC/battery/thermal probe
    std::string real_sys = root + "/sys-real";
    assert(ohagent::ensure_dir_recursive(real_sys + "/class/power_supply/AC", 0755));
    assert(ohagent::ensure_dir_recursive(real_sys + "/class/power_supply/BAT0", 0755));
    assert(ohagent::ensure_dir_recursive(real_sys + "/class/thermal/thermal_zone0", 0755));
    assert(ohagent::ensure_dir_recursive(real_sys + "/power", 0755));
    write_text(real_sys + "/class/power_supply/AC/type", "Mains\n");
    write_text(real_sys + "/class/power_supply/AC/online", "1\n");
    write_text(real_sys + "/class/power_supply/BAT0/type", "Battery\n");
    write_text(real_sys + "/class/power_supply/BAT0/status", "Charging\n");
    write_text(real_sys + "/class/power_supply/BAT0/capacity", "82\n");
    write_text(real_sys + "/class/thermal/thermal_zone0/type", "soc-thermal\n");
    write_text(real_sys + "/class/thermal/thermal_zone0/temp", "37500\n");
    write_text(real_sys + "/power/state", "freeze mem\n");

    auto hw = ohagent::RealHardwarePower::probe(real_sys);
    assert(hw.available);
    assert(hw.source == "sysfs_power_supply");
    assert(hw.power_source == "ac");
    assert(hw.battery_percent == 82);
    assert(hw.thermal_available);
    assert(hw.thermal_level == "normal");
    assert(hw.suspend_supported);
    assert(!hw.background_execution_guaranteed);  // Honest: no OS wake-lock guarantee

    // 3. Simulated state NEVER overwrites real_hardware
    ohagent::PowerRuntimeState prs;
    prs.real_hardware = hw;
    prs.simulated.active = true;
    prs.simulated.has_power_source = true;
    prs.simulated.power_source = "battery";
    prs.simulated.has_battery_percent = true;
    prs.simulated.battery_percent = 12;
    prs.simulated.screen_locked = true;
    auto eff = prs.compute_effective();
    assert(prs.real_hardware.power_source == "ac");
    assert(prs.real_hardware.battery_percent == 82);
    assert(eff.power_source == "battery");
    assert(eff.battery_percent == 12);
    assert(eff.low_battery);
    assert(eff.telemetry_origin == "mixed_real_and_simulated");
    assert(!eff.background_execution_guaranteed);
    std::cout << "  [ok] real hardware vs simulated sysfs separation\n";
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/ohagent-power-test-XXXXXX";
    char* tmp_c = ::mkdtemp(tmpl);
    assert(tmp_c != nullptr);
    std::string root = tmp_c;

    test_real_vs_simulated_sysfs_separation(root);

    std::string dev_root = root + "/dev";
    std::string state_dir = root + "/state";
    std::string auth_dir = root + "/auth";
    std::string empty_sys = root + "/sys-empty";
    assert(ohagent::ensure_dir_recursive(dev_root, 0755));
    assert(ohagent::ensure_dir_recursive(state_dir, 0755));
    assert(ohagent::ensure_dir_recursive(auth_dir, 0700));
    write_text(auth_dir + "/auth.json", "{\"api_key\":\"sk-test-offline-power\"}", 0600);

    create_sample_project(dev_root, "alpha-secret-project", 50001);
    create_sample_project(dev_root, "beta-service", 50002);

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.sysfs_root = empty_sys;
    cfg.direct_exec = true;

    auto eng_owned = std::make_unique<PowerTestEngine>();
    PowerTestEngine* eng = eng_owned.get();
    ohagent::AgentService svc(cfg, std::move(eng_owned));

    // ---- Sequence 1: Plugged into AC + Screen Lock -> multi-round task continues uninterrupted ----
    {
        auto ev1 = svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "plug_ac"}, {"battery_percent", 90}}));
        assert(ev1.get_bool("ok"));
        auto ev2 = svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_lock"}}));
        assert(ev2.get_bool("ok"));

        auto ct = svc.handle_request(jobj({
            {"op", "create_task"},
            {"project", "alpha-secret-project"},
            {"title", "接电锁屏连续两轮任务"},
            {"test_command", "./test.sh"}
        }));
        assert(ct.get_bool("ok"));
        std::string ac_tid = ct.get("task")->get_string("task_id");

        eng->gate_open.store(true);
        auto sp = svc.handle_request(jobj({
            {"op", "send_prompt"},
            {"task_id", ac_tid},
            {"prompt", "第1轮修复"},
            {"idempotency_key", "ac-r1"},
            {"rounds", jarr({jobj({{"prompt", "第2轮验证"}, {"idempotency_key", "ac-r2"}})})}
        }));
        assert(sp.get_bool("ok"));
        assert(sp.get_bool("running"));
        wait_until_status(svc, ac_tid, "completed");
        assert(eng->completed_for(ac_tid) == 2);
        std::cout << "  [ok] AC + screen_lock continues multi-round task\n";
    }

    // ---- Sequence 2: Battery + Screen Lock -> finishes current compile/test, pauses next round,
    //      hides project content on lock screen, deduplicates resubmits, single-task run_to_completion
    //      NEVER unlocks sibling task ----
    std::string task_a;
    std::string task_b;
    {
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_unlock"}}));
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "unplug_battery"}, {"battery_percent", 76}}));

        eng->gate_open.store(false);
        auto disp = svc.handle_request(jobj({
            {"op", "coordinator_dispatch"},
            {"prompt", "并行验证电池锁屏与单任务例外"},
            {"tasks", jarr({
                jobj({
                    {"project", "alpha-secret-project"},
                    {"task_id", "task-a"},
                    {"title", "同仓任务A"},
                    {"test_command", "./test.sh"},
                    {"prompt", "任务A第1轮"},
                    {"idempotency_key", "a-r1"},
                    {"rounds", jarr({jobj({{"prompt", "任务A第2轮"}, {"idempotency_key", "a-r2"}})})}
                }),
                jobj({
                    {"project", "alpha-secret-project"},
                    {"task_id", "task-b"},
                    {"title", "同仓任务B"},
                    {"test_command", "./test.sh"},
                    {"prompt", "任务B第1轮"},
                    {"idempotency_key", "b-r1"},
                    {"rounds", jarr({jobj({{"prompt", "任务B第2轮"}, {"idempotency_key", "b-r2"}})})}
                })
            })}
        }));
        assert(disp.get_bool("ok"));
        task_a = "task-a";
        task_b = "task-b";

        // Wait until BOTH tasks are actively running Round 1.
        wait_until_in_flight(eng, 2);

        // Lock screen while on battery -> both must enter draining_to_pause (NOT killed!).
        auto lock_resp = svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_lock"}}));
        assert(lock_resp.get_bool("ok"));

        auto ga_draining = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_a}}));
        auto gb_draining = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_b}}));
        assert(ga_draining.get_bool("running"));
        assert(gb_draining.get_bool("running"));
        assert(ga_draining.get("task")->get_bool("draining_to_pause"));
        assert(gb_draining.get("task")->get_bool("draining_to_pause"));

        // Verify Lock Screen Privacy Shield hides project content while locked!
        auto pstat = svc.handle_request(jobj({{"op", "get_power_status"}}));
        assert(pstat.get_bool("ok"));
        const auto* lss = pstat.get("power")->get("lock_screen_summary");
        assert(lss != nullptr);
        assert(lss->get_bool("privacy_hidden"));
        std::string lss_dump = lss->dump();
        assert(lss_dump.find("alpha-secret-project") == std::string::npos);
        assert(lss_dump.find("同仓任务A") == std::string::npos);
        assert(lss_dump.find("任务 #1") != std::string::npos);
        std::cout << "  [ok] lock screen privacy hides project names and prompts\n";

        // Let Round 1 finish its compile/test -> both must finish Round 1 (exit 0) and PAUSE Round 2!
        eng->gate_open.store(true);
        wait_until_status(svc, task_a, "paused_power");
        wait_until_status(svc, task_b, "paused_power");
        assert(eng->completed_for(task_a) == 1);
        assert(eng->completed_for(task_b) == 1);

        auto ga_paused = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_a}}));
        assert(ga_paused.get("task")->get_string("pause_reason_code") == "battery_screen_locked");
        assert(!ga_paused.get("task")->get_string("pause_reason").empty());
        assert(!ga_paused.get("task")->get_string("resume_hint").empty());
        assert(ga_paused.get("task")->get_int("queued_rounds_count") == 1);
        assert(ga_paused.get("task")->get("evidence")->get_int("final_exit_code") == 0);

        // Duplicate submission of Round 2 while paused must be deduplicated!
        auto dup = svc.handle_request(jobj({
            {"op", "enqueue_round"},
            {"task_id", task_a},
            {"prompt", "任务A第2轮"},
            {"idempotency_key", "a-r2"}
        }));
        assert(dup.get_bool("ok"));
        assert(dup.get_bool("skipped_duplicate"));
        assert(dup.get("task")->get_int("queued_rounds_count") == 1);
        std::cout << "  [ok] battery + screen_lock drains current build/test and pauses next round without duplicates\n";

        // Enable single-task run_to_completion ONLY on task_a -> task_a finishes Round 2,
        // while sibling task_b MUST remain paused_power!
        auto rtc = svc.handle_request(jobj({
            {"op", "set_task_run_to_completion"},
            {"task_id", task_a},
            {"enabled", true}
        }));
        assert(rtc.get_bool("ok"));
        wait_until_status(svc, task_a, "completed");
        assert(eng->completed_for(task_a) == 2);
        assert(eng->completed_for(task_b) == 1);  // Sibling task_b NOT unlocked!

        auto gb_still_paused = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_b}}));
        assert(gb_still_paused.get("task")->get_string("status") == "paused_power");
        assert(!gb_still_paused.get("task")->get_bool("run_to_completion"));
        assert(gb_still_paused.get("task")->get_int("queued_rounds_count") == 1);
        std::cout << "  [ok] single-task run_to_completion finishes task_a without unlocking sibling task_b\n";
    }

    // ---- Sequence 3: Hard device limits (Low Battery, Thermal, Forced System Suspend)
    //      strictly override run_to_completion, preserve checkpoints, and recover with 0 replays ----
    {
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_unlock"}}));
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "unplug_battery"}, {"battery_percent", 60}}));

        auto ct = svc.handle_request(jobj({
            {"op", "create_task"},
            {"project", "beta-service"},
            {"title", "硬件限制测试任务C"},
            {"test_command", "./test.sh"}
        }));
        assert(ct.get_bool("ok"));
        std::string task_c = ct.get("task")->get_string("task_id");
        svc.handle_request(jobj({{"op", "set_task_run_to_completion"}, {"task_id", task_c}, {"enabled", true}}));

        // 3a. Low battery overrides run_to_completion
        eng->gate_open.store(false);
        auto sp = svc.handle_request(jobj({
            {"op", "send_prompt"},
            {"task_id", task_c},
            {"prompt", "任务C第1轮"},
            {"idempotency_key", "c-r1"},
            {"rounds", jarr({jobj({{"prompt", "任务C第2轮"}, {"idempotency_key", "c-r2"}})})}
        }));
        assert(sp.get_bool("ok"));
        wait_until_in_flight(eng, 1);

        auto lb = svc.handle_request(jobj({
            {"op", "report_power_event"},
            {"event", "low_battery"},
            {"battery_percent", 10}
        }));
        assert(lb.get_bool("ok"));
        wait_until_status(svc, task_c, "paused_power");
        auto gc_lb = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_c}}));
        assert(gc_lb.get("task")->get_string("pause_reason_code") == "low_battery");
        assert(gc_lb.get("task")->get_int("queued_rounds_count") == 2);  // c-r1 requeued + c-r2 preserved

        // Manual resume during low battery must be blocked!
        auto blk = svc.handle_request(jobj({{"op", "resume_task"}, {"task_id", task_c}}));
        assert(!blk.get_bool("ok"));
        assert(blk.get_string("error_code") == "blocked_by_power_policy");

        // Plugging in AC lifts low battery and auto-resumes BOTH task_b (Round 2) and task_c!
        auto ac = svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "plug_ac"}, {"battery_percent", 25}}));
        assert(ac.get_bool("ok"));
        wait_until_in_flight(eng, 1);  // task_c (and task_b) resumed

        // 3b. Thermal hot overrides run_to_completion even on AC!
        auto th = svc.handle_request(jobj({
            {"op", "report_power_event"},
            {"event", "thermal"},
            {"thermal_level", "hot"},
            {"thermal_celsius", 48.0}
        }));
        assert(th.get_bool("ok"));
        wait_until_status(svc, task_c, "paused_power");
        auto gc_th = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_c}}));
        assert(gc_th.get("task")->get_string("pause_reason_code") == "thermal_limit");

        // Cool down and manually resume task_c; also let task_b finish!
        svc.handle_request(jobj({
            {"op", "report_power_event"},
            {"event", "thermal"},
            {"thermal_level", "normal"},
            {"thermal_celsius", 33.0}
        }));
        auto res_c = svc.handle_request(jobj({{"op", "resume_task"}, {"task_id", task_c}}));
        assert(res_c.get_bool("ok"));
        wait_until_in_flight(eng, 1);

        // 3c. Forced system suspend overrides run_to_completion immediately!
        auto susp = svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "system_suspend"}}));
        assert(susp.get_bool("ok"));
        wait_until_status(svc, task_c, "paused_suspend");
        auto gc_s = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_c}}));
        assert(gc_s.get("task")->get_string("pause_reason_code") == "system_suspend");

        // Wake from suspend -> stays in paused_suspend (no surprise replay), then explicit resume completes!
        auto wake = svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "system_resume"}}));
        assert(wake.get_bool("ok"));
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_unlock"}}));
        auto gc_w = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_c}}));
        assert(gc_w.get("task")->get_string("status") == "paused_suspend");

        eng->gate_open.store(true);
        auto res_after_wake = svc.handle_request(jobj({{"op", "resume_task"}, {"task_id", task_c}}));
        assert(res_after_wake.get_bool("ok"));
        assert(res_after_wake.get_int("replayed_commands") == 0);
        wait_until_status(svc, task_c, "completed");
        assert(eng->completed_for(task_c) == 2);

        // Also resume task_b (which was thermal/suspend paused) and confirm it finishes Round 2 cleanly.
        auto gb_now = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_b}}));
        if (gb_now.get("task")->get_string("status") != "completed") {
            svc.handle_request(jobj({{"op", "resume_task"}, {"task_id", task_b}}));
        }
        wait_until_status(svc, task_b, "completed");
        assert(eng->completed_for(task_b) == 2);
        std::cout << "  [ok] low_battery, thermal, and forced system_suspend override run_to_completion and recover cleanly\n";
    }

    // ---- Sequence 4: Cancel never auto-resumes on plug_ac or unlock ----
    {
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "unplug_battery"}, {"battery_percent", 70}}));
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_lock"}}));

        auto ct = svc.handle_request(jobj({
            {"op", "create_task"},
            {"project", "beta-service"},
            {"title", "取消不自动恢复任务D"},
            {"test_command", "./test.sh"}
        }));
        std::string task_d = ct.get("task")->get_string("task_id");

        // Submitting while battery + locked defers cleanly to paused_power
        auto sp = svc.handle_request(jobj({
            {"op", "send_prompt"},
            {"task_id", task_d},
            {"prompt", "被取消的指令"},
            {"idempotency_key", "d-r1"}
        }));
        assert(sp.get_bool("ok"));
        assert(sp.get_bool("deferred_by_power"));
        assert(sp.get("task")->get_string("status") == "paused_power");

        // Cancel it
        auto stop = svc.handle_request(jobj({{"op", "stop_turn"}, {"task_id", task_d}}));
        assert(stop.get_bool("ok"));
        assert(stop.get("task")->get_string("status") == "cancelled");

        // Plug in AC & unlock -> MUST stay cancelled with 0 calls!
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "plug_ac"}}));
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_unlock"}}));
        auto gd = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_d}}));
        assert(gd.get("task")->get_string("status") == "cancelled");
        assert(eng->calls_for(task_d) == 0);
        auto bad_res = svc.handle_request(jobj({{"op", "resume_task"}, {"task_id", task_d}}));
        assert(!bad_res.get_bool("ok"));
        assert(bad_res.get_string("error_code") == "task_cancelled");
        std::cout << "  [ok] cancelled task never auto-resumes on plug_ac or unlock\n";
    }

    // ---- Sequence 5: Undo (disable background continue) pauses even on AC + run_to_completion,
    //      preserves checkpoints across restart, and requires manual resume ----
    std::string task_e;
    {
        auto undo = svc.handle_request(jobj({{"op", "set_background_continue"}, {"enabled", false}}));
        assert(undo.get_bool("ok"));
        assert(!undo.get_bool("background_continue_enabled"));

        auto ct = svc.handle_request(jobj({
            {"op", "create_task"},
            {"project", "alpha-secret-project"},
            {"title", "Undo关闭后台续跑任务E"},
            {"test_command", "./test.sh"}
        }));
        task_e = ct.get("task")->get_string("task_id");
        svc.handle_request(jobj({{"op", "set_task_run_to_completion"}, {"task_id", task_e}, {"enabled", true}}));

        // Even on AC, locking screen while background_continue_enabled=false must drain & pause Round 2!
        eng->gate_open.store(false);
        svc.handle_request(jobj({
            {"op", "send_prompt"},
            {"task_id", task_e},
            {"prompt", "任务E第1轮"},
            {"idempotency_key", "e-r1"},
            {"rounds", jarr({jobj({{"prompt", "任务E第2轮"}, {"idempotency_key", "e-r2"}})})}
        }));
        wait_until_in_flight(eng, 1);

        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_lock"}}));
        eng->gate_open.store(true);
        wait_until_status(svc, task_e, "paused_power");
        auto ge = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_e}}));
        assert(ge.get("task")->get_string("pause_reason_code") == "background_disabled");
        assert(ge.get("task")->get_int("queued_rounds_count") == 1);

        // Re-plugging AC does NOT auto-resume because Undo disabled background continuation!
        svc.handle_request(jobj({{"op", "report_power_event"}, {"event", "plug_ac"}}));
        auto ge2 = svc.handle_request(jobj({{"op", "get_task"}, {"task_id", task_e}}));
        assert(ge2.get("task")->get_string("status") == "paused_power");
        assert(eng->completed_for(task_e) == 1);
    }

    // Verify persistence across daemon restart + manual resume after unlock!
    {
        auto eng2_owned = std::make_unique<PowerTestEngine>();
        PowerTestEngine* eng2 = eng2_owned.get();
        ohagent::AgentService svc2(cfg, std::move(eng2_owned));

        auto p2 = svc2.handle_request(jobj({{"op", "get_power_status"}}));
        assert(p2.get_bool("ok"));
        assert(!p2.get("power")->get("policy")->get_bool("background_continue_enabled"));
        assert(p2.get("power")->get("events")->as_array().size() >= 10);

        auto ge_before = svc2.handle_request(jobj({{"op", "get_task"}, {"task_id", task_e}}));
        assert(ge_before.get("task")->get_string("status") == "paused_power");
        assert(ge_before.get("task")->get_int("queued_rounds_count") == 1);

        // Unlock and manually resume from preserved checkpoint -> runs ONLY Round 2 (never replays Round 1)!
        svc2.handle_request(jobj({{"op", "report_power_event"}, {"event", "screen_unlock"}}));
        auto r_man = svc2.handle_request(jobj({{"op", "resume_task"}, {"task_id", task_e}}));
        assert(r_man.get_bool("ok"));
        assert(r_man.get_int("replayed_commands") == 0);
        wait_until_status(svc2, task_e, "completed");
        assert(eng2->completed_for(task_e) == 1);  // Only Round 2 ran after restart; Round 1 was NOT replayed!
        std::cout << "  [ok] Undo disables background continue, preserves checkpoint across restart, and manual resume works without replay\n";
    }

    run_cmd("rm -rf '" + root + "'");
    std::cout << "power_scheduler_test passed\n";
    return 0;
}

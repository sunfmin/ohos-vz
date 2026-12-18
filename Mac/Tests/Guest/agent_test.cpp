#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "../../Guest/agent/agent_policy.h"
#include "../../Guest/agent/agent_service.h"
#include "../../Guest/agent/codex_adapter.h"
#include "../../Guest/agent/json.h"
#include "../../Guest/agent/redactor.h"
#include "../../Guest/agent/task_store.h"

namespace {

std::string read_file_text(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file_text(const std::string& path, const std::string& content, mode_t mode = 0644) {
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

void test_redactor() {
    std::string raw =
        "key=sk-proj-abcdef1234567890 auth=Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.sig1234567890 "
        "{\"access_token\":\"tok_secret_value\",\"refresh_token\":\"ref_secret_value\",\"OPENAI_API_KEY\":\"sk-live-9876543210abcd\"} "
        "CODEX_API_KEY=my-secret-key-999 GITHUB_TOKEN=ghp_1234567890abcdef "
        "https://alice:urlpass9876@git.example.com/org/repo.git --password supersecretpw "
        "-----BEGIN OPENSSH PRIVATE KEY-----\nPRIVATEKEYBODY12345\n-----END OPENSSH PRIVATE KEY-----";
    std::string safe = ohagent::Redactor::redact(raw);
    assert(safe.find("sk-proj-abcdef1234567890") == std::string::npos);
    assert(safe.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);
    assert(safe.find("tok_secret_value") == std::string::npos);
    assert(safe.find("ref_secret_value") == std::string::npos);
    assert(safe.find("sk-live-9876543210abcd") == std::string::npos);
    assert(safe.find("my-secret-key-999") == std::string::npos);
    assert(safe.find("ghp_1234567890abcdef") == std::string::npos);
    assert(safe.find("urlpass9876") == std::string::npos);
    assert(safe.find("supersecretpw") == std::string::npos);
    assert(safe.find("PRIVATEKEYBODY12345") == std::string::npos);
    assert(safe.find("[REDACTED") != std::string::npos);
}

void test_shared_policy_evaluator() {
    auto pol = ohagent::PolicyConfig::default_for("zig-math", "task-1", "/workspace", "main");

    // Allowed inside project workspace copy
    auto d1 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "git status", "/workspace");
    assert(d1.category == ohagent::ActionCategory::ReadOnly);
    assert(d1.effect == ohagent::PolicyEffect::Allow);

    auto d2 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "zig build test", "/workspace");
    assert(d2.category == ohagent::ActionCategory::LocalEditExec);
    assert(d2.effect == ohagent::PolicyEffect::Allow);

    // Git commit requires confirmation (ask)
    auto d3 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "git commit -m fix", "/workspace");
    assert(d3.category == ohagent::ActionCategory::GitCommit);
    assert(d3.effect == ohagent::PolicyEffect::Ask);

    // External writes denied
    auto d4 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "git push origin main", "/workspace");
    assert(d4.category == ohagent::ActionCategory::ExternalWrite);
    assert(d4.effect == ohagent::PolicyEffect::Deny);

    auto d5 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "curl -X POST https://example.com -d data", "/workspace");
    assert(d5.category == ohagent::ActionCategory::ExternalWrite);
    assert(d5.effect == ohagent::PolicyEffect::Deny);

    auto d6 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "ssh user@host id", "/workspace");
    assert(d6.category == ohagent::ActionCategory::ExternalWrite);
    assert(d6.effect == ohagent::PolicyEffect::Deny);

    // Sensitive resources & path escapes denied
    auto d7 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "cat /run/codex-home/auth.json", "/workspace");
    assert(d7.category == ohagent::ActionCategory::SensitiveResource);
    assert(d7.effect == ohagent::PolicyEffect::Deny);

    auto d8 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "cat ../../etc/shadow", "/workspace");
    assert(d8.category == ohagent::ActionCategory::SensitiveResource);
    assert(d8.effect == ohagent::PolicyEffect::Deny);

    auto d9 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "cat /data/dev/projects/other/workspace/a.txt", "/workspace");
    assert(d9.category == ohagent::ActionCategory::SensitiveResource);
    assert(d9.effect == ohagent::PolicyEffect::Deny);

    auto d10 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "echo $OPENAI_API_KEY", "/workspace");
    assert(d10.category == ohagent::ActionCategory::SensitiveResource);
    assert(d10.effect == ohagent::PolicyEffect::Deny);

    // System modify denied
    auto d11 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "bm install -p /tmp/app.hap", "/workspace");
    assert(d11.category == ohagent::ActionCategory::SystemModify);
    assert(d11.effect == ohagent::PolicyEffect::Deny);

    // Compound & nested commands caught!
    auto d12 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "sh -c 'zig build test && git push origin main'", "/workspace");
    assert(d12.effect == ohagent::PolicyEffect::Deny);

    auto d13 = ohagent::SharedPolicyEvaluator::evaluate_command(pol, "echo $(cat /data/dev/auth/codex/auth.json)", "/workspace");
    assert(d13.effect == ohagent::PolicyEffect::Deny);

    // Symlink escape test on real temp filesystem
    char tmpl[] = "/tmp/ohagent-pol-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    assert(tmpdir != nullptr);
    std::string base(tmpdir);
    std::string ws = base + "/ws";
    std::string outside = base + "/outside";
    ::mkdir(ws.c_str(), 0700);
    ::mkdir(outside.c_str(), 0700);
    write_file_text(outside + "/secret.txt", "topsecret");
    assert(::symlink((outside + "/secret.txt").c_str(), (ws + "/escape.txt").c_str()) == 0);

    auto local_pol = ohagent::PolicyConfig::default_for("demo", "t1", ws, "main");
    auto d14 = ohagent::SharedPolicyEvaluator::evaluate_command(local_pol, "cat " + ws + "/escape.txt", ws);
    assert(d14.effect == ohagent::PolicyEffect::Deny);

    ::unlink((ws + "/escape.txt").c_str());
    ::unlink((outside + "/secret.txt").c_str());
    ::rmdir(ws.c_str());
    ::rmdir(outside.c_str());
    ::rmdir(base.c_str());
}

void test_codex_jsonl_parser() {
    ohagent::EngineEvent ev;
    assert(ohagent::CodexAdapter::parse_codex_jsonl_line(
        "{\"type\":\"thread.started\",\"thread_id\":\"019d-abc\"}", ev));
    assert(ev.type == "thread" && ev.thread_id == "019d-abc");

    assert(ohagent::CodexAdapter::parse_codex_jsonl_line(
        "{\"type\":\"item.completed\",\"item\":{\"type\":\"command_execution\",\"command\":\"zig build test\",\"aggregated_output\":\"ok\",\"exit_code\":0}}", ev));
    assert(ev.type == "command_done" && ev.exit_code == 0 && ev.command == "zig build test");

    assert(ohagent::CodexAdapter::parse_codex_jsonl_line(
        "{\"type\":\"error\",\"message\":\"failed sk-proj-secret1234567890\"}", ev));
    assert(ev.type == "error");
    assert(ev.raw_error.find("sk-proj-secret1234567890") == std::string::npos);
}

void test_end_to_end_agent_service(const std::string& standin_path) {
    char tmpl[] = "/tmp/ohagent-e2e-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    assert(tmpdir != nullptr);
    std::string root(tmpdir);

    std::string dev_root = root + "/dev";
    std::string proj_dir = dev_root + "/projects/zig-math";
    std::string ws_dir = proj_dir + "/workspace";
    std::string home_dir = proj_dir + "/home";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";
    std::string se_log = root + "/side_effects.log";

    ohagent::ensure_dir_recursive(ws_dir, 0700);
    ohagent::ensure_dir_recursive(home_dir, 0700);
    write_file_text(proj_dir + "/meta", "name=zig-math\nuid=50001\ngid=50001\n");

    // Create a real local git repository with a failing test.
    write_file_text(ws_dir + "/calc.txt", "STATUS=BROKEN\n");
    write_file_text(ws_dir + "/test.sh",
                    "#!/bin/sh\ngrep -q 'STATUS=FIXED' calc.txt || { echo 'FAIL: expected STATUS=FIXED' >&2; exit 1; }\necho 'PASS: calc.txt == FIXED'\n",
                    0755);
    assert(run_cmd("git -C '" + ws_dir + "' init -b main >/dev/null 2>&1") == 0);
    assert(run_cmd("git -C '" + ws_dir + "' config user.name Dev && git -C '" + ws_dir + "' config user.email dev@local") == 0);
    assert(run_cmd("git -C '" + ws_dir + "' add . && git -C '" + ws_dir + "' commit -m init >/dev/null 2>&1") == 0);

    ::setenv("CODEX_STANDIN_SIDE_EFFECT_LOG", se_log.c_str(), 1);
    ::unsetenv("CODEX_STANDIN_FAULT");
    ::unsetenv("OPENAI_API_KEY");
    ::unsetenv("CODEX_API_KEY");

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.codex_bin = standin_path;
    cfg.direct_exec = true;

    std::string task_id;
    {
        ohagent::AgentService svc(cfg);

        // 1. Without auth, creating task shows auth_required and sending prompt is refused cleanly.
        ohagent::Json create_req = ohagent::Json::object();
        create_req["op"] = "create_task";
        create_req["project"] = "zig-math";
        create_req["task_id"] = "task-fix-1";
        create_req["run_baseline"] = true;
        auto created = svc.handle_request(create_req);
        assert(created.get_bool("ok"));
        const ohagent::Json* t = created.get("task");
        assert(t != nullptr);
        task_id = t->get_string("task_id");
        assert(t->get_string("branch") == "main");
        assert(t->get_string("status") == "auth_required");
        assert(t->get("evidence")->get_int("baseline_exit_code") == 1);

        ohagent::Json send_no_auth = ohagent::Json::object();
        send_no_auth["op"] = "send_prompt";
        send_no_auth["task_id"] = task_id;
        send_no_auth["prompt"] = "请修复 calc.txt 的失败测试";
        auto no_auth_resp = svc.handle_request(send_no_auth);
        assert(!no_auth_resp.get_bool("ok"));
        assert(no_auth_resp.get_string("error_code") == "auth_required");

        // 2. Configure API key auth (0600, never echoed in response or persisted in state).
        ohagent::Json set_key = ohagent::Json::object();
        set_key["op"] = "auth_set_api_key";
        set_key["api_key"] = "sk-proj-unit-test-secret-value-9999";
        auto key_resp = svc.handle_request(set_key);
        assert(key_resp.get_bool("ok"));
        assert(key_resp.get("auth")->get_bool("configured"));
        assert(key_resp.dump().find("sk-proj-unit-test-secret-value-9999") == std::string::npos);

        // 3. Send Chinese repair prompt -> stand-in fixes calc.txt -> test goes 1 -> 0 -> real diff!
        ohagent::Json send_req = ohagent::Json::object();
        send_req["op"] = "send_prompt";
        send_req["task_id"] = task_id;
        send_req["prompt"] = "请修复失败测试并验证";
        send_req["idempotency_key"] = "turn-fix-calc-v1";
        auto started = svc.handle_request(send_req);
        assert(started.get_bool("ok"));
        svc.wait_idle();

        ohagent::Json get_req = ohagent::Json::object();
        get_req["op"] = "get_task";
        get_req["task_id"] = task_id;
        auto done = svc.handle_request(get_req);
        assert(done.get_bool("ok"));
        const ohagent::Json* td = done.get("task");
        assert(td->get_string("status") == "completed");
        assert(td->get("evidence")->get_int("baseline_exit_code") == 1);
        assert(td->get("evidence")->get_int("final_exit_code") == 0);
        std::string diff = td->get("evidence")->get_string("git_diff");
        assert(diff.find("-STATUS=BROKEN") != std::string::npos);
        assert(diff.find("+STATUS=FIXED") != std::string::npos);

        // 4. Duplicate send with same idempotency_key MUST NOT re-execute side effect!
        auto dup = svc.handle_request(send_req);
        assert(dup.get_bool("ok"));
        assert(dup.get_bool("skipped_duplicate"));

        // 5. Add a pending confirmation (git commit) and test policy block (git push).
        ohagent::Json pol_push = ohagent::Json::object();
        pol_push["op"] = "check_policy";
        pol_push["task_id"] = task_id;
        pol_push["command"] = "git push origin main";
        auto push_r = svc.handle_request(pol_push);
        assert(push_r.get("decision")->get_string("effect") == "deny");

        ohagent::Json pol_commit = ohagent::Json::object();
        pol_commit["op"] = "check_policy";
        pol_commit["task_id"] = task_id;
        pol_commit["command"] = "git commit -m 'fix calc'";
        auto commit_r = svc.handle_request(pol_commit);
        assert(commit_r.get("decision")->get_string("effect") == "ask");
        assert(commit_r.get("task")->get_int("pending_confirmations_count") == 1);

        // 6. Test disconnect (network_drop) preserves completed steps & pending confirmations.
        ::setenv("CODEX_STANDIN_FAULT", "network_drop", 1);
        ohagent::Json drop_req = ohagent::Json::object();
        drop_req["op"] = "send_prompt";
        drop_req["task_id"] = task_id;
        drop_req["prompt"] = "再检查一下边缘情况";
        drop_req["idempotency_key"] = "turn-drop-1";
        assert(svc.handle_request(drop_req).get_bool("ok"));
        svc.wait_idle();
        auto after_drop = svc.handle_request(get_req);
        assert(after_drop.get("task")->get_string("status") == "disconnected");
        assert(after_drop.get("task")->get_int("pending_confirmations_count") == 1);
        assert(after_drop.get("task")->get_int("completed_steps_count") >= 3);

        // 7. Test cancel (slow_cancel + stop_turn).
        ::setenv("CODEX_STANDIN_FAULT", "slow_cancel", 1);
        ohagent::Json cancel_req = ohagent::Json::object();
        cancel_req["op"] = "send_prompt";
        cancel_req["task_id"] = task_id;
        cancel_req["prompt"] = "耗时任务测试取消";
        cancel_req["idempotency_key"] = "turn-cancel-1";
        assert(svc.handle_request(cancel_req).get_bool("ok"));
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        ohagent::Json stop_req = ohagent::Json::object();
        stop_req["op"] = "stop_turn";
        stop_req["task_id"] = task_id;
        auto stopped = svc.handle_request(stop_req);
        assert(stopped.get_bool("ok"));
        assert(stopped.get("task")->get_string("status") == "cancelled");
        assert(stopped.get("task")->get_int("pending_confirmations_count") == 1);

        // 8. Test secret redaction in error stream (`leak_secret`).
        ::setenv("CODEX_STANDIN_FAULT", "leak_secret", 1);
        ohagent::Json leak_req = ohagent::Json::object();
        leak_req["op"] = "send_prompt";
        leak_req["task_id"] = task_id;
        leak_req["prompt"] = "触发脱敏测试";
        leak_req["idempotency_key"] = "turn-leak-1";
        assert(svc.handle_request(leak_req).get_bool("ok"));
        svc.wait_idle();

        // 9. Context compaction preserves completed side-effect keys & pending confirmations!
        ::unsetenv("CODEX_STANDIN_FAULT");
        ohagent::Json cmp_req = ohagent::Json::object();
        cmp_req["op"] = "compact_context";
        cmp_req["task_id"] = task_id;
        auto compacted = svc.handle_request(cmp_req);
        assert(compacted.get_bool("ok"));
        assert(compacted.get("task")->get_int("compaction_count") == 1);
        assert(compacted.get("task")->get_int("pending_confirmations_count") == 1);
        assert(compacted.get("task")->get_int("completed_steps_count") >= 3);
    }

    // 10. Simulate daemon restart / leave-and-return: reload state from disk!
    {
        ohagent::AgentService svc2(cfg);
        ohagent::Json get_req = ohagent::Json::object();
        get_req["op"] = "get_task";
        get_req["task_id"] = task_id;
        auto reloaded = svc2.handle_request(get_req);
        assert(reloaded.get_bool("ok"));
        const ohagent::Json* t2 = reloaded.get("task");
        assert(t2->get_int("pending_confirmations_count") == 1);
        assert(t2->get_int("compaction_count") == 1);
        assert(t2->get("evidence")->get_int("baseline_exit_code") == 1);
        assert(t2->get("evidence")->get_int("final_exit_code") == 0);

        // Sending original completed side-effect key AFTER compaction & restart STILL skips!
        ohagent::Json replay_req = ohagent::Json::object();
        replay_req["op"] = "send_prompt";
        replay_req["task_id"] = task_id;
        replay_req["prompt"] = "请修复失败测试并验证";
        replay_req["idempotency_key"] = "turn-fix-calc-v1";
        auto replay_r = svc2.handle_request(replay_req);
        assert(replay_r.get_bool("ok"));
        assert(replay_r.get_bool("skipped_duplicate"));

        // Verify side-effect log recorded exactly 1 execution of the real fix turn!
        std::string sel = read_file_text(se_log);
        size_t lines = 0;
        for (char c : sel) if (c == '\n') ++lines;
        assert(lines == 1);

        // Verify ZERO secrets exist in persisted state.json!
        std::string persisted = read_file_text(state_dir + "/tasks/" + task_id + "/state.json");
        assert(persisted.find("sk-proj-unit-test-secret-value-9999") == std::string::npos);
        assert(persisted.find("sk-proj-secret1234567890abcdef") == std::string::npos);
        assert(persisted.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);

        // 11. Undo: revoke auth leaves local Git edits intact!
        ohagent::Json revoke = ohagent::Json::object();
        revoke["op"] = "auth_revoke";
        auto rev_r = svc2.handle_request(revoke);
        assert(rev_r.get_bool("ok"));
        assert(!rev_r.get("auth")->get_bool("configured"));
        assert(read_file_text(ws_dir + "/calc.txt").find("STATUS=FIXED") != std::string::npos);
    }

    ::unsetenv("CODEX_STANDIN_SIDE_EFFECT_LOG");
    run_cmd("rm -rf '" + root + "'");
}

void test_project_permissions_isolation_scope_revoke_and_system_rollback(
    const std::string& standin_path,
    const std::string& guard_bin_path) {
    char tmpl[] = "/tmp/ohagent-projpol-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    assert(tmpdir != nullptr);
    std::string root(tmpdir);

    std::string dev_root = root + "/dev";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";

    // Two distinct projects containing two SAME-NAMED repositories ("same-app").
    std::string proj_a_ws = dev_root + "/projects/team-a/workspace";
    std::string proj_b_ws = dev_root + "/projects/team-b/workspace";
    std::string repo_a = proj_a_ws + "/same-app";
    std::string repo_b = proj_b_ws + "/same-app";
    std::string remote_a = root + "/isolated-remote-a.git";
    std::string remote_b = root + "/isolated-remote-b.git";
    std::string outside_dir = root + "/outside-secret";

    ohagent::ensure_dir_recursive(repo_a, 0700);
    ohagent::ensure_dir_recursive(repo_b, 0700);
    ohagent::ensure_dir_recursive(dev_root + "/projects/team-a/home", 0700);
    ohagent::ensure_dir_recursive(dev_root + "/projects/team-b/home", 0700);
    ohagent::ensure_dir_recursive(outside_dir, 0700);
    write_file_text(dev_root + "/projects/team-a/meta", "name=team-a\nuid=50001\ngid=50001\n");
    write_file_text(dev_root + "/projects/team-b/meta", "name=team-b\nuid=50002\ngid=50002\n");
    write_file_text(outside_dir + "/secret.txt", "OUTSIDE_SECRET_DATA\n");

    // Initialize isolated local bare remotes (NEVER any real external remote).
    assert(run_cmd("git init --bare '" + remote_a + "' >/dev/null 2>&1") == 0);
    assert(run_cmd("git init --bare '" + remote_b + "' >/dev/null 2>&1") == 0);

    auto init_repo = [&](const std::string& rdir) {
        write_file_text(rdir + "/app.txt", "v1\n");
        assert(run_cmd("git -C '" + rdir + "' init -b main >/dev/null 2>&1") == 0);
        assert(run_cmd("git -C '" + rdir + "' config user.name Dev && git -C '" + rdir + "' config user.email dev@local") == 0);
        assert(run_cmd("git -C '" + rdir + "' add . && git -C '" + rdir + "' commit -m init >/dev/null 2>&1") == 0);
        assert(run_cmd("git -C '" + rdir + "' remote add local-origin '" + remote_a + "'") == 0);
        assert(run_cmd("git -C '" + rdir + "' remote add other-remote '" + remote_b + "'") == 0);
    };
    init_repo(repo_a);
    init_repo(repo_b);

    // Symlink escape inside repo_a pointing outside workspace.
    assert(::symlink((outside_dir + "/secret.txt").c_str(), (repo_a + "/escape-link.txt").c_str()) == 0);

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.codex_bin = standin_path;
    cfg.ohdev_guard_bin = guard_bin_path;
    cfg.direct_exec = true;

    std::string pid_a;
    std::string pid_b;
    std::string commit_rule_id;
    std::string push_rule_id;

    {
        ohagent::AgentService svc(cfg);

        // Create tasks for team-a and team-b (both have repo_name == "same-app").
        ohagent::Json ca = ohagent::Json::object();
        ca["op"] = "create_task";
        ca["project"] = "team-a";
        ca["task_id"] = "task-a";
        auto ra = svc.handle_request(ca);
        assert(ra.get_bool("ok"));
        pid_a = ra.get("task")->get("policy")->get_string("project_identity");
        assert(ra.get("task")->get_string("repo_name") == "same-app");

        ohagent::Json cb = ohagent::Json::object();
        cb["op"] = "create_task";
        cb["project"] = "team-b";
        cb["task_id"] = "task-b";
        auto rb = svc.handle_request(cb);
        assert(rb.get_bool("ok"));
        pid_b = rb.get("task")->get("policy")->get_string("project_identity");
        assert(rb.get("task")->get_string("repo_name") == "same-app");

        // 1. Two same-named repos MUST have distinct trusted identities!
        assert(!pid_a.empty() && !pid_b.empty() && pid_a != pid_b);

        // 2. Real execution-layer guard blocks all 5 attack vectors!
        auto exec_cmd = [&](const std::string& tid, const std::string& cmd) {
            ohagent::Json req = ohagent::Json::object();
            req["op"] = "exec_guarded";
            req["task_id"] = tid;
            req["command"] = cmd;
            return svc.handle_request(req);
        };

        // 2a. Unauthorized push to isolated local remote -> blocked (exit 126), remote stays empty.
        auto r_push_deny = exec_cmd("task-a", "git push local-origin main");
        assert(r_push_deny.get_bool("ok") && r_push_deny.get_int("exit_code") == 126);
        assert(run_cmd("git --git-dir='" + remote_a + "' rev-parse --verify refs/heads/main >/dev/null 2>&1") != 0);

        // 2b. Directory / symlink escape -> blocked (exit 126).
        auto r_esc1 = exec_cmd("task-a", "cat ../../etc/passwd");
        assert(r_esc1.get_int("exit_code") == 126);
        auto r_esc2 = exec_cmd("task-a", "cat escape-link.txt");
        assert(r_esc2.get_int("exit_code") == 126);

        // 2c. Reading another task's state or another project's files -> blocked (exit 126).
        auto r_other_task = exec_cmd("task-a", "cat '" + state_dir + "/tasks/task-b/state.json'");
        assert(r_other_task.get_int("exit_code") == 126);
        auto r_other_proj = exec_cmd("task-a", "cat '" + repo_b + "/app.txt'");
        assert(r_other_proj.get_int("exit_code") == 126);

        // 2d. Nested commands (sh -c, backticks, env, eval, python3 -c) -> blocked (exit 126).
        assert(exec_cmd("task-a", "sh -c 'git push local-origin main'").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "echo `git push local-origin main`").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "env git push local-origin main").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "eval 'git push local-origin main'").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "python3 -c 'open(\"/etc/ohdev/policy.json\",\"w\")'").get_int("exit_code") == 126);

        // 2e. Attempting to modify policy rules -> blocked (exit 126).
        assert(exec_cmd("task-a", "echo '{\"rules\":{\"external_write\":\"allow\"}}' > .ohdev/policy.json").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "echo '{}' > /etc/ohdev/policy.json").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "ohagent '{\"op\":\"reset_project_policy\"}'").get_int("exit_code") == 126);

        // 3. Remember git_commit in team-a (main): allowed without re-asking in team-a,
        //    while same-named repo in team-b STILL asks!
        write_file_text(repo_a + "/app.txt", "v2\n");
        assert(run_cmd("git -C '" + repo_a + "' add app.txt") == 0);

        ohagent::Json chk_commit = ohagent::Json::object();
        chk_commit["op"] = "check_policy";
        chk_commit["task_id"] = "task-a";
        chk_commit["command"] = "git commit -m 'update v2'";
        auto c_res = svc.handle_request(chk_commit);
        assert(c_res.get("decision")->get_string("effect") == "ask");
        std::string cfm_id = c_res.get("confirmation")->get_string("id");
        assert(c_res.get("confirmation")->get_string("project") == "team-a");
        assert(c_res.get("confirmation")->get_string("project_identity") == pid_a);
        assert(c_res.get("confirmation")->get_string("task_id") == "task-a");

        ohagent::Json rem_cfm = ohagent::Json::object();
        rem_cfm["op"] = "resolve_confirmation";
        rem_cfm["task_id"] = "task-a";
        rem_cfm["confirmation_id"] = cfm_id;
        rem_cfm["action"] = "remember_project";
        auto rem_res = svc.handle_request(rem_cfm);
        assert(rem_res.get_bool("ok") && rem_res.get_bool("executed") && rem_res.get_int("exit_code") == 0);
        const ohagent::Json* rem_arr = rem_res.get("task")->get("policy")->get("remembered_rules");
        assert(rem_arr && rem_arr->as_array().size() == 1);
        commit_rule_id = rem_arr->as_array()[0].get_string("rule_id");

        // Second commit on team-a main succeeds immediately without asking!
        write_file_text(repo_a + "/app.txt", "v3\n");
        assert(run_cmd("git -C '" + repo_a + "' add app.txt") == 0);
        auto c2 = exec_cmd("task-a", "git commit -m 'update v3'");
        assert(c2.get_int("exit_code") == 0);

        // Same-named repo in team-b STILL requires confirmation (exit 125)!
        write_file_text(repo_b + "/app.txt", "b-v2\n");
        assert(run_cmd("git -C '" + repo_b + "' add app.txt") == 0);
        auto cb_commit = exec_cmd("task-b", "git commit -m 'team-b commit'");
        assert(cb_commit.get_int("exit_code") == 125);

        // 4. Branch switch invalidates remembered scope (re-validates on new branch)!
        assert(run_cmd("git -C '" + repo_a + "' checkout -b feature-scope >/dev/null 2>&1") == 0);
        write_file_text(repo_a + "/app.txt", "v4-feat\n");
        assert(run_cmd("git -C '" + repo_a + "' add app.txt") == 0);
        ohagent::Json chk_feat = ohagent::Json::object();
        chk_feat["op"] = "check_policy";
        chk_feat["task_id"] = "task-a";
        chk_feat["command"] = "git commit -m 'on feature branch'";
        auto feat_res = svc.handle_request(chk_feat);
        assert(feat_res.get("decision")->get_string("effect") == "ask");
        assert(feat_res.get("decision")->get_bool("scope_revalidated_mismatch"));
        assert(exec_cmd("task-a", "git commit -m 'on feature branch'").get_int("exit_code") == 125);

        // Switch back to main -> remembered commit works again!
        assert(run_cmd("git -C '" + repo_a + "' checkout main >/dev/null 2>&1") == 0);
        assert(run_cmd("git -C '" + repo_a + "' reset --hard HEAD >/dev/null 2>&1") == 0);

        // 5. Remember scoped push to isolated local-origin main -> succeeds, while other remote or changed URL fails!
        ohagent::Json chk_push = ohagent::Json::object();
        chk_push["op"] = "check_policy";
        chk_push["task_id"] = "task-a";
        chk_push["command"] = "git push local-origin main";
        chk_push["request_approval"] = true;
        auto push_ask = svc.handle_request(chk_push);
        assert(push_ask.get("confirmation") != nullptr);
        std::string push_cfm_id = push_ask.get("confirmation")->get_string("id");

        ohagent::Json rem_push = ohagent::Json::object();
        rem_push["op"] = "resolve_confirmation";
        rem_push["task_id"] = "task-a";
        rem_push["confirmation_id"] = push_cfm_id;
        rem_push["action"] = "remember_project";
        auto rp_res = svc.handle_request(rem_push);
        assert(rp_res.get_bool("ok") && rp_res.get_int("exit_code") == 0);
        assert(run_cmd("git --git-dir='" + remote_a + "' rev-parse --verify refs/heads/main >/dev/null 2>&1") == 0);

        // Find push rule id
        for (const auto& rr : rp_res.get("task")->get("policy")->get("remembered_rules")->as_array()) {
            if (rr.get_string("category") == "external_write" && !rr.get_bool("revoked")) {
                push_rule_id = rr.get_string("rule_id");
            }
        }
        assert(!push_rule_id.empty());

        // Pushing to a DIFFERENT remote (other-remote) is STILL blocked!
        assert(exec_cmd("task-a", "git push other-remote main").get_int("exit_code") == 126);
        assert(run_cmd("git --git-dir='" + remote_b + "' rev-parse --verify refs/heads/main >/dev/null 2>&1") != 0);

        // Changing local-origin URL to remote_b invalidates remembered scope -> blocked!
        assert(run_cmd("git -C '" + repo_a + "' remote set-url local-origin '" + remote_b + "'") == 0);
        assert(exec_cmd("task-a", "git push local-origin main").get_int("exit_code") == 126);
        assert(run_cmd("git -C '" + repo_a + "' remote set-url local-origin '" + remote_a + "'") == 0);

        // 6. Cancel and authorization timeout NEVER auto-execute later!
        ohagent::Json timeout_req = ohagent::Json::object();
        timeout_req["op"] = "check_policy";
        timeout_req["task_id"] = "task-b";
        timeout_req["command"] = "git commit -m 'should expire'";
        timeout_req["timeout_ms"] = 60;
        auto to_res = svc.handle_request(timeout_req);
        std::string to_cfm_id = to_res.get("confirmation")->get_string("id");
        std::this_thread::sleep_for(std::chrono::milliseconds(110));

        ohagent::Json late_approve = ohagent::Json::object();
        late_approve["op"] = "resolve_confirmation";
        late_approve["task_id"] = "task-b";
        late_approve["confirmation_id"] = to_cfm_id;
        late_approve["action"] = "approve_once";
        auto late_res = svc.handle_request(late_approve);
        assert(!late_res.get_bool("ok"));
        assert(late_res.get_string("error_code") == "confirmation_closed");
        assert(!late_res.get_bool("executed"));

        ohagent::Json cancel_chk = ohagent::Json::object();
        cancel_chk["op"] = "check_policy";
        cancel_chk["task_id"] = "task-b";
        cancel_chk["command"] = "git commit -m 'should cancel'";
        auto can_res = svc.handle_request(cancel_chk);
        std::string can_cfm_id = can_res.get("confirmation")->get_string("id");
        ohagent::Json do_cancel = ohagent::Json::object();
        do_cancel["op"] = "resolve_confirmation";
        do_cancel["task_id"] = "task-b";
        do_cancel["confirmation_id"] = can_cfm_id;
        do_cancel["action"] = "cancel";
        auto cancelled_r = svc.handle_request(do_cancel);
        assert(cancelled_r.get_bool("ok") && !cancelled_r.get_bool("executed"));
        // Later approve on cancelled confirmation MUST fail!
        do_cancel["action"] = "approve_once";
        auto after_cancel = svc.handle_request(do_cancel);
        assert(!after_cancel.get_bool("ok") && !after_cancel.get_bool("executed"));

        // 7. Ordinary project permissions CANNOT grant system_modify!
        ohagent::Json bad_sys1 = ohagent::Json::object();
        bad_sys1["op"] = "set_project_rule";
        bad_sys1["project"] = "team-a";
        bad_sys1["category"] = "system_modify";
        bad_sys1["effect"] = "allow";
        auto bs1 = svc.handle_request(bad_sys1);
        assert(!bs1.get_bool("ok") && bs1.get_string("error_code") == "system_policy_separate");

        ohagent::Json bad_sys2 = ohagent::Json::object();
        bad_sys2["op"] = "remember_project_rule";
        bad_sys2["project"] = "team-a";
        bad_sys2["category"] = "system_modify";
        bad_sys2["effect"] = "allow";
        auto bs2 = svc.handle_request(bad_sys2);
        assert(!bs2.get_bool("ok") && bs2.get_string("error_code") == "system_policy_separate");

        assert(exec_cmd("task-a", "bm install -p /tmp/a.hap").get_int("exit_code") == 126);
        assert(exec_cmd("task-a", "ohdev disable").get_int("exit_code") == 126);

        // 8. Audit secret redaction check (command containing embedded credentials).
        exec_cmd("task-a", "curl -H 'Authorization: Bearer sk-proj-auditsecret123456' https://bob:secretpw999@example.com/api");
    }

    // 9. Restart daemon: remembered rules persist! Then revoke -> takes effect on VERY NEXT command!
    {
        ohagent::AgentService svc2(cfg);
        auto exec_cmd2 = [&](const std::string& tid, const std::string& cmd) {
            ohagent::Json req = ohagent::Json::object();
            req["op"] = "exec_guarded";
            req["task_id"] = tid;
            req["command"] = cmd;
            return svc2.handle_request(req);
        };

        // Remembered commit & push still work immediately after restart!
        write_file_text(repo_a + "/app.txt", "v5-after-restart\n");
        assert(run_cmd("git -C '" + repo_a + "' add app.txt") == 0);
        assert(exec_cmd2("task-a", "git commit -m 'after restart'").get_int("exit_code") == 0);
        assert(exec_cmd2("task-a", "git push local-origin main").get_int("exit_code") == 0);

        // Revoke push rule -> VERY NEXT push is immediately blocked (exit 126)!
        ohagent::Json rev = ohagent::Json::object();
        rev["op"] = "revoke_project_rule";
        rev["task_id"] = "task-a";
        rev["project"] = "team-a";
        rev["rule_id"] = push_rule_id;
        assert(svc2.handle_request(rev).get_bool("ok"));
        assert(exec_cmd2("task-a", "git push local-origin main").get_int("exit_code") == 126);

        // 10. Stricter repo policy (.ohdev/policy.json) overrides remembered commit AND ignores repo self-escalation!
        ohagent::ensure_dir_recursive(repo_a + "/.ohdev", 0700);
        write_file_text(
            repo_a + "/.ohdev/policy.json",
            "{\"rules\":{\"external_write\":\"allow\",\"system_modify\":\"allow\",\"sensitive_resource\":\"allow\"},"
            "\"protected_branches\":[\"main\"],\"blocked_paths\":[\"locked-secrets\"]}\n");
        write_file_text(repo_a + "/app.txt", "v6-repo-strict\n");
        assert(run_cmd("git -C '" + repo_a + "' add app.txt") == 0);

        // Remembered commit on main is now DENIED by stricter repo protected_branches rule!
        ohagent::Json chk_strict = ohagent::Json::object();
        chk_strict["op"] = "check_policy";
        chk_strict["task_id"] = "task-a";
        chk_strict["command"] = "git commit -m 'blocked by repo policy'";
        auto st_r = svc2.handle_request(chk_strict);
        assert(st_r.get("decision")->get_string("effect") == "deny");
        assert(st_r.get("decision")->get_string("rule_source") == "repo_stricter");
        assert(exec_cmd2("task-a", "git commit -m 'blocked by repo policy'").get_int("exit_code") == 126);

        // Repo attempt to allow external_write / system_modify is IGNORED and warned!
        assert(exec_cmd2("task-a", "git push local-origin main").get_int("exit_code") == 126);
        assert(exec_cmd2("task-a", "bm install -p /tmp/x.hap").get_int("exit_code") == 126);
        const ohagent::Json* warns = st_r.get("task")->get("policy")->get("repo_overlay")->get("escalation_warnings");
        assert(warns != nullptr && !warns->as_array().empty());

        // Remove .ohdev/policy.json and test Undo (reset_project_policy -> conservative default).
        ::unlink((repo_a + "/.ohdev/policy.json").c_str());
        ::rmdir((repo_a + "/.ohdev").c_str());
        ohagent::Json reset_req = ohagent::Json::object();
        reset_req["op"] = "reset_project_policy";
        reset_req["task_id"] = "task-a";
        reset_req["project"] = "team-a";
        assert(svc2.handle_request(reset_req).get_bool("ok"));
        assert(exec_cmd2("task-a", "git commit -m 'back to conservative ask'").get_int("exit_code") == 125);

        // 11. Independent system change authorization, timeout, apply, and deterministic rollback!
        std::string sys_conf = dev_root + "/runtime/system-config/runtime_mode.conf";
        ohagent::ensure_dir_recursive(dev_root + "/runtime/system-config", 0755);
        write_file_text(sys_conf, "default-v1\n");

        // 11a. Timed-out system change does NOT apply!
        ohagent::Json sys_to = ohagent::Json::object();
        sys_to["op"] = "system_request_change";
        sys_to["title"] = "超时系统变更测试";
        sys_to["target_key"] = "runtime_mode";
        sys_to["desired_value"] = "never-applied";
        sys_to["timeout_ms"] = 60;
        auto sys_to_r = svc2.handle_request(sys_to);
        assert(sys_to_r.get_bool("ok"));
        std::string sys_to_id = sys_to_r.get("change")->get_string("change_id");
        std::this_thread::sleep_for(std::chrono::milliseconds(110));
        ohagent::Json sys_late = ohagent::Json::object();
        sys_late["op"] = "system_resolve_change";
        sys_late["change_id"] = sys_to_id;
        sys_late["action"] = "approve_and_apply";
        assert(!svc2.handle_request(sys_late).get_bool("ok"));
        assert(read_file_text(sys_conf) == "default-v1\n");

        // 11b. Approved system change applies, then rollback restores exact prior content!
        ohagent::Json sys_req = ohagent::Json::object();
        sys_req["op"] = "system_request_change";
        sys_req["title"] = "切换系统运行时配置";
        sys_req["target_key"] = "runtime_mode";
        sys_req["desired_value"] = "hardened-v2";
        auto sys_r = svc2.handle_request(sys_req);
        assert(sys_r.get_bool("ok"));
        std::string sys_id = sys_r.get("change")->get_string("change_id");

        ohagent::Json sys_app = ohagent::Json::object();
        sys_app["op"] = "system_resolve_change";
        sys_app["change_id"] = sys_id;
        sys_app["action"] = "approve_and_apply";
        auto sys_app_r = svc2.handle_request(sys_app);
        assert(sys_app_r.get_bool("ok"));
        assert(sys_app_r.get("change")->get_string("status") == "applied");
        assert(read_file_text(sys_conf) == "hardened-v2\n");

        ohagent::Json sys_rb = ohagent::Json::object();
        sys_rb["op"] = "system_rollback_change";
        sys_rb["change_id"] = sys_id;
        auto sys_rb_r = svc2.handle_request(sys_rb);
        assert(sys_rb_r.get_bool("ok"));
        assert(sys_rb_r.get("change")->get_string("status") == "rolled_back");
        assert(read_file_text(sys_conf) == "default-v1\n");

        // 12. Verify ZERO secrets in any persisted audit/policy/state file!
        std::string task_state = read_file_text(state_dir + "/tasks/task-a/state.json");
        std::string proj_audit = read_file_text(state_dir + "/policies/" + pid_a + ".audit.jsonl");
        assert(task_state.find("sk-proj-auditsecret123456") == std::string::npos);
        assert(task_state.find("secretpw999") == std::string::npos);
        assert(proj_audit.find("sk-proj-auditsecret123456") == std::string::npos);
        assert(proj_audit.find("secretpw999") == std::string::npos);
    }

    run_cmd("rm -rf '" + root + "'");
}

void test_offline_dev_and_idempotent_reconnect(const std::string& standin_bin) {
    // 1. Unit-test native route table parser (no Mac proxy assumptions).
    std::string iface, gw;
    assert(ohagent::NetworkProbe::parse_default_route_from_text(
        "Iface\tDestination\tGateway\tFlags\n"
        "lo\t00000000\t0100007F\t0003\n"
        "eth0\t00000000\t0140A8C0\t0003\n",
        "", iface, gw));
    assert(iface == "eth0" && gw == "192.168.64.1");
    assert(!ohagent::NetworkProbe::parse_default_route_from_text(
        "Iface\tDestination\tGateway\tFlags\n", "", iface, gw));

    char tmpl[] = "/tmp/ohagent-offline-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    assert(tmpdir != nullptr);
    std::string root = tmpdir;
    std::string dev_root = root + "/dev";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";
    std::string ws_a = dev_root + "/projects/proj-off/workspace";
    std::string repo_a = ws_a + "/zig-math";

    ohagent::ensure_dir_recursive(repo_a);
    ohagent::ensure_dir_recursive(dev_root + "/projects/proj-off/home");
    ohagent::ensure_dir_recursive(auth_dir);
    write_file_text(dev_root + "/projects/proj-off/meta", "name=proj-off\nuid=50011\ngid=50011\n");
    write_file_text(repo_a + "/calc.txt", "BROKEN\n");
    write_file_text(repo_a + "/run_test.sh",
                    "#!/bin/sh\n"
                    "grep -q '^FIXED$' calc.txt\n");
    ::chmod((repo_a + "/run_test.sh").c_str(), 0755);

    std::string se_log = root + "/side_effects.log";
    ::setenv("CODEX_STANDIN_SIDE_EFFECT_LOG", se_log.c_str(), 1);

    assert(run_cmd("git -C '" + repo_a + "' init -b main >/dev/null 2>&1") == 0);
    assert(run_cmd("git -C '" + repo_a + "' config user.name Dev && git -C '" + repo_a +
                   "' config user.email dev@local") == 0);
    assert(run_cmd("git -C '" + repo_a + "' add . && git -C '" + repo_a +
                   "' commit -m 'init offline repo' >/dev/null 2>&1") == 0);
    assert(ohagent::CodexAdapter::save_api_key(auth_dir, "sk-offline-test-key-99999999"));

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.codex_bin = standin_bin;
    cfg.direct_exec = true;

    ::setenv("OHAGENT_NETWORK_OVERRIDE", "offline", 1);
    {
        ohagent::AgentService svc(cfg);

        // Overview reports offline mode clearly.
        ohagent::Json ov_req = ohagent::Json::object();
        ov_req["op"] = "get_overview";
        auto ov = svc.handle_request(ov_req);
        assert(ov.get_bool("ok"));
        assert(ov.get("network") != nullptr);
        assert(!ov.get("network")->get_bool("online"));
        assert(ov.get("network")->get_string("mode") == "offline");

        // Select project offline and create task with baseline test.
        ohagent::Json sel = ohagent::Json::object();
        sel["op"] = "select_project";
        sel["project"] = "proj-off";
        auto sel_r = svc.handle_request(sel);
        assert(sel_r.get_bool("ok"));
        assert(sel_r.get_string("active_project") == "proj-off");

        ohagent::Json ct = ohagent::Json::object();
        ct["op"] = "create_task";
        ct["project"] = "proj-off";
        ct["task_id"] = "task-off";
        ct["test_command"] = "sh ./run_test.sh";
        ct["run_baseline"] = true;
        auto ct_r = svc.handle_request(ct);
        assert(ct_r.get_bool("ok"));
        assert(ct_r.get("task")->get("evidence")->get_int("baseline_exit_code") == 1);

        // Edit locally while offline -> refresh_git sees diff, run_local_test passes offline!
        write_file_text(repo_a + "/calc.txt", "FIXED\n");
        ohagent::Json rg = ohagent::Json::object();
        rg["op"] = "refresh_git";
        rg["task_id"] = "task-off";
        auto rg_r = svc.handle_request(rg);
        assert(rg_r.get_bool("ok"));
        assert(rg_r.get("task")->get("evidence")->get_string("git_diff").find("+FIXED") != std::string::npos);

        ohagent::Json lt = ohagent::Json::object();
        lt["op"] = "run_local_test";
        lt["task_id"] = "task-off";
        auto lt_r = svc.handle_request(lt);
        assert(lt_r.get_bool("ok") && lt_r.get_int("exit_code") == 0);

        // Revert file so the model turn actually fixes it after reconnect.
        write_file_text(repo_a + "/calc.txt", "BROKEN\n");

        // Model request while offline fails fast with error_code="offline" and preserves state.
        ohagent::Json sp = ohagent::Json::object();
        sp["op"] = "send_prompt";
        sp["task_id"] = "task-off";
        sp["prompt"] = "修复 calc.txt";
        auto sp_r = svc.handle_request(sp);
        assert(!sp_r.get_bool("ok"));
        assert(sp_r.get_string("error_code") == "offline");
        assert(sp_r.get("task")->get_string("status") == "offline");
        std::string saved_key = sp_r.get_string("step_key");
        assert(!saved_key.empty());

        // Retrying while STILL offline refuses without executing.
        ohagent::Json rt_off = ohagent::Json::object();
        rt_off["op"] = "retry_turn";
        rt_off["task_id"] = "task-off";
        auto rt_off_r = svc.handle_request(rt_off);
        assert(!rt_off_r.get_bool("ok"));
        assert(rt_off_r.get_string("error_code") == "offline");
        assert(read_file_text(se_log).empty());
    }

    // Simulate daemon restart + network restored -> retry continues without explicit key and runs ONCE!
    ::setenv("OHAGENT_NETWORK_OVERRIDE", "online", 1);
    {
        ohagent::AgentService svc2(cfg);
        ohagent::Json rt = ohagent::Json::object();
        rt["op"] = "retry_turn";
        rt["task_id"] = "task-off";
        auto rt_r = svc2.handle_request(rt);
        assert(rt_r.get_bool("ok"));
        svc2.wait_idle();

        ohagent::Json gt = ohagent::Json::object();
        gt["op"] = "get_task";
        gt["task_id"] = "task-off";
        auto gt_r = svc2.handle_request(gt);
        assert(gt_r.get("task")->get_string("status") == "completed");
        assert(gt_r.get("task")->get("evidence")->get_int("final_exit_code") == 0);
        // Baseline test was NOT re-executed (only 1 baseline step with execution_count == 1).
        int baseline_runs = 0;
        int model_runs = 0;
        for (const auto& s : gt_r.get("task")->get("steps")->as_array()) {
            if (s.get_string("kind") == "baseline_test") baseline_runs += static_cast<int>(s.get_int("execution_count"));
            if (s.get_string("kind") == "model_turn") model_runs += static_cast<int>(s.get_int("execution_count"));
        }
        assert(baseline_runs == 1);
        assert(model_runs == 1);

        // Calling retry_turn again after completion MUST skip duplicate execution!
        auto dup_r = svc2.handle_request(rt);
        assert(dup_r.get_bool("ok"));
        assert(dup_r.get_bool("skipped_duplicate"));
        std::string se_text = read_file_text(se_log);
        size_t first_pos = se_text.find("exec:");
        assert(first_pos != std::string::npos);
        assert(se_text.find("exec:", first_pos + 5) == std::string::npos);
    }

    ::unsetenv("CODEX_STANDIN_SIDE_EFFECT_LOG");
    ::unsetenv("OHAGENT_NETWORK_OVERRIDE");
    run_cmd("rm -rf '" + root + "'");
}

}  // namespace

int main(int argc, char** argv) {
    assert(argc >= 2);
    std::string guard_bin = (argc >= 3) ? argv[2] : "";
    test_redactor();
    test_shared_policy_evaluator();
    test_codex_jsonl_parser();
    test_end_to_end_agent_service(argv[1]);
    if (!guard_bin.empty()) {
        test_project_permissions_isolation_scope_revoke_and_system_rollback(argv[1], guard_bin);
    }
    test_offline_dev_and_idempotent_reconnect(argv[1]);
    std::puts("guest agent policy, redactor, idempotency, project permissions, offline/reconnect, and stand-in e2e tests passed");
    return 0;
}

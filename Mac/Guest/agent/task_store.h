#ifndef OHAGENT_TASK_STORE_H
#define OHAGENT_TASK_STORE_H

#include "agent_policy.h"
#include "coordinator.h"
#include "json.h"
#include "redactor.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

inline int64_t epoch_ms() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

inline std::string fnv1a_hex(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return std::string(buf);
}

inline bool ensure_dir_recursive(const std::string& path, mode_t mode = 0755) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = (slash == std::string::npos) ? path.substr(i) : path.substr(i, slash - i);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur.push_back('/');
            cur += part;
            if (::mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

inline bool atomic_write_file(const std::string& path, const std::string& content, mode_t mode = 0644) {
    std::string tmp = path + ".tmp." + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    const char* p = content.data();
    size_t left = content.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        p += n;
        left -= static_cast<size_t>(n);
    }
    ::fsync(fd);
    ::fchmod(fd, mode);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

struct StepRecord {
    std::string step_id;
    std::string idempotency_key;
    std::string kind;    // baseline_test | model_turn | command | file_change | verify_test | confirm_action
    std::string title;
    std::string command;
    std::string status;  // pending | running | completed | failed | cancelled | interrupted | pending_confirmation
    int exit_code = -1;
    std::string output;
    std::string raw_error;
    int64_t elapsed_ms = 0;
    bool side_effect = false;
    int execution_count = 0;
    int64_t updated_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["step_id"] = step_id;
        j["idempotency_key"] = idempotency_key;
        j["kind"] = kind;
        j["title"] = Redactor::redact(title);
        j["command"] = Redactor::redact(command);
        j["status"] = status;
        j["exit_code"] = exit_code;
        j["output"] = Redactor::redact(output);
        j["raw_error"] = Redactor::redact(raw_error);
        j["elapsed_ms"] = elapsed_ms;
        j["side_effect"] = side_effect;
        j["execution_count"] = execution_count;
        j["updated_at"] = updated_at;
        return j;
    }

    static StepRecord from_json(const Json& j) {
        StepRecord s;
        s.step_id = j.get_string("step_id");
        s.idempotency_key = j.get_string("idempotency_key");
        s.kind = j.get_string("kind");
        s.title = j.get_string("title");
        s.command = j.get_string("command");
        s.status = j.get_string("status", "pending");
        s.exit_code = static_cast<int>(j.get_int("exit_code", -1));
        s.output = j.get_string("output");
        s.raw_error = j.get_string("raw_error");
        s.elapsed_ms = j.get_int("elapsed_ms", 0);
        s.side_effect = j.get_bool("side_effect", false);
        s.execution_count = static_cast<int>(j.get_int("execution_count", 0));
        s.updated_at = j.get_int("updated_at", 0);
        return s;
    }
};

struct PendingConfirmation {
    std::string id;
    std::string idempotency_key;
    std::string project;
    std::string project_identity;
    std::string task_id;
    std::string category;
    std::string category_zh;
    std::string command;
    std::string scope;
    std::string scope_branch;
    std::string scope_target;
    std::string scope_workspace;
    std::string reason;
    bool rememberable = true;
    std::string status = "pending";  // pending | approved_once | remembered | rejected | cancelled | expired
    int64_t created_at = 0;
    int64_t expires_at = 0;
    int64_t resolved_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["id"] = id;
        j["idempotency_key"] = idempotency_key;
        j["project"] = project;
        j["project_identity"] = project_identity;
        j["task_id"] = task_id;
        j["category"] = category;
        j["category_zh"] = category_zh;
        j["command"] = Redactor::redact(command);
        j["scope"] = Redactor::redact(scope);
        j["scope_branch"] = scope_branch;
        j["scope_target"] = Redactor::redact(scope_target);
        j["scope_workspace"] = scope_workspace;
        j["reason"] = Redactor::redact(reason);
        j["rememberable"] = rememberable;
        j["status"] = status;
        j["created_at"] = created_at;
        j["expires_at"] = expires_at;
        j["resolved_at"] = resolved_at;
        return j;
    }

    static PendingConfirmation from_json(const Json& j) {
        PendingConfirmation c;
        c.id = j.get_string("id");
        c.idempotency_key = j.get_string("idempotency_key");
        c.project = j.get_string("project");
        c.project_identity = j.get_string("project_identity");
        c.task_id = j.get_string("task_id");
        c.category = j.get_string("category");
        c.category_zh = j.get_string("category_zh");
        c.command = j.get_string("command");
        c.scope = j.get_string("scope");
        c.scope_branch = j.get_string("scope_branch");
        c.scope_target = j.get_string("scope_target");
        c.scope_workspace = j.get_string("scope_workspace");
        c.reason = j.get_string("reason");
        c.rememberable = j.get_bool("rememberable", true);
        c.status = j.get_string("status", "pending");
        c.created_at = j.get_int("created_at", 0);
        c.expires_at = j.get_int("expires_at", 0);
        c.resolved_at = j.get_int("resolved_at", 0);
        return c;
    }
};

struct ChatMessage {
    int64_t seq = 0;
    std::string role;    // user | assistant | progress | command | error | policy | compaction
    std::string title;
    std::string text;
    std::string raw_error;
    int exit_code = -1;
    int64_t timestamp_ms = 0;

    Json to_json() const {
        Json j = Json::object();
        j["seq"] = seq;
        j["role"] = role;
        j["title"] = Redactor::redact(title);
        j["text"] = Redactor::redact(text);
        j["raw_error"] = Redactor::redact(raw_error);
        j["exit_code"] = exit_code;
        j["timestamp_ms"] = timestamp_ms;
        return j;
    }

    static ChatMessage from_json(const Json& j) {
        ChatMessage m;
        m.seq = j.get_int("seq", 0);
        m.role = j.get_string("role");
        m.title = j.get_string("title");
        m.text = j.get_string("text");
        m.raw_error = j.get_string("raw_error");
        m.exit_code = static_cast<int>(j.get_int("exit_code", -1));
        m.timestamp_ms = j.get_int("timestamp_ms", 0);
        return m;
    }
};

struct ExecutionEvidence {
    std::string test_command;
    int baseline_exit_code = -1;
    std::string baseline_output;
    int final_exit_code = -1;
    std::string final_output;
    std::string git_diff;
    std::string git_status;
    int device_uid = -1;
    std::string device_arch;
    std::string workspace_path;
    std::string engine_name = "codex";
    std::string engine_version;
    std::string codex_thread_id;
    int commands_run = 0;
    int64_t elapsed_ms = 0;

    Json to_json() const {
        Json j = Json::object();
        j["test_command"] = Redactor::redact(test_command);
        j["baseline_exit_code"] = baseline_exit_code;
        j["baseline_output"] = Redactor::redact(baseline_output);
        j["final_exit_code"] = final_exit_code;
        j["final_output"] = Redactor::redact(final_output);
        j["git_diff"] = Redactor::redact(git_diff);
        j["git_status"] = Redactor::redact(git_status);
        j["device_uid"] = device_uid;
        j["device_arch"] = device_arch;
        j["workspace_path"] = workspace_path;
        j["engine_name"] = engine_name;
        j["engine_version"] = engine_version;
        j["codex_thread_id"] = codex_thread_id;
        j["commands_run"] = commands_run;
        j["elapsed_ms"] = elapsed_ms;
        return j;
    }

    static ExecutionEvidence from_json(const Json& j) {
        ExecutionEvidence e;
        e.test_command = j.get_string("test_command");
        e.baseline_exit_code = static_cast<int>(j.get_int("baseline_exit_code", -1));
        e.baseline_output = j.get_string("baseline_output");
        e.final_exit_code = static_cast<int>(j.get_int("final_exit_code", -1));
        e.final_output = j.get_string("final_output");
        e.git_diff = j.get_string("git_diff");
        e.git_status = j.get_string("git_status");
        e.device_uid = static_cast<int>(j.get_int("device_uid", -1));
        e.device_arch = j.get_string("device_arch");
        e.workspace_path = j.get_string("workspace_path");
        e.engine_name = j.get_string("engine_name", "codex");
        e.engine_version = j.get_string("engine_version");
        e.codex_thread_id = j.get_string("codex_thread_id");
        e.commands_run = static_cast<int>(j.get_int("commands_run", 0));
        e.elapsed_ms = j.get_int("elapsed_ms", 0);
        return e;
    }
};

struct SelectionHandoffRecord {
    std::string turn_id;
    std::string draft_id;
    std::string instruction;
    std::string control_id;
    std::string control_label;
    std::string source_file;
    int source_line = 0;
    std::string orientation;
    int viewport_w = 0;
    int viewport_h = 0;
    int sel_x = 0;
    int sel_y = 0;
    int sel_w = 0;
    int sel_h = 0;
    std::string base_release;
    std::string base_stable;
    std::string candidate_release;
    std::string kept_release;
    std::string trial_status;  // running|building_candidate|candidate_ready|kept|rolled_back|failed|stale_version|disconnected|cancelled|interrupted
    std::string snapshot_dir;
    std::string turn_diff;
    std::string build_output;
    std::string error_message;
    int test_exit_code = -1;
    int64_t updated_at = 0;

    bool active() const { return !turn_id.empty() && !trial_status.empty(); }

    Json to_json() const {
        Json j = Json::object();
        j["turn_id"] = turn_id;
        j["draft_id"] = draft_id;
        j["instruction"] = Redactor::redact(instruction);
        j["control_id"] = control_id;
        j["control_label"] = control_label;
        j["source_file"] = source_file;
        j["source_line"] = source_line;
        j["orientation"] = orientation;
        j["viewport_w"] = viewport_w;
        j["viewport_h"] = viewport_h;
        j["sel_x"] = sel_x;
        j["sel_y"] = sel_y;
        j["sel_w"] = sel_w;
        j["sel_h"] = sel_h;
        j["base_release"] = base_release;
        j["base_stable"] = base_stable;
        j["candidate_release"] = candidate_release;
        j["kept_release"] = kept_release;
        j["trial_status"] = trial_status;
        j["snapshot_dir"] = snapshot_dir;
        j["turn_diff"] = Redactor::redact(turn_diff);
        j["build_output"] = Redactor::redact(build_output);
        j["error_message"] = Redactor::redact(error_message);
        j["test_exit_code"] = test_exit_code;
        j["updated_at"] = updated_at;
        return j;
    }

    static SelectionHandoffRecord from_json(const Json& j) {
        SelectionHandoffRecord r;
        r.turn_id = j.get_string("turn_id");
        r.draft_id = j.get_string("draft_id");
        r.instruction = j.get_string("instruction");
        r.control_id = j.get_string("control_id");
        r.control_label = j.get_string("control_label");
        r.source_file = j.get_string("source_file");
        r.source_line = static_cast<int>(j.get_int("source_line", 0));
        r.orientation = j.get_string("orientation");
        r.viewport_w = static_cast<int>(j.get_int("viewport_w", 0));
        r.viewport_h = static_cast<int>(j.get_int("viewport_h", 0));
        r.sel_x = static_cast<int>(j.get_int("sel_x", 0));
        r.sel_y = static_cast<int>(j.get_int("sel_y", 0));
        r.sel_w = static_cast<int>(j.get_int("sel_w", 0));
        r.sel_h = static_cast<int>(j.get_int("sel_h", 0));
        r.base_release = j.get_string("base_release");
        r.base_stable = j.get_string("base_stable");
        r.candidate_release = j.get_string("candidate_release");
        r.kept_release = j.get_string("kept_release");
        r.trial_status = j.get_string("trial_status");
        r.snapshot_dir = j.get_string("snapshot_dir");
        r.turn_diff = j.get_string("turn_diff");
        r.build_output = j.get_string("build_output");
        r.error_message = j.get_string("error_message");
        r.test_exit_code = static_cast<int>(j.get_int("test_exit_code", -1));
        r.updated_at = j.get_int("updated_at", 0);
        return r;
    }
};

struct QueuedRound {
    std::string round_key;
    std::string prompt;
    std::string model;
    bool skip_baseline = false;
    int64_t enqueued_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["round_key"] = round_key;
        j["prompt"] = Redactor::redact(prompt);
        j["model"] = model;
        j["skip_baseline"] = skip_baseline;
        j["enqueued_at"] = enqueued_at;
        return j;
    }

    static QueuedRound from_json(const Json& j) {
        QueuedRound q;
        if (!j.is_object()) return q;
        q.round_key = j.get_string("round_key");
        q.prompt = j.get_string("prompt");
        q.model = j.get_string("model");
        q.skip_baseline = j.get_bool("skip_baseline", false);
        q.enqueued_at = j.get_int("enqueued_at", 0);
        return q;
    }
};

struct TaskState {
    std::string task_id;
    std::string title;
    std::string project;
    std::string repo_name;
    std::string branch;
    std::string base_commit;
    std::string status = "idle";  // idle|running|paused_power|paused_suspend|paused_manual|waiting_confirm|waiting_conflict|waiting_handoff|completed|failed|cancelled|auth_required|disconnected|offline
    std::string last_error;
    std::string last_prompt;
    std::string last_turn_key;
    std::string compacted_summary;
    int compaction_count = 0;
    int64_t next_seq = 1;
    int64_t created_at = 0;
    int64_t updated_at = 0;

    // Power-aware & lock-screen scheduling state (separated from screen lock & system suspend)
    bool run_to_completion = false;
    bool draining_to_pause = false;
    std::string schedule_state = "active";  // active|draining_to_pause|paused_power|paused_suspend|paused_manual|completed|cancelled
    std::string active_phase = "none";      // none|baseline_test|model_turn|verify_test|build_candidate
    std::string pause_reason_code;          // battery_screen_locked|low_battery|thermal_limit|system_suspend|background_disabled|manual_pause
    std::string pause_reason;
    std::string resume_hint;
    int64_t paused_at = 0;
    int64_t resumed_count = 0;
    std::string resumed_by;
    std::vector<QueuedRound> queued_rounds;
    std::set<std::string> submitted_round_keys;

    // Parallel coordinator, isolated working copy, terminal, and structured recovery state
    bool coordinator_managed = false;
    bool isolated_workspace = false;
    std::string task_copy_id;
    std::string workspace_copy_dir;
    std::string task_branch;
    std::string goal;
    std::vector<std::string> decisions;
    std::vector<std::string> remaining_items;
    std::string waiting_reason;
    std::string terminal_id;
    std::string terminal_cwd;
    std::vector<TerminalEntry> terminal_history;
    std::vector<EvidenceHandoffRecord> attached_evidence;
    std::vector<std::string> modified_files;
    bool workspace_reconnected = false;
    int64_t last_interrupt_at = 0;
    int64_t replayed_commands_on_recovery = 0;

    PolicyConfig policy;
    ExecutionEvidence evidence;
    SelectionHandoffRecord active_handoff;
    std::vector<SelectionHandoffRecord> handoff_history;
    std::vector<StepRecord> steps;
    std::vector<ChatMessage> messages;
    std::vector<PendingConfirmation> pending_confirmations;
    std::vector<Json> audit_log;
    std::set<std::string> completed_side_effect_keys;

    void add_decision(const std::string& decision) {
        std::string safe = Redactor::redact(decision);
        if (safe.empty()) return;
        for (const auto& existing : decisions) {
            if (existing == safe) return;
        }
        decisions.push_back(std::move(safe));
        if (decisions.size() > 64) {
            decisions.erase(decisions.begin());
        }
    }

    void add_terminal_entry(const std::string& command, const std::string& cwd,
                            int exit_code, const std::string& output,
                            int64_t elapsed_ms, bool blocked = false) {
        TerminalEntry e;
        e.seq = static_cast<int64_t>(terminal_history.size()) + 1;
        e.command = Redactor::redact(command);
        e.cwd = cwd;
        e.exit_code = exit_code;
        e.output = Redactor::redact(output);
        e.elapsed_ms = elapsed_ms;
        e.timestamp_ms = epoch_ms();
        e.policy_blocked = blocked;
        terminal_history.push_back(std::move(e));
        if (terminal_history.size() > 80) {
            terminal_history.erase(terminal_history.begin());
        }
        updated_at = epoch_ms();
    }

    std::string compute_waiting_reason() const {
        if (!waiting_reason.empty()) return waiting_reason;
        if (draining_to_pause && !pause_reason.empty()) {
            return "正在收尾当前编译与测试，随后暂停：" + Redactor::redact(pause_reason);
        }
        if (status == "paused_power" || status == "paused_suspend" || status == "paused_manual") {
            std::string base = pause_reason.empty() ? "任务已暂停（检查点已保留）" : Redactor::redact(pause_reason);
            if (!resume_hint.empty()) base += " · 恢复方式：" + Redactor::redact(resume_hint);
            return base;
        }
        if (status == "waiting_confirm") {
            for (const auto& c : pending_confirmations) {
                if (c.status == "pending") {
                    return "等待人工授权确认：[" + c.category_zh + "] " + Redactor::redact(c.command);
                }
            }
            return "等待人工授权确认";
        }
        if (status == "waiting_conflict") return "同文件存在冲突改动，等待人工查看差异并选择保留方案";
        if (status == "waiting_handoff") return "跨项目证据转交等待人工确认权限、来源与范围";
        if (status == "auth_required") return "缺少 Codex 授权凭据，请配置后继续";
        if (status == "disconnected") return "会话意外中断，原工作区与已完成步骤已保留，等待人工确认恢复";
        if (status == "failed") {
            return last_error.empty() ? "任务执行失败，等待人工干预或重试" : ("执行失败：" + Redactor::redact(last_error));
        }
        return "";
    }

    bool needs_human_attention() const {
        return status == "waiting_confirm" || status == "waiting_conflict" ||
               status == "waiting_handoff" || status == "auth_required" ||
               status == "disconnected" || status == "failed" ||
               status == "paused_power" || status == "paused_suspend" ||
               status == "paused_manual" ||
               count_pending_confirmations() > 0;
    }

    bool has_round_key(const std::string& key) const {
        if (key.empty()) return false;
        if (completed_side_effect_keys.count(key) > 0) return true;
        if (submitted_round_keys.count(key) > 0) return true;
        for (const auto& q : queued_rounds) {
            if (q.round_key == key) return true;
        }
        return false;
    }

    std::vector<std::string> compute_remaining_items() const {
        std::vector<std::string> out = remaining_items;
        for (const auto& c : pending_confirmations) {
            if (c.status == "pending") {
                std::string item = "待确认授权 [" + c.category_zh + "]：" + Redactor::redact(c.command);
                if (std::find(out.begin(), out.end(), item) == out.end()) out.push_back(item);
            }
        }
        for (const auto& s : steps) {
            if (s.status == "interrupted" || s.status == "failed") {
                std::string item = "未完成步骤(" + s.status + ")：" + Redactor::redact(s.title);
                if (std::find(out.begin(), out.end(), item) == out.end()) out.push_back(item);
            }
        }
        if (status == "idle" && out.empty()) {
            out.push_back("等待启动或输入下一步指令");
        }
        return out;
    }

    std::string build_evidence_summary() const {
        std::ostringstream ss;
        ss << "分支 " << (task_branch.empty() ? branch : task_branch);
        if (evidence.baseline_exit_code >= 0 || evidence.final_exit_code >= 0) {
            ss << " · 测试退出码 " << evidence.baseline_exit_code << "->" << evidence.final_exit_code;
        }
        ss << " · 改动文件 " << modified_files.size() << " 个";
        if (!attached_evidence.empty()) {
            size_t shots = 0;
            for (const auto& h : attached_evidence) shots += h.screenshots.size();
            ss << " · 已交接证据 " << attached_evidence.size() << " 组(" << shots << " 张截图)";
        }
        if (!terminal_history.empty()) {
            ss << " · 独立终端命令 " << terminal_history.size() << " 条";
        }
        return Redactor::redact(ss.str());
    }

    Json build_recovery_brief() const {
        Json j = Json::object();
        j["goal"] = Redactor::redact(goal.empty() ? (last_prompt.empty() ? title : last_prompt) : goal);
        Json dec = Json::array();
        for (const auto& d : decisions) dec.push_back(Redactor::redact(d));
        j["decisions"] = std::move(dec);
        Json rem = Json::array();
        for (const auto& r : compute_remaining_items()) rem.push_back(Redactor::redact(r));
        j["remaining_items"] = std::move(rem);
        j["evidence_summary"] = build_evidence_summary();
        j["workspace_copy_dir"] = workspace_copy_dir;
        j["task_branch"] = task_branch.empty() ? branch : task_branch;
        j["workspace_reconnected"] = workspace_reconnected;
        j["auth_state_preserved"] = true;
        j["policy_summary"] = policy.build_summary_zh();
        j["remembered_rules_count"] = policy.active_remembered_count();
        j["pending_confirmations_count"] = count_pending_confirmations();
        j["completed_steps_count"] = count_completed_steps();
        j["replayed_commands_on_recovery"] = replayed_commands_on_recovery;
        j["schedule_state"] = schedule_state;
        j["pause_reason_code"] = pause_reason_code;
        j["pause_reason"] = Redactor::redact(pause_reason);
        j["resume_hint"] = Redactor::redact(resume_hint);
        j["run_to_completion"] = run_to_completion;
        j["queued_rounds_count"] = static_cast<int>(queued_rounds.size());
        return j;
    }

    bool has_completed_side_effect(const std::string& key) const {
        return completed_side_effect_keys.count(key) > 0;
    }

    bool has_pending_confirmation(const std::string& key) const {
        for (const auto& c : pending_confirmations) {
            if (c.status == "pending" && c.idempotency_key == key) return true;
        }
        return false;
    }

    int count_completed_steps() const {
        int n = 0;
        for (const auto& s : steps) {
            if (s.status == "completed") ++n;
        }
        return n;
    }

    int count_pending_confirmations() const {
        int n = 0;
        for (const auto& c : pending_confirmations) {
            if (c.status == "pending") ++n;
        }
        return n;
    }

    // Reserve a side-effectful step idempotently. Returns pointer to existing or newly created step,
    // and sets `already_done` true if it was already completed or is pending confirmation.
    StepRecord* begin_step(const std::string& idempotency_key,
                           const std::string& kind,
                           const std::string& title_text,
                           const std::string& command,
                           bool side_effect,
                           bool& skip_execution) {
        skip_execution = false;
        if (side_effect && has_completed_side_effect(idempotency_key)) {
            skip_execution = true;
            for (auto& s : steps) {
                if (s.idempotency_key == idempotency_key) return &s;
            }
            return nullptr;
        }
        if (side_effect && has_pending_confirmation(idempotency_key)) {
            skip_execution = true;
            for (auto& s : steps) {
                if (s.idempotency_key == idempotency_key) return &s;
            }
            return nullptr;
        }
        for (auto& s : steps) {
            if (s.idempotency_key == idempotency_key) {
                if (s.status == "completed" && side_effect) {
                    skip_execution = true;
                    return &s;
                }
                s.status = "running";
                s.execution_count += 1;
                s.updated_at = epoch_ms();
                return &s;
            }
        }
        StepRecord rec;
        rec.step_id = "step-" + std::to_string(steps.size() + 1);
        rec.idempotency_key = idempotency_key;
        rec.kind = kind;
        rec.title = title_text;
        rec.command = command;
        rec.status = "running";
        rec.side_effect = side_effect;
        rec.execution_count = 1;
        rec.updated_at = epoch_ms();
        steps.push_back(std::move(rec));
        return &steps.back();
    }

    void complete_step(const std::string& idempotency_key, int exit_code,
                       const std::string& output, int64_t elapsed_ms) {
        for (auto& s : steps) {
            if (s.idempotency_key == idempotency_key) {
                s.status = "completed";
                s.exit_code = exit_code;
                s.output = Redactor::redact(output);
                s.raw_error.clear();
                s.elapsed_ms = elapsed_ms;
                s.updated_at = epoch_ms();
                if (s.side_effect) completed_side_effect_keys.insert(idempotency_key);
                return;
            }
        }
    }

    void fail_step(const std::string& idempotency_key, const std::string& new_status,
                   int exit_code, const std::string& raw_error, int64_t elapsed_ms) {
        for (auto& s : steps) {
            if (s.idempotency_key == idempotency_key) {
                s.status = new_status;
                s.exit_code = exit_code;
                s.raw_error = Redactor::redact(raw_error);
                s.elapsed_ms = elapsed_ms;
                s.updated_at = epoch_ms();
                return;
            }
        }
    }

    void add_message(const std::string& role, const std::string& msg_title,
                     const std::string& text, const std::string& raw_err = "",
                     int exit_code = -1) {
        ChatMessage m;
        m.seq = next_seq++;
        m.role = role;
        m.title = Redactor::redact(msg_title);
        m.text = Redactor::redact(text);
        m.raw_error = Redactor::redact(raw_err);
        m.exit_code = exit_code;
        m.timestamp_ms = epoch_ms();
        messages.push_back(std::move(m));
        updated_at = m.timestamp_ms;
    }

    PendingConfirmation* add_pending_confirmation(const std::string& category,
                                                  const std::string& category_zh,
                                                  const std::string& command,
                                                  const std::string& reason,
                                                  const std::string& scope = "",
                                                  const std::string& scope_branch = "",
                                                  const std::string& scope_target = "",
                                                  int64_t timeout_ms = 120000) {
        std::string key = "confirm:" + fnv1a_hex(task_id + "|" + category + "|" + scope_branch +
                                                 "|" + scope_target + "|" + command);
        for (auto& existing : pending_confirmations) {
            if (existing.status == "pending" && existing.idempotency_key == key) {
                return &existing;
            }
        }
        ActionCategory cat = ActionCategory::SensitiveResource;
        bool can_remember = parse_category(category, cat) && is_project_configurable_category(cat);
        int64_t now = epoch_ms();
        PendingConfirmation pc;
        pc.id = "cfm-" + std::to_string(pending_confirmations.size() + 1);
        pc.idempotency_key = key;
        pc.project = project;
        pc.project_identity = policy.project_identity;
        pc.task_id = task_id;
        pc.category = category;
        pc.category_zh = category_zh;
        pc.command = Redactor::redact(command);
        pc.scope = Redactor::redact(scope.empty() ? policy.workspace_root : scope);
        pc.scope_branch = scope_branch.empty() ? branch : scope_branch;
        pc.scope_target = Redactor::redact(scope_target);
        pc.scope_workspace = policy.workspace_root;
        pc.reason = Redactor::redact(reason);
        pc.rememberable = can_remember;
        pc.status = "pending";
        pc.created_at = now;
        pc.expires_at = (timeout_ms > 0) ? (now + timeout_ms) : 0;
        pending_confirmations.push_back(std::move(pc));
        updated_at = now;
        return &pending_confirmations.back();
    }

    // Expire any pending confirmations past expires_at; expired confirmations can NEVER auto-execute.
    bool expire_pending_confirmations(std::vector<PendingConfirmation>& newly_expired) {
        int64_t now = epoch_ms();
        bool changed = false;
        for (auto& c : pending_confirmations) {
            if (c.status == "pending" && c.expires_at > 0 && now >= c.expires_at) {
                c.status = "expired";
                c.resolved_at = now;
                newly_expired.push_back(c);
                add_message("policy", "授权已超时（未自动执行）",
                            "[" + c.category_zh + "] 超时未确认，操作不会在稍后自动执行。",
                            c.command, -1);
                changed = true;
            }
        }
        if (changed && count_pending_confirmations() == 0 && status == "waiting_confirm") {
            status = "idle";
        }
        if (changed) updated_at = now;
        return changed;
    }

    // Compact verbose message stream while strictly preserving:
    // 1. All completed_side_effect_keys & completed steps (never re-executed)
    // 2. All pending_confirmations, remembered policy rules, and trusted project authorization state
    // 3. Structured recovery brief (goal, decisions, remaining items, evidence) & codex thread_id
    void compact_context(size_t keep_recent = 4) {
        size_t cut = (messages.size() > keep_recent) ? (messages.size() - keep_recent) : 0;
        std::ostringstream summary;
        if (!compacted_summary.empty()) {
            summary << compacted_summary << "\n";
        }
        std::string eff_goal = goal.empty() ? (last_prompt.empty() ? title : last_prompt) : goal;
        auto rem_items = compute_remaining_items();
        summary << "压缩轮次 #" << (compaction_count + 1)
                << "｜归档 " << cut << " 条消息"
                << "｜目标：" << eff_goal
                << "｜已做决定(" << decisions.size() << ")";
        if (!decisions.empty()) {
            summary << "：" << decisions.back();
        }
        summary << "｜剩余事项(" << rem_items.size() << ")";
        if (!rem_items.empty()) {
            summary << "：" << rem_items.front();
        }
        summary << "｜证据：" << build_evidence_summary()
                << "｜授权状态保留：记住规则=" << policy.active_remembered_count()
                << "，待确认=" << count_pending_confirmations()
                << "，策略=" << policy.build_summary_zh();
        if (evidence.baseline_exit_code >= 0 || evidence.final_exit_code >= 0) {
            summary << "｜测试退出码=" << evidence.baseline_exit_code
                    << "->" << evidence.final_exit_code;
        }
        compacted_summary = Redactor::redact(summary.str());
        if (cut > 0) {
            std::vector<ChatMessage> tail(messages.begin() + static_cast<ptrdiff_t>(cut), messages.end());
            messages = std::move(tail);
        }
        compaction_count += 1;
        add_message("compaction", "上下文已压缩（授权与恢复摘要完整保留）",
                    "已归档 " + std::to_string(cut) + " 条历史流式消息；完整保留目标、已做决定(" +
                        std::to_string(decisions.size()) + ")、剩余事项(" + std::to_string(rem_items.size()) +
                        ")、证据、项目授权规则(" + std::to_string(policy.active_remembered_count()) +
                        ")、已完成步骤(" + std::to_string(count_completed_steps()) + ")和待确认(" +
                        std::to_string(count_pending_confirmations()) + ")，不会重复执行有副作用的操作。");
    }

    // Recover cleanly after restart or forced interrupt: running steps become interrupted,
    // completed steps, pending confirmations, and workspace binding stay intact; zero old commands replayed.
    void recover_after_restart() {
        replayed_commands_on_recovery = 0;
        bool had_running = false;
        for (auto& s : steps) {
            if (s.status == "running") {
                s.status = "interrupted";
                if (s.raw_error.empty()) s.raw_error = "进程强制中断或重启，已保留先前完成的步骤与原工作区，旧命令不重发";
                s.updated_at = epoch_ms();
                had_running = true;
            }
        }
        if (status == "running" || had_running) {
            last_interrupt_at = epoch_ms();
            status = (count_pending_confirmations() > 0) ? "waiting_confirm" : "disconnected";
            if (last_error.empty()) {
                last_error = "会话在执行期间强制中断，已重连原工作区并保留目标、已做决定、剩余事项、证据与授权状态，旧命令未重发。";
            }
            waiting_reason = compute_waiting_reason();
            add_message("progress", "恢复现场（旧命令未重发）",
                        "重新加载任务并重连原工作区(" +
                            (workspace_copy_dir.empty() ? evidence.workspace_path : workspace_copy_dir) +
                            ")：已完成 " + std::to_string(count_completed_steps()) +
                            " 步，待确认 " + std::to_string(count_pending_confirmations()) +
                            " 项；未自动重放任何旧命令或副作用步骤。");
        }
        if (active_handoff.trial_status == "running" ||
            active_handoff.trial_status == "building_candidate") {
            active_handoff.trial_status = "interrupted";
            if (active_handoff.error_message.empty()) {
                active_handoff.error_message = "试用流程在执行期间中断，稳定版未被替换，恢复后不会重放修改。";
            }
            active_handoff.updated_at = epoch_ms();
        }
    }

    Json to_json() const {
        Json j = Json::object();
        j["task_id"] = task_id;
        j["title"] = Redactor::redact(title);
        j["project"] = project;
        j["repo_name"] = repo_name;
        j["branch"] = branch;
        j["base_commit"] = base_commit;
        j["status"] = status;
        j["last_error"] = Redactor::redact(last_error);
        j["last_prompt"] = Redactor::redact(last_prompt);
        j["last_turn_key"] = last_turn_key;
        j["compacted_summary"] = Redactor::redact(compacted_summary);
        j["compaction_count"] = compaction_count;
        j["next_seq"] = next_seq;
        j["created_at"] = created_at;
        j["updated_at"] = updated_at;
        j["completed_steps_count"] = count_completed_steps();
        j["pending_confirmations_count"] = count_pending_confirmations();
        j["run_to_completion"] = run_to_completion;
        j["draining_to_pause"] = draining_to_pause;
        j["schedule_state"] = schedule_state;
        j["active_phase"] = active_phase;
        j["pause_reason_code"] = pause_reason_code;
        j["pause_reason"] = Redactor::redact(pause_reason);
        j["resume_hint"] = Redactor::redact(resume_hint);
        j["paused_at"] = paused_at;
        j["resumed_count"] = resumed_count;
        j["resumed_by"] = resumed_by;
        j["queued_rounds_count"] = static_cast<int>(queued_rounds.size());
        Json qr_arr = Json::array();
        for (const auto& q : queued_rounds) qr_arr.push_back(q.to_json());
        j["queued_rounds"] = std::move(qr_arr);
        Json srk_arr = Json::array();
        for (const auto& k : submitted_round_keys) srk_arr.push_back(k);
        j["submitted_round_keys"] = std::move(srk_arr);
        j["coordinator_managed"] = coordinator_managed;
        j["isolated_workspace"] = isolated_workspace;
        j["task_copy_id"] = task_copy_id;
        j["workspace_copy_dir"] = workspace_copy_dir;
        j["task_branch"] = task_branch.empty() ? branch : task_branch;
        j["goal"] = Redactor::redact(goal);
        Json dec_arr = Json::array();
        for (const auto& d : decisions) dec_arr.push_back(Redactor::redact(d));
        j["decisions"] = std::move(dec_arr);
        Json rem_arr = Json::array();
        for (const auto& r : compute_remaining_items()) rem_arr.push_back(Redactor::redact(r));
        j["remaining_items"] = std::move(rem_arr);
        j["waiting_reason"] = Redactor::redact(compute_waiting_reason());
        j["needs_human"] = needs_human_attention();
        j["terminal_id"] = terminal_id;
        j["terminal_cwd"] = terminal_cwd;
        Json term_arr = Json::array();
        for (const auto& te : terminal_history) term_arr.push_back(te.to_json());
        j["terminal_history"] = std::move(term_arr);
        Json evh_arr = Json::array();
        for (const auto& eh : attached_evidence) evh_arr.push_back(eh.to_json());
        j["attached_evidence"] = std::move(evh_arr);
        Json mf_arr = Json::array();
        for (const auto& mf : modified_files) mf_arr.push_back(mf);
        j["modified_files"] = std::move(mf_arr);
        j["workspace_reconnected"] = workspace_reconnected;
        j["last_interrupt_at"] = last_interrupt_at;
        j["replayed_commands_on_recovery"] = replayed_commands_on_recovery;
        j["recovery_brief"] = build_recovery_brief();
        j["policy"] = policy.to_json();
        j["evidence"] = evidence.to_json();
        j["active_handoff"] = active_handoff.to_json();

        Json hh_arr = Json::array();
        for (const auto& h : handoff_history) hh_arr.push_back(h.to_json());
        j["handoff_history"] = std::move(hh_arr);

        Json steps_arr = Json::array();
        for (const auto& s : steps) steps_arr.push_back(s.to_json());
        j["steps"] = std::move(steps_arr);

        Json msgs_arr = Json::array();
        for (const auto& m : messages) msgs_arr.push_back(m.to_json());
        j["messages"] = std::move(msgs_arr);

        Json cfm_arr = Json::array();
        for (const auto& c : pending_confirmations) cfm_arr.push_back(c.to_json());
        j["pending_confirmations"] = std::move(cfm_arr);

        Json aud_arr = Json::array();
        for (const auto& a : audit_log) aud_arr.push_back(a);
        j["audit_log"] = std::move(aud_arr);

        Json keys_arr = Json::array();
        for (const auto& k : completed_side_effect_keys) keys_arr.push_back(k);
        j["completed_side_effect_keys"] = std::move(keys_arr);
        return j;
    }

    static bool from_json(const Json& j, TaskState& out) {
        if (!j.is_object()) return false;
        out = TaskState{};
        out.task_id = j.get_string("task_id");
        out.title = j.get_string("title");
        out.project = j.get_string("project");
        out.repo_name = j.get_string("repo_name");
        out.branch = j.get_string("branch", "main");
        out.base_commit = j.get_string("base_commit");
        out.status = j.get_string("status", "idle");
        out.last_error = j.get_string("last_error");
        out.last_prompt = j.get_string("last_prompt");
        out.last_turn_key = j.get_string("last_turn_key");
        out.compacted_summary = j.get_string("compacted_summary");
        out.compaction_count = static_cast<int>(j.get_int("compaction_count", 0));
        out.next_seq = j.get_int("next_seq", 1);
        out.created_at = j.get_int("created_at", 0);
        out.updated_at = j.get_int("updated_at", 0);
        out.run_to_completion = j.get_bool("run_to_completion", false);
        out.draining_to_pause = j.get_bool("draining_to_pause", false);
        out.schedule_state = j.get_string("schedule_state", "active");
        out.active_phase = j.get_string("active_phase", "none");
        out.pause_reason_code = j.get_string("pause_reason_code");
        out.pause_reason = j.get_string("pause_reason");
        out.resume_hint = j.get_string("resume_hint");
        out.paused_at = j.get_int("paused_at", 0);
        out.resumed_count = j.get_int("resumed_count", 0);
        out.resumed_by = j.get_string("resumed_by");
        if (const Json* arr = j.get("queued_rounds")) {
            for (const auto& item : arr->as_array()) {
                QueuedRound q = QueuedRound::from_json(item);
                if (!q.prompt.empty() || !q.round_key.empty()) out.queued_rounds.push_back(std::move(q));
            }
        }
        if (const Json* arr = j.get("submitted_round_keys")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) out.submitted_round_keys.insert(item.as_string());
            }
        }
        out.coordinator_managed = j.get_bool("coordinator_managed", false);
        out.isolated_workspace = j.get_bool("isolated_workspace", false);
        out.task_copy_id = j.get_string("task_copy_id");
        out.workspace_copy_dir = j.get_string("workspace_copy_dir");
        out.task_branch = j.get_string("task_branch");
        out.goal = j.get_string("goal");
        if (const Json* arr = j.get("decisions")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) out.decisions.push_back(item.as_string());
            }
        }
        if (const Json* arr = j.get("remaining_items")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) out.remaining_items.push_back(item.as_string());
            }
        }
        out.waiting_reason = j.get_string("waiting_reason");
        out.terminal_id = j.get_string("terminal_id");
        out.terminal_cwd = j.get_string("terminal_cwd");
        if (const Json* arr = j.get("terminal_history")) {
            for (const auto& item : arr->as_array()) out.terminal_history.push_back(TerminalEntry::from_json(item));
        }
        if (const Json* arr = j.get("attached_evidence")) {
            for (const auto& item : arr->as_array()) {
                EvidenceHandoffRecord eh = EvidenceHandoffRecord::from_json(item);
                if (!eh.handoff_id.empty()) out.attached_evidence.push_back(std::move(eh));
            }
        }
        if (const Json* arr = j.get("modified_files")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) out.modified_files.push_back(item.as_string());
            }
        }
        out.workspace_reconnected = j.get_bool("workspace_reconnected", false);
        out.last_interrupt_at = j.get_int("last_interrupt_at", 0);
        out.replayed_commands_on_recovery = j.get_int("replayed_commands_on_recovery", 0);
        if (const Json* p = j.get("policy")) PolicyConfig::from_json(*p, out.policy);
        if (const Json* e = j.get("evidence")) out.evidence = ExecutionEvidence::from_json(*e);
        if (const Json* h = j.get("active_handoff")) {
            if (h->is_object()) out.active_handoff = SelectionHandoffRecord::from_json(*h);
        }
        if (const Json* arr = j.get("handoff_history")) {
            for (const auto& item : arr->as_array()) {
                out.handoff_history.push_back(SelectionHandoffRecord::from_json(item));
            }
        }
        if (const Json* arr = j.get("steps")) {
            for (const auto& item : arr->as_array()) out.steps.push_back(StepRecord::from_json(item));
        }
        if (const Json* arr = j.get("messages")) {
            for (const auto& item : arr->as_array()) out.messages.push_back(ChatMessage::from_json(item));
        }
        if (const Json* arr = j.get("pending_confirmations")) {
            for (const auto& item : arr->as_array()) {
                out.pending_confirmations.push_back(PendingConfirmation::from_json(item));
            }
        }
        if (const Json* arr = j.get("audit_log")) {
            for (const auto& item : arr->as_array()) out.audit_log.push_back(item);
        }
        if (const Json* arr = j.get("completed_side_effect_keys")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) out.completed_side_effect_keys.insert(item.as_string());
            }
        }
        return !out.task_id.empty();
    }
};

class TaskStore {
public:
    explicit TaskStore(std::string root_dir) : root_dir_(std::move(root_dir)) {
        ensure_dir_recursive(root_dir_ + "/tasks", 0755);
    }

    std::string task_dir(const std::string& task_id) const {
        return root_dir_ + "/tasks/" + task_id;
    }

    std::string policy_dir(const std::string& task_id) const {
        return task_dir(task_id) + "/policy";
    }

    std::string policy_path(const std::string& task_id) const {
        return policy_dir(task_id) + "/policy.json";
    }

    std::string audit_path(const std::string& task_id) const {
        return task_dir(task_id) + "/audit.jsonl";
    }

    std::string snapshot_dir(const std::string& task_id, const std::string& turn_id) const {
        return task_dir(task_id) + "/snapshots/" + turn_id;
    }

    bool write_live_policy(const std::string& task_id, const PolicyConfig& policy) const {
        std::string pdir = policy_dir(task_id);
        if (!ensure_dir_recursive(pdir, 0755)) return false;
        return atomic_write_file(pdir + "/policy.json", policy.to_json().dump() + "\n", 0644);
    }

    bool save(const TaskState& state) const {
        std::string dir = task_dir(state.task_id);
        if (!ensure_dir_recursive(dir, 0755)) return false;
        if (!write_live_policy(state.task_id, state.policy)) {
            return false;
        }
        return atomic_write_file(dir + "/state.json", state.to_json().dump() + "\n", 0644);
    }

    bool load(const std::string& task_id, TaskState& out) const {
        std::ifstream in(task_dir(task_id) + "/state.json");
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json j;
        if (!Json::parse(ss.str(), j)) return false;
        return TaskState::from_json(j, out);
    }

    std::vector<TaskState> load_all() const {
        std::vector<TaskState> list;
        std::string tasks_root = root_dir_ + "/tasks";
        DIR* dir = ::opendir(tasks_root.c_str());
        if (!dir) return list;
        struct dirent* ent;
        while ((ent = ::readdir(dir)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            TaskState st;
            if (load(ent->d_name, st)) list.push_back(std::move(st));
        }
        ::closedir(dir);
        std::sort(list.begin(), list.end(), [](const TaskState& a, const TaskState& b) {
            return a.updated_at > b.updated_at;
        });
        return list;
    }

private:
    std::string root_dir_;
};

}  // namespace ohagent

#endif

#ifndef OHAGENT_COORDINATOR_H
#define OHAGENT_COORDINATOR_H

#include "agent_policy.h"
#include "json.h"
#include "redactor.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

inline int64_t coord_epoch_ms() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

inline std::string coord_fnv1a_hex(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return std::string(buf);
}

inline bool coord_atomic_write(const std::string& path, const std::string& content, mode_t mode = 0644) {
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

struct TerminalEntry {
    int64_t seq = 0;
    std::string command;
    std::string cwd;
    int exit_code = -1;
    std::string output;
    int64_t elapsed_ms = 0;
    int64_t timestamp_ms = 0;
    bool policy_blocked = false;

    Json to_json() const {
        Json j = Json::object();
        j["seq"] = seq;
        j["command"] = Redactor::redact(command);
        j["cwd"] = cwd;
        j["exit_code"] = exit_code;
        j["output"] = Redactor::redact(output);
        j["elapsed_ms"] = elapsed_ms;
        j["timestamp_ms"] = timestamp_ms;
        j["policy_blocked"] = policy_blocked;
        return j;
    }

    static TerminalEntry from_json(const Json& j) {
        TerminalEntry e;
        e.seq = j.get_int("seq", 0);
        e.command = j.get_string("command");
        e.cwd = j.get_string("cwd");
        e.exit_code = static_cast<int>(j.get_int("exit_code", -1));
        e.output = j.get_string("output");
        e.elapsed_ms = j.get_int("elapsed_ms", 0);
        e.timestamp_ms = j.get_int("timestamp_ms", 0);
        e.policy_blocked = j.get_bool("policy_blocked", false);
        return e;
    }
};

struct ScreenshotRef {
    std::string path;
    std::string caption;
    std::string sha256;
    bool selected = true;

    Json to_json() const {
        Json j = Json::object();
        j["path"] = Redactor::redact(path);
        j["caption"] = Redactor::redact(caption);
        j["sha256"] = sha256;
        j["selected"] = selected;
        return j;
    }

    static ScreenshotRef from_json(const Json& j) {
        ScreenshotRef r;
        if (j.is_string()) {
            r.path = j.as_string();
            r.selected = true;
            return r;
        }
        r.path = j.get_string("path");
        r.caption = j.get_string("caption");
        r.sha256 = j.get_string("sha256");
        r.selected = j.get_bool("selected", true);
        return r;
    }
};

struct EvidenceHandoffRecord {
    std::string handoff_id;
    std::string source_project;
    std::string source_project_identity;
    std::string source_task_id;
    std::string target_project;
    std::string target_project_identity;
    std::string target_task_id;
    bool cross_project = false;
    std::vector<ScreenshotRef> screenshots;
    std::vector<std::string> repro_steps;
    std::string version_branch;
    std::string version_commit;
    std::string version_release;
    std::string version_artifact_sha256;
    std::string summary;

    bool permission_ok = false;
    std::string permission_note;
    bool source_ok = false;
    std::string source_note;
    bool scope_ok = false;
    std::string scope_note;

    std::string status = "pending_approval";  // pending_approval | approved | rejected | denied
    std::string reason;
    int64_t created_at = 0;
    int64_t resolved_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["handoff_id"] = handoff_id;
        j["source_project"] = source_project;
        j["source_project_identity"] = source_project_identity;
        j["source_task_id"] = source_task_id;
        j["target_project"] = target_project;
        j["target_project_identity"] = target_project_identity;
        j["target_task_id"] = target_task_id;
        j["cross_project"] = cross_project;
        Json ss = Json::array();
        for (const auto& s : screenshots) {
            if (s.selected) ss.push_back(s.to_json());
        }
        j["screenshots"] = std::move(ss);
        Json rs = Json::array();
        for (const auto& step : repro_steps) rs.push_back(Redactor::redact(step));
        j["repro_steps"] = std::move(rs);
        Json ver = Json::object();
        ver["branch"] = version_branch;
        ver["commit"] = version_commit;
        ver["release"] = version_release;
        ver["artifact_sha256"] = version_artifact_sha256;
        j["version"] = std::move(ver);
        j["summary"] = Redactor::redact(summary);

        Json checks = Json::object();
        checks["permission_ok"] = permission_ok;
        checks["permission_note"] = Redactor::redact(permission_note);
        checks["source_ok"] = source_ok;
        checks["source_note"] = Redactor::redact(source_note);
        checks["scope_ok"] = scope_ok;
        checks["scope_note"] = Redactor::redact(scope_note);
        j["checks"] = std::move(checks);

        j["status"] = status;
        j["reason"] = Redactor::redact(reason);
        j["created_at"] = created_at;
        j["resolved_at"] = resolved_at;
        return j;
    }

    static EvidenceHandoffRecord from_json(const Json& j) {
        EvidenceHandoffRecord h;
        if (!j.is_object()) return h;
        h.handoff_id = j.get_string("handoff_id");
        h.source_project = j.get_string("source_project");
        h.source_project_identity = j.get_string("source_project_identity");
        h.source_task_id = j.get_string("source_task_id");
        h.target_project = j.get_string("target_project");
        h.target_project_identity = j.get_string("target_project_identity");
        h.target_task_id = j.get_string("target_task_id");
        h.cross_project = j.get_bool("cross_project", false);
        if (const Json* arr = j.get("screenshots")) {
            for (const auto& item : arr->as_array()) {
                ScreenshotRef ref = ScreenshotRef::from_json(item);
                if (ref.selected && !ref.path.empty()) h.screenshots.push_back(std::move(ref));
            }
        }
        if (const Json* arr = j.get("repro_steps")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    h.repro_steps.push_back(item.as_string());
                }
            }
        }
        if (const Json* ver = j.get("version")) {
            if (ver->is_object()) {
                h.version_branch = ver->get_string("branch");
                h.version_commit = ver->get_string("commit");
                h.version_release = ver->get_string("release");
                h.version_artifact_sha256 = ver->get_string("artifact_sha256");
            }
        }
        h.summary = j.get_string("summary");
        if (const Json* chk = j.get("checks")) {
            if (chk->is_object()) {
                h.permission_ok = chk->get_bool("permission_ok", false);
                h.permission_note = chk->get_string("permission_note");
                h.source_ok = chk->get_bool("source_ok", false);
                h.source_note = chk->get_string("source_note");
                h.scope_ok = chk->get_bool("scope_ok", false);
                h.scope_note = chk->get_string("scope_note");
            }
        }
        h.status = j.get_string("status", "pending_approval");
        h.reason = j.get_string("reason");
        h.created_at = j.get_int("created_at", 0);
        h.resolved_at = j.get_int("resolved_at", 0);
        return h;
    }
};

struct FileConflictRecord {
    std::string conflict_id;
    std::string project;
    std::string project_identity;
    std::string repo_name;
    std::string file_path;
    std::string task_a_id;
    std::string task_a_title;
    std::string task_a_branch;
    std::string task_b_id;      // sibling task_id or "primary_workspace"
    std::string task_b_title;
    std::string task_b_branch;
    std::string diff_a;
    std::string diff_b;
    std::string compare_diff;
    std::string status = "unresolved";  // unresolved | resolved_a | resolved_b | kept_separate
    std::string resolution_note;
    std::string backup_path;
    int64_t created_at = 0;
    int64_t resolved_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["conflict_id"] = conflict_id;
        j["project"] = project;
        j["project_identity"] = project_identity;
        j["repo_name"] = repo_name;
        j["file_path"] = file_path;
        j["task_a_id"] = task_a_id;
        j["task_a_title"] = Redactor::redact(task_a_title);
        j["task_a_branch"] = task_a_branch;
        j["task_b_id"] = task_b_id;
        j["task_b_title"] = Redactor::redact(task_b_title);
        j["task_b_branch"] = task_b_branch;
        j["diff_a"] = Redactor::redact(diff_a);
        j["diff_b"] = Redactor::redact(diff_b);
        j["compare_diff"] = Redactor::redact(compare_diff);
        j["status"] = status;
        j["resolution_note"] = Redactor::redact(resolution_note);
        j["backup_path"] = backup_path;
        j["created_at"] = created_at;
        j["resolved_at"] = resolved_at;
        return j;
    }

    static FileConflictRecord from_json(const Json& j) {
        FileConflictRecord c;
        if (!j.is_object()) return c;
        c.conflict_id = j.get_string("conflict_id");
        c.project = j.get_string("project");
        c.project_identity = j.get_string("project_identity");
        c.repo_name = j.get_string("repo_name");
        c.file_path = j.get_string("file_path");
        c.task_a_id = j.get_string("task_a_id");
        c.task_a_title = j.get_string("task_a_title");
        c.task_a_branch = j.get_string("task_a_branch");
        c.task_b_id = j.get_string("task_b_id");
        c.task_b_title = j.get_string("task_b_title");
        c.task_b_branch = j.get_string("task_b_branch");
        c.diff_a = j.get_string("diff_a");
        c.diff_b = j.get_string("diff_b");
        c.compare_diff = j.get_string("compare_diff");
        c.status = j.get_string("status", "unresolved");
        c.resolution_note = j.get_string("resolution_note");
        c.backup_path = j.get_string("backup_path");
        c.created_at = j.get_int("created_at", 0);
        c.resolved_at = j.get_int("resolved_at", 0);
        return c;
    }
};

struct CoordinatorMessage {
    int64_t seq = 0;
    std::string role;  // user | coordinator | handoff | conflict | system
    std::string title;
    std::string text;
    std::string related_task_id;
    int64_t timestamp_ms = 0;

    Json to_json() const {
        Json j = Json::object();
        j["seq"] = seq;
        j["role"] = role;
        j["title"] = Redactor::redact(title);
        j["text"] = Redactor::redact(text);
        j["related_task_id"] = related_task_id;
        j["timestamp_ms"] = timestamp_ms;
        return j;
    }

    static CoordinatorMessage from_json(const Json& j) {
        CoordinatorMessage m;
        m.seq = j.get_int("seq", 0);
        m.role = j.get_string("role");
        m.title = j.get_string("title");
        m.text = j.get_string("text");
        m.related_task_id = j.get_string("related_task_id");
        m.timestamp_ms = j.get_int("timestamp_ms", 0);
        return m;
    }
};

class UnifiedDiff {
public:
    static std::vector<std::string> split_lines(const std::string& text) {
        std::vector<std::string> out;
        if (text.empty()) return out;
        size_t pos = 0;
        while (pos < text.size()) {
            size_t nl = text.find('\n', pos);
            if (nl == std::string::npos) {
                out.push_back(text.substr(pos));
                break;
            }
            out.push_back(text.substr(pos, nl - pos));
            pos = nl + 1;
        }
        return out;
    }

    // Pure-C++ line-level unified diff (bounded to 400 lines per side so memory stays tiny).
    static std::string compute(const std::string& label_a,
                               const std::string& text_a,
                               const std::string& label_b,
                               const std::string& text_b) {
        if (text_a == text_b) return "";
        auto a = split_lines(text_a);
        auto b = split_lines(text_b);
        if (a.size() > 400) a.resize(400);
        if (b.size() > 400) b.resize(400);

        const size_t n = a.size();
        const size_t m = b.size();
        std::vector<std::vector<int>> dp(n + 1, std::vector<int>(m + 1, 0));
        for (size_t i = n; i-- > 0;) {
            for (size_t j = m; j-- > 0;) {
                if (a[i] == b[j]) {
                    dp[i][j] = dp[i + 1][j + 1] + 1;
                } else {
                    dp[i][j] = std::max(dp[i + 1][j], dp[i][j + 1]);
                }
            }
        }

        std::ostringstream out;
        out << "--- " << label_a << "\n";
        out << "+++ " << label_b << "\n";
        out << "@@ -1," << n << " +1," << m << " @@\n";
        size_t i = 0, j = 0;
        while (i < n && j < m) {
            if (a[i] == b[j]) {
                out << " " << a[i] << "\n";
                ++i;
                ++j;
            } else if (dp[i + 1][j] >= dp[i][j + 1]) {
                out << "-" << a[i] << "\n";
                ++i;
            } else {
                out << "+" << b[j] << "\n";
                ++j;
            }
        }
        while (i < n) {
            out << "-" << a[i++] << "\n";
        }
        while (j < m) {
            out << "+" << b[j++] << "\n";
        }
        return Redactor::redact(out.str());
    }
};

class EvidenceHandoffValidator {
public:
    static bool is_safe_evidence_path(const std::string& raw_path,
                                      const std::string& source_project_dir,
                                      std::string& reason_out) {
        if (raw_path.empty()) {
            reason_out = "截图路径为空";
            return false;
        }
        if (raw_path.find("..") != std::string::npos) {
            reason_out = "截图路径包含越界相对路径 (..): " + raw_path;
            return false;
        }
        if (SharedPolicyEvaluator::is_policy_or_rule_path(raw_path) ||
            raw_path.find("/auth/") != std::string::npos ||
            raw_path.find("auth.json") != std::string::npos ||
            raw_path.find("/run/codex-home") != std::string::npos ||
            raw_path.find("/etc/shadow") != std::string::npos ||
            raw_path.find("/root") == 0) {
            reason_out = "截图路径指向敏感或受保护目录，已拦截: " + raw_path;
            return false;
        }
        // Only allow image/evidence extensions or files under source project's app/preview/evidence or workspace.
        auto lower = raw_path;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        bool image_ext = (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".png") == 0) ||
                         (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".jpg") == 0) ||
                         (lower.size() >= 5 && lower.compare(lower.size() - 5, 5, ".jpeg") == 0) ||
                         (lower.size() >= 5 && lower.compare(lower.size() - 5, 5, ".webp") == 0);
        if (!image_ext) {
            reason_out = "仅允许转交选中的图片截图 (.png/.jpg/.webp): " + raw_path;
            return false;
        }
        if (!source_project_dir.empty() && raw_path[0] == '/') {
            std::string canonical_src = SharedPolicyEvaluator::canonical_path_or_self(source_project_dir);
            std::string canonical_path = SharedPolicyEvaluator::canonical_path_or_self(raw_path);
            bool within_project = SharedPolicyEvaluator::path_within(canonical_src, canonical_path);
            bool within_allowed_capture =
                SharedPolicyEvaluator::path_within("/data/local/tmp", canonical_path) ||
                SharedPolicyEvaluator::path_within("/app/preview", raw_path) ||
                SharedPolicyEvaluator::path_within("/workspace", raw_path);
            if (!within_project && !within_allowed_capture) {
                reason_out = "截图来源超出源项目允许范围: " + raw_path;
                return false;
            }
        }
        return true;
    }

    // Validate permission, source, and scope for an evidence handoff.
    // Returns true if validation passed (ready for attachment or explicit cross-project approval),
    // false if denied immediately on security/source/scope violation.
    static bool validate(EvidenceHandoffRecord& rec,
                         const std::string& source_project_dir,
                         const PolicyConfig& target_policy,
                         bool source_project_exists,
                         bool target_task_exists) {
        rec.cross_project = (rec.source_project_identity != rec.target_project_identity) ||
                            (rec.source_project != rec.target_project);

        // 1. Source validation
        if (!source_project_exists || rec.source_project.empty() || rec.source_project_identity.empty()) {
            rec.source_ok = false;
            rec.source_note = "来源项目或可信身份无效，已拒绝转交";
        } else {
            bool all_paths_ok = true;
            std::string bad_reason;
            for (const auto& s : rec.screenshots) {
                if (!s.selected) continue;
                if (!is_safe_evidence_path(s.path, source_project_dir, bad_reason)) {
                    all_paths_ok = false;
                    break;
                }
            }
            if (!all_paths_ok) {
                rec.source_ok = false;
                rec.source_note = bad_reason;
            } else {
                rec.source_ok = true;
                rec.source_note = "来源已校验：" + rec.source_project + " (" +
                                  rec.source_project_identity.substr(0, 14) + ")";
            }
        }

        // 2. Scope validation: must target an existing task, carry explicit selected items + version context.
        size_t selected_count = 0;
        for (const auto& s : rec.screenshots) {
            if (s.selected && !s.path.empty()) ++selected_count;
        }
        bool has_version = !rec.version_branch.empty() || !rec.version_commit.empty() ||
                           !rec.version_release.empty();
        if (!target_task_exists || rec.target_task_id.empty()) {
            rec.scope_ok = false;
            rec.scope_note = "目标任务不存在，拒绝无归属转交";
        } else if (selected_count == 0 && rec.repro_steps.empty()) {
            rec.scope_ok = false;
            rec.scope_note = "未选中任何截图或复现步骤，取消空转交";
        } else if (!has_version) {
            rec.scope_ok = false;
            rec.scope_note = "缺少版本信息（分支/提交/发行号），拒绝无版本证据转交";
        } else {
            rec.scope_ok = true;
            rec.scope_note = "范围已限定：仅转交 " + std::to_string(selected_count) +
                             " 张选中截图、" + std::to_string(rec.repro_steps.size()) +
                             " 条复现步骤与版本(" +
                             (!rec.version_release.empty() ? rec.version_release
                                                           : (rec.version_branch + "@" + rec.version_commit)) +
                             ") -> 任务 " + rec.target_task_id;
        }

        // 3. Permission validation
        PolicyEffect target_ro = target_policy.rule_for(ActionCategory::ReadOnly);
        if (target_ro == PolicyEffect::Deny) {
            rec.permission_ok = false;
            rec.permission_note = "目标项目策略禁止读取外部证据输入";
        } else if (rec.cross_project) {
            // Cross-project handoffs ALWAYS require explicit human confirmation after source/scope pass.
            rec.permission_ok = false;
            rec.permission_note = "跨项目转交 (" + rec.source_project + " -> " + rec.target_project +
                                  ") 需要人工批准权限后才可投递";
        } else {
            rec.permission_ok = true;
            rec.permission_note = "同项目可信身份一致，允许按任务投递选中证据";
        }

        if (!rec.source_ok || !rec.scope_ok || target_ro == PolicyEffect::Deny) {
            rec.status = "denied";
            rec.reason = !rec.source_ok ? rec.source_note
                       : (!rec.scope_ok ? rec.scope_note : rec.permission_note);
            return false;
        }
        if (rec.cross_project) {
            rec.status = "pending_approval";
            rec.reason = "跨项目转交已通过来源与范围校验，等待人工批准权限";
            return true;
        }
        rec.status = "approved";
        rec.reason = "同项目证据已校验权限、来源和范围，已投递至目标任务";
        return true;
    }
};

struct CoordinatorState {
    int64_t next_seq = 1;
    std::vector<std::string> dispatched_task_ids;
    std::vector<CoordinatorMessage> messages;
    std::vector<EvidenceHandoffRecord> handoffs;
    std::vector<FileConflictRecord> conflicts;

    void add_message(const std::string& role,
                     const std::string& title,
                     const std::string& text,
                     const std::string& related_task_id = "") {
        CoordinatorMessage m;
        m.seq = next_seq++;
        m.role = role;
        m.title = Redactor::redact(title);
        m.text = Redactor::redact(text);
        m.related_task_id = related_task_id;
        m.timestamp_ms = coord_epoch_ms();
        messages.push_back(std::move(m));
        if (messages.size() > 200) {
            messages.erase(messages.begin(), messages.begin() + static_cast<ptrdiff_t>(messages.size() - 200));
        }
    }

    void track_task(const std::string& task_id) {
        if (task_id.empty()) return;
        for (const auto& existing : dispatched_task_ids) {
            if (existing == task_id) return;
        }
        dispatched_task_ids.push_back(task_id);
    }

    int count_unresolved_conflicts() const {
        int n = 0;
        for (const auto& c : conflicts) {
            if (c.status == "unresolved") ++n;
        }
        return n;
    }

    int count_pending_handoffs() const {
        int n = 0;
        for (const auto& h : handoffs) {
            if (h.status == "pending_approval") ++n;
        }
        return n;
    }

    Json to_json() const {
        Json j = Json::object();
        j["version"] = 1;
        j["next_seq"] = next_seq;
        Json tids = Json::array();
        for (const auto& id : dispatched_task_ids) tids.push_back(id);
        j["dispatched_task_ids"] = std::move(tids);
        Json msgs = Json::array();
        for (const auto& m : messages) msgs.push_back(m.to_json());
        j["messages"] = std::move(msgs);
        Json hfs = Json::array();
        for (const auto& h : handoffs) hfs.push_back(h.to_json());
        j["handoffs"] = std::move(hfs);
        Json cfs = Json::array();
        for (const auto& c : conflicts) cfs.push_back(c.to_json());
        j["conflicts"] = std::move(cfs);
        return j;
    }

    static bool from_json(const Json& j, CoordinatorState& out) {
        if (!j.is_object()) return false;
        out = CoordinatorState{};
        out.next_seq = j.get_int("next_seq", 1);
        if (const Json* arr = j.get("dispatched_task_ids")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    out.dispatched_task_ids.push_back(item.as_string());
                }
            }
        }
        if (const Json* arr = j.get("messages")) {
            for (const auto& item : arr->as_array()) {
                out.messages.push_back(CoordinatorMessage::from_json(item));
            }
        }
        if (const Json* arr = j.get("handoffs")) {
            for (const auto& item : arr->as_array()) {
                EvidenceHandoffRecord h = EvidenceHandoffRecord::from_json(item);
                if (!h.handoff_id.empty()) out.handoffs.push_back(std::move(h));
            }
        }
        if (const Json* arr = j.get("conflicts")) {
            for (const auto& item : arr->as_array()) {
                FileConflictRecord c = FileConflictRecord::from_json(item);
                if (!c.conflict_id.empty()) out.conflicts.push_back(std::move(c));
            }
        }
        return true;
    }
};

class CoordinatorStore {
public:
    explicit CoordinatorStore(std::string state_dir) : state_dir_(std::move(state_dir)) {}

    std::string state_file() const { return state_dir_ + "/coordinator.json"; }
    std::string disabled_flag() const { return state_dir_ + "/coordinator.disabled"; }
    std::string backups_dir() const { return state_dir_ + "/conflict-backups"; }

    bool is_enabled() const {
        struct stat st {};
        return ::stat(disabled_flag().c_str(), &st) != 0;
    }

    bool set_enabled(bool enabled) const {
        if (enabled) {
            ::unlink(disabled_flag().c_str());
            return true;
        }
        return coord_atomic_write(disabled_flag(), "disabled\n", 0644);
    }

    bool save(const CoordinatorState& state) const {
        return coord_atomic_write(state_file(), state.to_json().dump() + "\n", 0644);
    }

    CoordinatorState load() const {
        CoordinatorState st;
        std::ifstream in(state_file());
        if (!in) return st;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json j;
        if (Json::parse(ss.str(), j)) {
            CoordinatorState::from_json(j, st);
        }
        return st;
    }

private:
    std::string state_dir_;
};

}  // namespace ohagent

#endif

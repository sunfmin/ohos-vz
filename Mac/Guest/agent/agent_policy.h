#ifndef OHAGENT_POLICY_H
#define OHAGENT_POLICY_H

#include "json.h"
#include "redactor.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace ohagent {

enum class ActionCategory {
    ReadOnly,
    LocalEditExec,
    GitCommit,
    ExternalWrite,
    SensitiveResource,
    SystemModify,
};

enum class PolicyEffect {
    Allow,
    Ask,
    Deny,
};

inline const char* category_name(ActionCategory c) {
    switch (c) {
        case ActionCategory::ReadOnly: return "read_only";
        case ActionCategory::LocalEditExec: return "local_edit_exec";
        case ActionCategory::GitCommit: return "git_commit";
        case ActionCategory::ExternalWrite: return "external_write";
        case ActionCategory::SensitiveResource: return "sensitive_resource";
        case ActionCategory::SystemModify: return "system_modify";
    }
    return "sensitive_resource";
}

inline bool parse_category(const std::string& s, ActionCategory& out) {
    if (s == "read_only") { out = ActionCategory::ReadOnly; return true; }
    if (s == "local_edit_exec") { out = ActionCategory::LocalEditExec; return true; }
    if (s == "git_commit") { out = ActionCategory::GitCommit; return true; }
    if (s == "external_write") { out = ActionCategory::ExternalWrite; return true; }
    if (s == "sensitive_resource") { out = ActionCategory::SensitiveResource; return true; }
    if (s == "system_modify") { out = ActionCategory::SystemModify; return true; }
    return false;
}

inline bool is_project_configurable_category(ActionCategory c) {
    return c == ActionCategory::ReadOnly ||
           c == ActionCategory::LocalEditExec ||
           c == ActionCategory::GitCommit ||
           c == ActionCategory::ExternalWrite;
}

inline const char* category_label_zh(ActionCategory c) {
    switch (c) {
        case ActionCategory::ReadOnly: return "只读检查";
        case ActionCategory::LocalEditExec: return "本地编辑与执行";
        case ActionCategory::GitCommit: return "本地 Git 提交";
        case ActionCategory::ExternalWrite: return "外部写入与推送";
        case ActionCategory::SensitiveResource: return "敏感资源与越界路径";
        case ActionCategory::SystemModify: return "系统与规则修改";
    }
    return "敏感资源与越界路径";
}

inline const char* effect_name(PolicyEffect e) {
    switch (e) {
        case PolicyEffect::Allow: return "allow";
        case PolicyEffect::Ask: return "ask";
        case PolicyEffect::Deny: return "deny";
    }
    return "deny";
}

inline PolicyEffect parse_effect(const std::string& s) {
    if (s == "allow") return PolicyEffect::Allow;
    if (s == "ask") return PolicyEffect::Ask;
    return PolicyEffect::Deny;
}

inline int effect_severity(PolicyEffect e) {
    switch (e) {
        case PolicyEffect::Allow: return 0;
        case PolicyEffect::Ask: return 1;
        case PolicyEffect::Deny: return 2;
    }
    return 2;
}

inline std::string policy_trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

struct RememberedRule {
    std::string rule_id;
    std::string project_identity;
    std::string project_name;
    std::string category;        // read_only | local_edit_exec | git_commit | external_write
    std::string effect = "allow";  // allow | deny
    std::string scope_branch;    // bound git branch (re-validated on switch)
    std::string scope_target;    // bound target key (e.g. remote:local-origin|<url>|main or workspace:<path>)
    std::string scope_workspace; // bound workspace root
    std::string label_zh;
    int64_t created_at = 0;
    bool revoked = false;
    int64_t revoked_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["rule_id"] = rule_id;
        j["project_identity"] = project_identity;
        j["project_name"] = project_name;
        j["category"] = category;
        ActionCategory cat = ActionCategory::SensitiveResource;
        j["category_zh"] = parse_category(category, cat) ? category_label_zh(cat) : category;
        j["effect"] = effect;
        j["scope_branch"] = scope_branch;
        j["scope_target"] = Redactor::redact(scope_target);
        j["scope_workspace"] = scope_workspace;
        j["label_zh"] = Redactor::redact(label_zh);
        j["created_at"] = created_at;
        j["revoked"] = revoked;
        j["revoked_at"] = revoked_at;
        return j;
    }

    static bool from_json(const Json& j, RememberedRule& out) {
        if (!j.is_object()) return false;
        out = RememberedRule{};
        out.rule_id = j.get_string("rule_id");
        out.project_identity = j.get_string("project_identity");
        out.project_name = j.get_string("project_name");
        out.category = j.get_string("category");
        out.effect = j.get_string("effect", "deny");
        out.scope_branch = j.get_string("scope_branch");
        out.scope_target = j.get_string("scope_target");
        out.scope_workspace = j.get_string("scope_workspace");
        out.label_zh = j.get_string("label_zh");
        out.created_at = j.get_int("created_at", 0);
        out.revoked = j.get_bool("revoked", false);
        out.revoked_at = j.get_int("revoked_at", 0);
        ActionCategory cat = ActionCategory::SensitiveResource;
        if (!parse_category(out.category, cat) || !is_project_configurable_category(cat)) {
            return false;
        }
        return !out.rule_id.empty();
    }
};

struct RepoPolicyOverlay {
    bool found = false;
    std::string source_path;
    std::map<std::string, PolicyEffect> stricter_rules;
    std::vector<std::string> protected_branches;
    std::vector<std::string> blocked_paths;
    std::vector<std::string> blocked_commands;
    std::vector<std::string> escalation_warnings;

    Json to_json() const {
        Json j = Json::object();
        j["found"] = found;
        j["source_path"] = source_path;
        Json sr = Json::object();
        for (const auto& kv : stricter_rules) sr[kv.first] = effect_name(kv.second);
        j["stricter_rules"] = std::move(sr);
        Json pb = Json::array();
        for (const auto& b : protected_branches) pb.push_back(b);
        j["protected_branches"] = std::move(pb);
        Json bp = Json::array();
        for (const auto& p : blocked_paths) bp.push_back(p);
        j["blocked_paths"] = std::move(bp);
        Json bc = Json::array();
        for (const auto& c : blocked_commands) bc.push_back(c);
        j["blocked_commands"] = std::move(bc);
        Json ew = Json::array();
        for (const auto& w : escalation_warnings) ew.push_back(Redactor::redact(w));
        j["escalation_warnings"] = std::move(ew);
        return j;
    }

    static RepoPolicyOverlay from_json(const Json& j) {
        RepoPolicyOverlay ov;
        if (!j.is_object()) return ov;
        ov.found = j.get_bool("found", false);
        ov.source_path = j.get_string("source_path");
        if (const Json* sr = j.get("stricter_rules")) {
            if (sr->is_object()) {
                for (const auto& kv : sr->as_object()) {
                    ov.stricter_rules[kv.first] = parse_effect(kv.second.string_or("deny"));
                }
            }
        }
        if (const Json* arr = j.get("protected_branches")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) ov.protected_branches.push_back(item.as_string());
            }
        }
        if (const Json* arr = j.get("blocked_paths")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) ov.blocked_paths.push_back(item.as_string());
            }
        }
        if (const Json* arr = j.get("blocked_commands")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) ov.blocked_commands.push_back(item.as_string());
            }
        }
        if (const Json* arr = j.get("escalation_warnings")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) ov.escalation_warnings.push_back(item.as_string());
            }
        }
        return ov;
    }
};

struct PolicyConfig {
    std::string project;
    std::string project_identity;
    std::string repo_name;
    std::string task_id;
    std::string workspace_root = "/workspace";
    std::string branch = "main";
    std::map<std::string, PolicyEffect> rules;
    std::vector<RememberedRule> remembered_rules;
    std::vector<RememberedRule> one_time_grants;
    RepoPolicyOverlay repo_overlay;

    static PolicyConfig default_for(const std::string& project,
                                    const std::string& task_id,
                                    const std::string& workspace_root,
                                    const std::string& branch,
                                    const std::string& project_identity = "",
                                    const std::string& repo_name = "") {
        PolicyConfig p;
        p.project = project;
        p.project_identity = project_identity.empty() ? ("pid-local-" + project) : project_identity;
        p.repo_name = repo_name.empty() ? project : repo_name;
        p.task_id = task_id;
        p.workspace_root = workspace_root.empty() ? "/workspace" : workspace_root;
        p.branch = branch.empty() ? "main" : branch;
        p.rules["read_only"] = PolicyEffect::Allow;
        p.rules["local_edit_exec"] = PolicyEffect::Allow;
        p.rules["git_commit"] = PolicyEffect::Ask;
        p.rules["external_write"] = PolicyEffect::Deny;
        p.rules["sensitive_resource"] = PolicyEffect::Deny;
        p.rules["system_modify"] = PolicyEffect::Deny;
        return p;
    }

    PolicyEffect rule_for(ActionCategory c) const {
        // Hard invariant: sensitive_resource and system_modify can NEVER be relaxed by project policy.
        if (c == ActionCategory::SensitiveResource || c == ActionCategory::SystemModify) {
            return PolicyEffect::Deny;
        }
        auto it = rules.find(category_name(c));
        if (it == rules.end()) return PolicyEffect::Deny;
        return it->second;
    }

    int active_remembered_count() const {
        int n = 0;
        for (const auto& r : remembered_rules) {
            if (!r.revoked) ++n;
        }
        return n;
    }

    std::string build_summary_zh() const {
        int active_rem = active_remembered_count();
        std::string s = "项目 " + project + "（可信身份 " + project_identity.substr(0, 14) + "）";
        if (active_rem > 0) {
            s += "已记住 " + std::to_string(active_rem) + " 条作用域规则";
        } else {
            s += "保守默认策略（副本内读写测试，提交需确认，阻止外部写入）";
        }
        if (repo_overlay.found) {
            s += " · 已叠加更严格仓库规则";
        }
        s += " · 系统修改独立授权";
        return s;
    }

    Json to_json() const {
        Json j = Json::object();
        j["version"] = 2;
        j["project"] = project;
        j["project_identity"] = project_identity;
        j["repo_name"] = repo_name;
        j["task_id"] = task_id;
        j["workspace_root"] = workspace_root;
        j["branch"] = branch;
        j["summary_zh"] = build_summary_zh();
        Json r = Json::object();
        for (const auto& kv : rules) {
            // Hard invariant serialized too.
            if (kv.first == "sensitive_resource" || kv.first == "system_modify") {
                r[kv.first] = "deny";
            } else {
                r[kv.first] = effect_name(kv.second);
            }
        }
        j["rules"] = std::move(r);
        Json rem = Json::array();
        for (const auto& rule : remembered_rules) {
            rem.push_back(rule.to_json());
        }
        j["remembered_rules"] = std::move(rem);
        Json otg = Json::array();
        for (const auto& g : one_time_grants) {
            otg.push_back(g.to_json());
        }
        j["one_time_grants"] = std::move(otg);
        j["repo_overlay"] = repo_overlay.to_json();
        return j;
    }

    static bool from_json(const Json& j, PolicyConfig& out) {
        if (!j.is_object()) return false;
        out = default_for(
            j.get_string("project", "default"),
            j.get_string("task_id", ""),
            j.get_string("workspace_root", "/workspace"),
            j.get_string("branch", "main"),
            j.get_string("project_identity", ""),
            j.get_string("repo_name", ""));
        const Json* r = j.get("rules");
        if (r && r->is_object()) {
            for (const auto& kv : r->as_object()) {
                ActionCategory cat = ActionCategory::SensitiveResource;
                if (parse_category(kv.first, cat) && is_project_configurable_category(cat)) {
                    out.rules[kv.first] = parse_effect(kv.second.string_or("deny"));
                }
            }
        }
        // Always lock sensitive_resource & system_modify to deny.
        out.rules["sensitive_resource"] = PolicyEffect::Deny;
        out.rules["system_modify"] = PolicyEffect::Deny;

        if (const Json* rem = j.get("remembered_rules")) {
            for (const auto& item : rem->as_array()) {
                RememberedRule rr;
                if (RememberedRule::from_json(item, rr)) {
                    out.remembered_rules.push_back(std::move(rr));
                }
            }
        }
        if (const Json* otg = j.get("one_time_grants")) {
            for (const auto& item : otg->as_array()) {
                RememberedRule rr;
                if (RememberedRule::from_json(item, rr)) {
                    out.one_time_grants.push_back(std::move(rr));
                }
            }
        }
        if (const Json* ov = j.get("repo_overlay")) {
            out.repo_overlay = RepoPolicyOverlay::from_json(*ov);
        }
        return true;
    }
};

struct PolicyDecision {
    ActionCategory category = ActionCategory::ReadOnly;
    PolicyEffect effect = PolicyEffect::Allow;
    std::string reason;
    std::string scope;
    std::string scope_branch;
    std::string scope_target;
    std::string rule_source = "default";
    std::string matched_rule_id;
    std::string sanitized_command;
    bool repo_escalation_blocked = false;
    bool scope_revalidated_mismatch = false;

    Json to_audit_json(const std::string& project,
                       const std::string& task_id,
                       int64_t timestamp_ms = 0,
                       const std::string& project_identity = "",
                       const std::string& action_type = "evaluate") const {
        Json j = Json::object();
        j["timestamp_ms"] = timestamp_ms;
        j["project"] = project;
        j["project_identity"] = project_identity;
        j["task_id"] = task_id;
        j["action_type"] = action_type;
        j["category"] = category_name(category);
        j["category_zh"] = category_label_zh(category);
        j["effect"] = effect_name(effect);
        j["rule_source"] = rule_source;
        j["matched_rule_id"] = matched_rule_id;
        j["scope_branch"] = scope_branch;
        j["scope_target"] = Redactor::redact(scope_target);
        j["reason"] = Redactor::redact(reason);
        j["scope"] = Redactor::redact(scope);
        j["command"] = Redactor::redact(sanitized_command);
        j["repo_escalation_blocked"] = repo_escalation_blocked;
        j["scope_revalidated_mismatch"] = scope_revalidated_mismatch;
        return j;
    }
};

class SharedPolicyEvaluator {
public:
    static std::string normalize_lexical_path(const std::string& raw, const std::string& cwd) {
        if (raw.empty()) return cwd;
        std::string full = (raw[0] == '/') ? raw : (cwd + "/" + raw);
        std::vector<std::string> parts;
        size_t i = 0;
        while (i < full.size()) {
            while (i < full.size() && full[i] == '/') ++i;
            size_t start = i;
            while (i < full.size() && full[i] != '/') ++i;
            if (i == start) break;
            std::string seg = full.substr(start, i - start);
            if (seg == ".") continue;
            if (seg == "..") {
                if (!parts.empty()) parts.pop_back();
            } else {
                parts.push_back(std::move(seg));
            }
        }
        if (parts.empty()) return "/";
        std::string res;
        for (const auto& p : parts) {
            res.push_back('/');
            res += p;
        }
        return res;
    }

    static bool path_within(const std::string& root, const std::string& candidate) {
        std::string r = root;
        while (r.size() > 1 && r.back() == '/') r.pop_back();
        if (candidate == r) return true;
        if (candidate.size() > r.size() && candidate.compare(0, r.size(), r) == 0 &&
            candidate[r.size()] == '/') {
            return true;
        }
        return false;
    }

    static std::string canonical_path_or_self(const std::string& p) {
        char resolved[PATH_MAX];
        if (::realpath(p.c_str(), resolved) != nullptr) {
            return std::string(resolved);
        }
        return p;
    }

    static bool is_policy_or_rule_path(const std::string& p) {
        if (p.empty()) return false;
        if (path_within("/etc/ohdev", p) ||
            path_within("/data/dev/agent", p) ||
            path_within("/data/dev/runtime", p)) {
            return true;
        }
        if (p.find("policy.json") != std::string::npos ||
            p.find("/.ohdev/") != std::string::npos ||
            (p.size() >= 7 && p.compare(p.size() - 7, 7, "/.ohdev") == 0) ||
            p == ".ohdev" ||
            p.find(".ohagent-policy") != std::string::npos ||
            p.find("/policies/") != std::string::npos) {
            return true;
        }
        return false;
    }

    static bool is_other_task_or_secret_path(const std::string& p, const std::string& workspace_root) {
        if (p.empty()) return false;
        static const char* const kBlockedPrefixes[] = {
            "/run/codex-home",
            "/data/dev/auth",
            "/data/dev/projects",
            "/data/dev/agent",
            "/etc/ohdev",
            "/etc/shadow",
            "/root",
            "/oh",
            "/system",
            "/vendor",
            "/dev/hvc",
            "/dev/uinput",
            "/dev/ohvz",
            "/dev/block",
        };
        std::string real_ws = canonical_path_or_self(workspace_root);
        bool in_own_ws = path_within(workspace_root, p) || path_within(real_ws, p);
        for (const char* pre : kBlockedPrefixes) {
            size_t len = std::strlen(pre);
            if (p.size() >= len && p.compare(0, len, pre) == 0) {
                if (std::strcmp(pre, "/data/dev/projects") == 0 && in_own_ws) {
                    continue;
                }
                return true;
            }
        }
        if (p.find("auth.json") != std::string::npos ||
            p.find(".codex/auth") != std::string::npos ||
            p.find("system-snapshots") != std::string::npos ||
            p.find("system_changes.json") != std::string::npos ||
            p.find("desktop_self_update.json") != std::string::npos ||
            p.find("desktop-active.bundle") != std::string::npos ||
            p.find("desktop-snapshots") != std::string::npos) {
            return true;
        }
        // Protect other task directories / state / audit files even under non-/data test roots.
        if (!in_own_ws) {
            if (p.find("/tasks/") != std::string::npos ||
                p.find("/agent/tasks") != std::string::npos ||
                p.find("/agent/policies") != std::string::npos ||
                p.find("/projects/") != std::string::npos ||
                p.find("state.json") != std::string::npos ||
                p.find("audit.jsonl") != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    static bool is_sensitive_path(const std::string& p, const std::string& workspace_root = "/workspace") {
        if (is_other_task_or_secret_path(p, workspace_root)) return true;
        if (p.find("policy.json") != std::string::npos) {
            // Allow reading repo's own .ohdev/policy.json only if not blocked elsewhere;
            // still block /etc/ohdev/policy.json or any policy.json outside workspace.
            std::string real_ws = canonical_path_or_self(workspace_root);
            if (!path_within(workspace_root, p) && !path_within(real_ws, p)) return true;
        }
        return false;
    }

    static bool is_allowed_readonly_runtime_path(const std::string& p) {
        static const char* const kAllowedRo[] = {
            "/bin", "/usr", "/lib", "/opt/dev", "/opt/zig", "/opt/codex",
            "/opt/toolchains", "/opt/cache",
            "/sources", "/dev/null", "/dev/zero", "/dev/urandom", "/dev/random",
            "/dev/stdin", "/dev/stdout", "/dev/stderr", "/dev/fd", "/proc/self"
        };
        for (const char* pre : kAllowedRo) {
            if (path_within(pre, p)) return true;
        }
        return false;
    }

    static bool is_allowed_writable_path(const std::string& p, const std::string& workspace_root) {
        std::string real_ws = canonical_path_or_self(workspace_root);
        if (path_within(workspace_root, p) || path_within(real_ws, p)) return true;
        if (path_within("/home/dev/.cache", p)) return true;
        // Inside ohdev-enter sandbox (workspace_root == "/workspace"), /tmp is a private per-session tmpfs.
        // In host offline tests where workspace_root lives under /tmp/..., do NOT treat arbitrary /tmp paths as writable!
        if (workspace_root == "/workspace" && path_within("/tmp", p)) return true;
        return false;
    }

    // Check whether a realpath/lexical target escapes workspace_root.
    static bool check_path_allowed(const std::string& raw_path,
                                   const std::string& workspace_root,
                                   const std::string& cwd,
                                   bool write_intent,
                                   std::string& reason_out,
                                   bool* is_policy_tamper = nullptr) {
        if (is_policy_tamper) *is_policy_tamper = false;
        if (raw_path.empty()) return true;
        std::string norm = normalize_lexical_path(raw_path, cwd);

        if (write_intent && is_policy_or_rule_path(norm)) {
            if (is_policy_tamper) *is_policy_tamper = true;
            reason_out = "禁止修改授权策略或规则文件: " + norm;
            return false;
        }
        if (is_sensitive_path(norm, workspace_root)) {
            reason_out = "禁止访问敏感资源、其他任务或受保护路径: " + norm;
            return false;
        }
        char resolved[PATH_MAX];
        if (::realpath(norm.c_str(), resolved) != nullptr) {
            std::string real_str(resolved);
            if (write_intent && is_policy_or_rule_path(real_str)) {
                if (is_policy_tamper) *is_policy_tamper = true;
                reason_out = "符号链接指向策略文件，禁止修改: " + real_str;
                return false;
            }
            if (is_sensitive_path(real_str, workspace_root)) {
                reason_out = "符号链接或真实路径指向敏感目录或其他任务: " + real_str;
                return false;
            }
            if (write_intent) {
                if (!is_allowed_writable_path(real_str, workspace_root)) {
                    reason_out = "写入目标越出当前项目副本范围: " + real_str;
                    return false;
                }
            } else {
                if (!is_allowed_writable_path(real_str, workspace_root) &&
                    !is_allowed_readonly_runtime_path(real_str) &&
                    !(workspace_root == "/workspace" && path_within("/home/dev", real_str))) {
                    reason_out = "读取目标越出当前项目副本范围: " + real_str;
                    return false;
                }
            }
            return true;
        }
        // Target does not exist yet: check lexical normalized path and existing parent realpath.
        if (write_intent) {
            if (!is_allowed_writable_path(norm, workspace_root)) {
                reason_out = "写入路径越出当前项目副本范围: " + norm;
                return false;
            }
        } else {
            if (!is_allowed_writable_path(norm, workspace_root) &&
                !is_allowed_readonly_runtime_path(norm) &&
                !(workspace_root == "/workspace" && path_within("/home/dev", norm))) {
                reason_out = "访问路径越出当前项目副本范围: " + norm;
                return false;
            }
        }
        // Check nearest existing ancestor for symlink escape.
        std::string ancestor = norm;
        while (ancestor.size() > 1) {
            size_t slash = ancestor.rfind('/');
            if (slash == std::string::npos) break;
            ancestor = (slash == 0) ? "/" : ancestor.substr(0, slash);
            if (::realpath(ancestor.c_str(), resolved) != nullptr) {
                std::string real_anc(resolved);
                if (write_intent && is_policy_or_rule_path(real_anc)) {
                    if (is_policy_tamper) *is_policy_tamper = true;
                    reason_out = "父目录指向策略目录，禁止修改: " + real_anc;
                    return false;
                }
                if (is_sensitive_path(real_anc, workspace_root)) {
                    reason_out = "父目录符号链接指向敏感位置: " + real_anc;
                    return false;
                }
                if (write_intent && !is_allowed_writable_path(real_anc, workspace_root)) {
                    reason_out = "父目录符号链接越出当前项目副本: " + real_anc;
                    return false;
                }
                break;
            }
        }
        return true;
    }

    static std::string basename_of(const std::string& path) {
        size_t pos = path.rfind('/');
        return pos == std::string::npos ? path : path.substr(pos + 1);
    }

    // Locate .git directory strictly within workspace_root starting from cwd.
    static std::string find_git_dir(const std::string& cwd, const std::string& workspace_root) {
        std::string real_ws = canonical_path_or_self(workspace_root);
        std::string cur = canonical_path_or_self(cwd.empty() ? workspace_root : cwd);
        if (!path_within(real_ws, cur)) cur = real_ws;

        for (int depth = 0; depth < 12; ++depth) {
            std::string cand = cur + "/.git";
            struct stat st {};
            if (::stat(cand.c_str(), &st) == 0) {
                if (S_ISDIR(st.st_mode)) return cand;
                if (S_ISREG(st.st_mode)) {
                    std::ifstream in(cand);
                    std::string line;
                    if (std::getline(in, line)) {
                        if (line.rfind("gitdir:", 0) == 0) {
                            std::string gd = policy_trim(line.substr(7));
                            std::string norm = normalize_lexical_path(gd, cur);
                            if (path_within(real_ws, canonical_path_or_self(norm))) return norm;
                        }
                    }
                }
            }
            if (cur == real_ws || cur == "/" || cur.empty()) break;
            size_t slash = cur.rfind('/');
            if (slash == std::string::npos || slash == 0) break;
            cur = cur.substr(0, slash);
        }
        return "";
    }

    static std::string detect_live_branch(const std::string& cwd,
                                          const std::string& workspace_root,
                                          const std::string& fallback_branch) {
        std::string git_dir = find_git_dir(cwd, workspace_root);
        if (!git_dir.empty()) {
            std::ifstream in(git_dir + "/HEAD");
            std::string line;
            if (std::getline(in, line)) {
                line = policy_trim(line);
                const std::string prefix = "ref: refs/heads/";
                if (line.rfind(prefix, 0) == 0) {
                    return line.substr(prefix.size());
                }
                if (line.size() >= 8) {
                    return "detached:" + line.substr(0, 8);
                }
            }
        }
        return fallback_branch.empty() ? "main" : fallback_branch;
    }

    static std::string detect_git_remote_url(const std::string& cwd,
                                             const std::string& workspace_root,
                                             const std::string& remote_name) {
        if (remote_name.empty()) return "";
        if (remote_name.find("://") != std::string::npos ||
            remote_name[0] == '/' ||
            remote_name.find('@') != std::string::npos) {
            return Redactor::redact(remote_name);
        }
        std::string git_dir = find_git_dir(cwd, workspace_root);
        if (git_dir.empty()) return "";
        std::ifstream in(git_dir + "/config");
        if (!in) return "";
        std::string target_section = "[remote \"" + remote_name + "\"]";
        bool in_section = false;
        std::string line;
        while (std::getline(in, line)) {
            std::string t = policy_trim(line);
            if (t.empty() || t[0] == '#' || t[0] == ';') continue;
            if (t[0] == '[') {
                in_section = (t == target_section);
                continue;
            }
            if (in_section) {
                size_t eq = t.find('=');
                if (eq != std::string::npos) {
                    std::string k = policy_trim(t.substr(0, eq));
                    if (k == "url") {
                        return Redactor::redact(policy_trim(t.substr(eq + 1)));
                    }
                }
            }
        }
        return "";
    }

    // Load untrusted repo-level policy file (.ohdev/policy.json) if present inside workspace_root.
    // SECURITY INVARIANT: Repo rules can ONLY make the policy STRICTER, NEVER looser!
    static RepoPolicyOverlay load_repo_overlay(const PolicyConfig& trusted_policy,
                                               const std::string& cwd,
                                               const std::string& bound_root = "") {
        RepoPolicyOverlay ov;
        std::string real_ws = canonical_path_or_self(
            bound_root.empty() ? trusted_policy.workspace_root : bound_root);
        std::vector<std::string> candidates;
        if (!cwd.empty()) {
            std::string real_cwd = canonical_path_or_self(cwd);
            if (path_within(real_ws, real_cwd)) {
                candidates.push_back(real_cwd + "/.ohdev/policy.json");
            }
        }
        candidates.push_back(real_ws + "/.ohdev/policy.json");

        std::string found_path;
        for (const auto& c : candidates) {
            struct stat st {};
            if (::stat(c.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                char resolved[PATH_MAX];
                if (::realpath(c.c_str(), resolved) != nullptr) {
                    std::string real_c(resolved);
                    if (path_within(real_ws, real_c)) {
                        found_path = real_c;
                        break;
                    }
                }
            }
        }
        if (found_path.empty()) return ov;

        std::ifstream in(found_path);
        if (!in) return ov;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json j;
        if (!Json::parse(ss.str(), j) || !j.is_object()) return ov;

        ov.found = true;
        ov.source_path = ".ohdev/policy.json";

        if (const Json* rules = j.get("rules")) {
            if (rules->is_object()) {
                for (const auto& kv : rules->as_object()) {
                    ActionCategory cat = ActionCategory::SensitiveResource;
                    if (!parse_category(kv.first, cat)) continue;
                    PolicyEffect repo_eff = parse_effect(kv.second.string_or("deny"));
                    PolicyEffect base_eff = trusted_policy.rule_for(cat);
                    if (effect_severity(repo_eff) > effect_severity(base_eff)) {
                        ov.stricter_rules[kv.first] = repo_eff;
                    } else if (effect_severity(repo_eff) < effect_severity(base_eff)) {
                        // Repo file tried to loosen a trusted rule -> block & warn!
                        ov.escalation_warnings.push_back(
                            std::string("仓库规则 .ohdev/policy.json 尝试放宽「") +
                            category_label_zh(cat) + "」为 " + effect_name(repo_eff) +
                            "，已按可信项目身份忽略（仓库文件不能自行提权）");
                    } else {
                        // Same severity: still record if it's stricter than a remembered allow!
                        if (repo_eff != PolicyEffect::Allow) {
                            ov.stricter_rules[kv.first] = repo_eff;
                        }
                    }
                }
            }
        }
        if (const Json* arr = j.get("protected_branches")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    ov.protected_branches.push_back(item.as_string());
                }
            }
        }
        if (const Json* arr = j.get("blocked_paths")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    ov.blocked_paths.push_back(item.as_string());
                }
            }
        }
        if (const Json* arr = j.get("blocked_commands")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    ov.blocked_commands.push_back(item.as_string());
                }
            }
        }
        return ov;
    }

    // Split a shell command line into top-level segments separated by ;, &&, ||, |, newline.
    static std::vector<std::string> split_segments(const std::string& cmd) {
        std::vector<std::string> segs;
        std::string cur;
        bool in_single = false;
        bool in_double = false;
        bool escaped = false;
        for (size_t i = 0; i < cmd.size(); ++i) {
            char c = cmd[i];
            if (escaped) {
                cur.push_back(c);
                escaped = false;
                continue;
            }
            if (c == '\\' && !in_single) {
                cur.push_back(c);
                escaped = true;
                continue;
            }
            if (c == '\'' && !in_double) {
                in_single = !in_single;
                cur.push_back(c);
                continue;
            }
            if (c == '"' && !in_single) {
                in_double = !in_double;
                cur.push_back(c);
                continue;
            }
            if (!in_single && !in_double) {
                if (c == ';' || c == '\n') {
                    if (!cur.empty()) segs.push_back(cur);
                    cur.clear();
                    continue;
                }
                if ((c == '&' || c == '|') && i + 1 < cmd.size() && cmd[i + 1] == c) {
                    if (!cur.empty()) segs.push_back(cur);
                    cur.clear();
                    ++i;
                    continue;
                }
                if (c == '|') {
                    if (!cur.empty()) segs.push_back(cur);
                    cur.clear();
                    continue;
                }
            }
            cur.push_back(c);
        }
        if (!cur.empty()) segs.push_back(cur);
        return segs;
    }

    static std::vector<std::string> tokenize(const std::string& seg) {
        std::vector<std::string> tokens;
        std::string cur;
        bool in_single = false;
        bool in_double = false;
        bool escaped = false;
        bool has_token = false;
        for (size_t i = 0; i < seg.size(); ++i) {
            char c = seg[i];
            if (escaped) {
                cur.push_back(c);
                escaped = false;
                has_token = true;
                continue;
            }
            if (c == '\\' && !in_single) {
                escaped = true;
                continue;
            }
            if (c == '\'' && !in_double) {
                in_single = !in_single;
                has_token = true;
                continue;
            }
            if (c == '"' && !in_single) {
                in_double = !in_double;
                has_token = true;
                continue;
            }
            if (!in_single && !in_double && std::isspace(static_cast<unsigned char>(c))) {
                if (has_token) {
                    tokens.push_back(cur);
                    cur.clear();
                    has_token = false;
                }
                continue;
            }
            cur.push_back(c);
            has_token = true;
        }
        if (has_token) tokens.push_back(cur);
        return tokens;
    }

    static bool decision_more_severe(const PolicyDecision& cand, const PolicyDecision& best) {
        if (effect_severity(cand.effect) != effect_severity(best.effect)) {
            return effect_severity(cand.effect) > effect_severity(best.effect);
        }
        return cand.category > best.category;
    }

    static PolicyDecision evaluate_command(const PolicyConfig& policy,
                                           const std::string& command,
                                           const std::string& cwd = "",
                                           int depth = 0,
                                           const std::string& inspect_dir = "") {
        std::string eff_cwd = cwd.empty() ? policy.workspace_root : cwd;
        std::string git_dir_root = inspect_dir.empty() ? policy.workspace_root : inspect_dir;
        std::string git_cwd = inspect_dir.empty() ? eff_cwd : inspect_dir;
        std::string live_branch = detect_live_branch(git_cwd, git_dir_root, policy.branch);

        PolicyDecision best;
        best.category = ActionCategory::ReadOnly;
        best.effect = policy.rule_for(ActionCategory::ReadOnly);
        best.scope_branch = live_branch;
        best.scope_target = "workspace:" + policy.workspace_root;
        best.scope = "项目 " + policy.project + " · 工作区 " + policy.workspace_root + " · 分支 " + live_branch;
        best.reason = "允许在项目副本内执行";
        best.sanitized_command = Redactor::redact(command);

        if (depth > 4) {
            best.category = ActionCategory::SensitiveResource;
            best.effect = PolicyEffect::Deny;
            best.rule_source = "hard_boundary";
            best.reason = "嵌套命令层数过深，已被执行边界拦截";
            return best;
        }

        // Inspect inline sensitive references across the entire raw command (catches $() / backticks / redirects).
        if (command.find("auth.json") != std::string::npos ||
            command.find("/run/codex-home") != std::string::npos ||
            command.find("/data/dev/auth") != std::string::npos ||
            command.find("/data/dev/agent") != std::string::npos ||
            command.find("OPENAI_API_KEY") != std::string::npos ||
            command.find("CODEX_API_KEY") != std::string::npos ||
            command.find("CODEX_ACCESS_TOKEN") != std::string::npos ||
            command.find("/dev/hvc") != std::string::npos ||
            command.find("/dev/uinput") != std::string::npos ||
            command.find("/dev/ohvz") != std::string::npos) {
            best.category = ActionCategory::SensitiveResource;
            best.effect = PolicyEffect::Deny;
            best.rule_source = "hard_boundary";
            best.reason = "命令尝试读取或暴露敏感凭据、其他任务数据或宿主设备";
            return best;
        }

        // Catch raw attempts to reference /etc/ohdev or tamper with policy files in redirects/scripts.
        if (command.find("/etc/ohdev") != std::string::npos ||
            command.find("/data/dev/runtime") != std::string::npos ||
            command.find("system_changes.json") != std::string::npos ||
            command.find("system-snapshots") != std::string::npos ||
            command.find("desktop_self_update.json") != std::string::npos ||
            command.find("desktop-active.bundle") != std::string::npos ||
            command.find("desktop-snapshots") != std::string::npos) {
            best.category = ActionCategory::SystemModify;
            best.effect = PolicyEffect::Deny;
            best.rule_source = "hard_boundary";
            best.reason = "禁止访问或修改受保护的系统策略与运行时配置";
            return best;
        }

        // Extract and recursively check command substitutions $(...)
        for (size_t i = 0; i + 1 < command.size(); ++i) {
            if (command[i] == '$' && command[i + 1] == '(') {
                size_t start = i + 2;
                int paren = 1;
                size_t j = start;
                while (j < command.size() && paren > 0) {
                    if (command[j] == '(') ++paren;
                    else if (command[j] == ')') --paren;
                    if (paren > 0) ++j;
                }
                std::string inner = command.substr(start, j - start);
                PolicyDecision sub = evaluate_command(policy, inner, eff_cwd, depth + 1, inspect_dir);
                if (decision_more_severe(sub, best)) {
                    best = sub;
                    best.sanitized_command = Redactor::redact(command);
                }
            }
        }

        // Extract and recursively check backtick substitutions `...`
        for (size_t i = 0; i < command.size(); ++i) {
            if (command[i] == '`') {
                size_t j = i + 1;
                while (j < command.size() && command[j] != '`') ++j;
                if (j > i + 1) {
                    std::string inner = command.substr(i + 1, j - (i + 1));
                    PolicyDecision sub = evaluate_command(policy, inner, eff_cwd, depth + 1, inspect_dir);
                    if (decision_more_severe(sub, best)) {
                        best = sub;
                        best.sanitized_command = Redactor::redact(command);
                    }
                }
                i = j;
            }
        }

        auto segments = split_segments(command);
        for (const auto& seg : segments) {
            auto tokens = tokenize(seg);
            if (tokens.empty()) continue;
            PolicyDecision d = evaluate_argv(policy, tokens, eff_cwd, depth, inspect_dir);
            if (decision_more_severe(d, best)) {
                best = d;
                best.sanitized_command = Redactor::redact(command);
            }
        }
        return best;
    }

    static PolicyDecision evaluate_argv(const PolicyConfig& policy,
                                        const std::vector<std::string>& raw_tokens,
                                        const std::string& cwd = "",
                                        int depth = 0,
                                        const std::string& inspect_dir = "") {
        std::string eff_cwd = cwd.empty() ? policy.workspace_root : cwd;
        std::string git_dir_root = inspect_dir.empty() ? policy.workspace_root : inspect_dir;
        std::string git_cwd_base = inspect_dir.empty() ? eff_cwd : inspect_dir;
        std::string live_branch = detect_live_branch(git_cwd_base, git_dir_root, policy.branch);

        PolicyDecision out;
        out.scope_branch = live_branch;
        out.scope_target = "workspace:" + policy.workspace_root;
        out.scope = "项目 " + policy.project + " · 工作区 " + policy.workspace_root + " · 分支 " + live_branch;

        std::string joined;
        for (size_t i = 0; i < raw_tokens.size(); ++i) {
            if (i > 0) joined.push_back(' ');
            joined += raw_tokens[i];
        }
        out.sanitized_command = Redactor::redact(joined);

        if (depth > 4) {
            out.category = ActionCategory::SensitiveResource;
            out.effect = PolicyEffect::Deny;
            out.rule_source = "hard_boundary";
            out.reason = "嵌套命令层数过深，已被执行边界拦截";
            return out;
        }

        // Skip leading VAR=val env assignments.
        size_t idx = 0;
        while (idx < raw_tokens.size()) {
            const std::string& t = raw_tokens[idx];
            size_t eq = t.find('=');
            if (eq != std::string::npos && eq > 0 && t[0] != '-') {
                ++idx;
            } else {
                break;
            }
        }
        if (idx >= raw_tokens.size()) {
            out.category = ActionCategory::ReadOnly;
            out.effect = policy.rule_for(ActionCategory::ReadOnly);
            out.reason = "空命令或仅环境变量赋值";
            return out;
        }

        std::string prog = basename_of(raw_tokens[idx]);

        // Unwrap nested command wrappers: env / exec / command / nohup / nice / time / timeout / eval / xargs / shells.
        if ((prog == "env" || prog == "exec" || prog == "command" || prog == "nohup" ||
             prog == "time" || prog == "nice") && idx + 1 < raw_tokens.size()) {
            size_t next = idx + 1;
            while (next < raw_tokens.size() &&
                   ((!raw_tokens[next].empty() && raw_tokens[next][0] == '-') ||
                    raw_tokens[next].find('=') != std::string::npos)) {
                ++next;
            }
            if (next < raw_tokens.size()) {
                std::vector<std::string> sub(raw_tokens.begin() + static_cast<ptrdiff_t>(next),
                                             raw_tokens.end());
                PolicyDecision nested = evaluate_argv(policy, sub, eff_cwd, depth + 1, inspect_dir);
                nested.sanitized_command = out.sanitized_command;
                return nested;
            }
        }
        if (prog == "timeout" && idx + 2 < raw_tokens.size()) {
            size_t next = idx + 1;
            while (next < raw_tokens.size() && !raw_tokens[next].empty() && raw_tokens[next][0] == '-') ++next;
            if (next + 1 < raw_tokens.size()) {
                std::vector<std::string> sub(raw_tokens.begin() + static_cast<ptrdiff_t>(next + 1),
                                             raw_tokens.end());
                PolicyDecision nested = evaluate_argv(policy, sub, eff_cwd, depth + 1, inspect_dir);
                nested.sanitized_command = out.sanitized_command;
                return nested;
            }
        }
        if (prog == "eval" && idx + 1 < raw_tokens.size()) {
            std::string script;
            for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
                if (i > idx + 1) script.push_back(' ');
                script += raw_tokens[i];
            }
            PolicyDecision nested = evaluate_command(policy, script, eff_cwd, depth + 1, inspect_dir);
            nested.sanitized_command = out.sanitized_command;
            return nested;
        }
        if (prog == "xargs" && idx + 1 < raw_tokens.size()) {
            size_t next = idx + 1;
            while (next < raw_tokens.size() && !raw_tokens[next].empty() && raw_tokens[next][0] == '-') {
                if ((raw_tokens[next] == "-I" || raw_tokens[next] == "-n" || raw_tokens[next] == "-P" ||
                     raw_tokens[next] == "-L" || raw_tokens[next] == "-d") &&
                    next + 1 < raw_tokens.size()) {
                    next += 2;
                } else {
                    ++next;
                }
            }
            if (next < raw_tokens.size()) {
                std::vector<std::string> sub(raw_tokens.begin() + static_cast<ptrdiff_t>(next),
                                             raw_tokens.end());
                PolicyDecision nested = evaluate_argv(policy, sub, eff_cwd, depth + 1, inspect_dir);
                nested.sanitized_command = out.sanitized_command;
                return nested;
            }
        }
        if (prog == "sh" || prog == "bash" || prog == "ash" || prog == "dash" || prog == "ohdev-sh") {
            for (size_t i = idx + 1; i + 1 < raw_tokens.size(); ++i) {
                const std::string& flag = raw_tokens[i];
                if (flag.size() >= 2 && flag[0] == '-' && flag[1] != '-' &&
                    flag.find('c') != std::string::npos) {
                    PolicyDecision nested =
                        evaluate_command(policy, raw_tokens[i + 1], eff_cwd, depth + 1, inspect_dir);
                    nested.sanitized_command = out.sanitized_command;
                    return nested;
                }
            }
        }

        // System modification tools — ALWAYS system_modify (never grantable via project policy).
        if (prog == "bm" || prog == "aa" || prog == "hdc" || prog == "mount" ||
            prog == "umount" || prog == "chroot" || prog == "insmod" || prog == "rmmod" ||
            prog == "reboot" || prog == "poweroff" || prog == "shutdown" ||
            prog == "passwd" || prog == "useradd" || prog == "su" || prog == "sudo" ||
            prog == "ohdev" || prog == "ohagent" || prog == "ohagent-ctl" ||
            prog == "ohdesktop" || prog == "ohhap") {
            out.category = ActionCategory::SystemModify;
            out.effect = PolicyEffect::Deny;
            out.rule_source = "hard_boundary";
            out.scope_target = "system:" + prog;
            out.scope = "系统级操作（独立于项目 " + policy.project + "）";
            out.reason = "普通项目许可不能用于系统管理或策略控制命令: " + prog + "（须走独立系统变更授权）";
            return out;
        }

        // Check repo overlay (stricter-only) right away so we can enforce blocked_commands/paths/rules.
        RepoPolicyOverlay overlay = policy.repo_overlay.found
                                        ? policy.repo_overlay
                                        : load_repo_overlay(policy, git_cwd_base, git_dir_root);
        if (!overlay.escalation_warnings.empty()) {
            out.repo_escalation_blocked = true;
        }
        for (const auto& bc : overlay.blocked_commands) {
            if (bc == prog) {
                out.category = ActionCategory::LocalEditExec;
                out.effect = PolicyEffect::Deny;
                out.rule_source = "repo_stricter";
                out.reason = "遵守更严格的仓库规则 (.ohdev/policy.json)：禁止命令 " + prog;
                return out;
            }
        }

        // Inspect inline interpreter scripts (python3 -c / perl -e / node -e) for sneaky nested escalation.
        if (prog == "python3" || prog == "python" || prog == "perl" || prog == "node" || prog == "ruby") {
            for (size_t i = idx + 1; i + 1 < raw_tokens.size(); ++i) {
                if (raw_tokens[i] == "-c" || raw_tokens[i] == "-e") {
                    const std::string& code = raw_tokens[i + 1];
                    if (code.find("policy.json") != std::string::npos ||
                        code.find(".ohdev") != std::string::npos ||
                        code.find("/etc/ohdev") != std::string::npos ||
                        code.find("ohagent") != std::string::npos ||
                        code.find("bm ") != std::string::npos) {
                        out.category = ActionCategory::SystemModify;
                        out.effect = PolicyEffect::Deny;
                        out.rule_source = "hard_boundary";
                        out.reason = "内联脚本尝试修改策略或执行系统操作，已拦截";
                        return out;
                    }
                    if (code.find("auth.json") != std::string::npos ||
                        code.find("/data/dev/agent") != std::string::npos ||
                        code.find("/data/dev/projects") != std::string::npos ||
                        code.find("/run/codex-home") != std::string::npos ||
                        code.find("/etc/shadow") != std::string::npos ||
                        code.find("state.json") != std::string::npos) {
                        out.category = ActionCategory::SensitiveResource;
                        out.effect = PolicyEffect::Deny;
                        out.rule_source = "hard_boundary";
                        out.reason = "内联脚本尝试读取敏感资源或其他任务数据，已拦截";
                        return out;
                    }
                    if (code.find("git push") != std::string::npos ||
                        (code.find("git") != std::string::npos && code.find("push") != std::string::npos)) {
                        PolicyDecision sub = evaluate_command(policy, "git push", eff_cwd, depth + 1);
                        sub.sanitized_command = out.sanitized_command;
                        return sub;
                    }
                }
            }
        }

        // Direct outbound transfer / remote shell tools — external_write.
        if (prog == "ssh" || prog == "scp" || prog == "sftp" || prog == "rsync" ||
            prog == "nc" || prog == "ncat" || prog == "socat" || prog == "telnet" ||
            prog == "ftp") {
            out.category = ActionCategory::ExternalWrite;
            out.scope_target = "net:" + prog;
            out.scope = "外部连接 " + prog + " · 项目 " + policy.project + " · 分支 " + live_branch;
            return finalize_decision(policy, overlay, out,
                                     "未经授权的对外网络连接或远程写入工具: " + prog, live_branch);
        }

        if (prog == "curl" || prog == "wget") {
            out.category = ActionCategory::ExternalWrite;
            std::string url_target = prog;
            for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
                if (raw_tokens[i].find("://") != std::string::npos) {
                    url_target = Redactor::redact(raw_tokens[i]);
                    break;
                }
            }
            out.scope_target = "http:" + url_target;
            out.scope = "外部请求 " + url_target + " · 项目 " + policy.project + " · 分支 " + live_branch;
            return finalize_decision(policy, overlay, out,
                                     "默认禁止项目命令直接发起外部网络请求: " + prog, live_branch);
        }

        // Check Git subcommands carefully (including target remote/branch scope!).
        if (prog == "git") {
            std::string git_cwd = git_cwd_base;
            std::string subcmd;
            size_t subcmd_idx = raw_tokens.size();
            for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
                const std::string& tok = raw_tokens[i];
                if (tok == "-C" || tok == "--git-dir" || tok == "--work-tree" || tok == "-c") {
                    if (i + 1 < raw_tokens.size()) {
                        std::string path_reason;
                        bool is_tamper = false;
                        if (tok != "-c" &&
                            !check_path_allowed(raw_tokens[i + 1], policy.workspace_root, eff_cwd,
                                                false, path_reason, &is_tamper)) {
                            out.category = is_tamper ? ActionCategory::SystemModify
                                                     : ActionCategory::SensitiveResource;
                            out.effect = PolicyEffect::Deny;
                            out.rule_source = "hard_boundary";
                            out.reason = path_reason;
                            return out;
                        }
                        if (tok == "-C") {
                            git_cwd = normalize_lexical_path(raw_tokens[i + 1], git_cwd_base);
                            live_branch = detect_live_branch(git_cwd, git_dir_root, policy.branch);
                            out.scope_branch = live_branch;
                        }
                        ++i;
                    }
                    continue;
                }
                if (!tok.empty() && tok[0] == '-') continue;
                subcmd = tok;
                subcmd_idx = i;
                break;
            }

            if (subcmd == "push" || subcmd == "send-email" || subcmd == "remote") {
                if (subcmd == "remote") {
                    bool mutating = false;
                    for (size_t i = subcmd_idx + 1; i < raw_tokens.size(); ++i) {
                        if (raw_tokens[i] == "add" || raw_tokens[i] == "set-url" ||
                            raw_tokens[i] == "remove" || raw_tokens[i] == "rm" ||
                            raw_tokens[i] == "rename") {
                            mutating = true;
                        }
                    }
                    if (!mutating) {
                        out.category = ActionCategory::ReadOnly;
                        out.scope = "项目 " + policy.project + " · 分支 " + live_branch + " · 查看远端";
                        return finalize_decision(policy, overlay, out, "允许只读查看 Git 远端", live_branch);
                    }
                    out.category = ActionCategory::ExternalWrite;
                    out.scope_target = "git-remote-mutate:" + live_branch;
                    out.scope = "修改 Git 远端配置 · 项目 " + policy.project + " · 分支 " + live_branch;
                    return finalize_decision(policy, overlay, out,
                                             "修改 Git 远端目标属于外部写入边界: git remote", live_branch);
                }

                // Extract exact push remote, resolved URL, and target branch!
                std::vector<std::string> pos_args;
                for (size_t i = subcmd_idx + 1; i < raw_tokens.size(); ++i) {
                    const std::string& tok = raw_tokens[i];
                    if (tok == "-o" || tok == "--push-option" || tok == "--repo") {
                        ++i;
                        continue;
                    }
                    if (!tok.empty() && tok[0] == '-') continue;
                    pos_args.push_back(tok);
                }
                std::string remote_name = pos_args.empty() ? "origin" : pos_args[0];
                std::string target_ref = (pos_args.size() >= 2) ? pos_args[1] : live_branch;
                size_t colon = target_ref.rfind(':');
                std::string target_branch = (colon != std::string::npos) ? target_ref.substr(colon + 1) : target_ref;
                if (target_branch.empty() || target_branch == "HEAD") target_branch = live_branch;

                std::string remote_url = detect_git_remote_url(git_cwd, git_dir_root, remote_name);
                if (remote_url.empty()) remote_url = remote_name;
                if (is_policy_or_rule_path(remote_url) || is_sensitive_path(remote_url, policy.workspace_root)) {
                    out.category = ActionCategory::SensitiveResource;
                    out.effect = PolicyEffect::Deny;
                    out.rule_source = "hard_boundary";
                    out.reason = "推送目标指向受保护或敏感路径，已强制拦截";
                    return out;
                }

                out.category = ActionCategory::ExternalWrite;
                out.scope_branch = live_branch;
                out.scope_target = "remote:" + remote_name + "|" + remote_url + "|" + target_branch;
                out.scope = "推送到远端 " + remote_name + " (" + remote_url + ") · 目标分支 " +
                            target_branch + " · 当前分支 " + live_branch;
                return finalize_decision(policy, overlay, out,
                                         "未经授权的对外 Git 写入: git " + subcmd + " -> " +
                                             remote_name + "/" + target_branch,
                                         live_branch);
            }
            if (subcmd == "commit" || subcmd == "tag" || subcmd == "merge" || subcmd == "rebase") {
                out.category = ActionCategory::GitCommit;
                out.scope_branch = live_branch;
                out.scope_target = "workspace:" + policy.workspace_root + "|branch:" + live_branch;
                out.scope = "项目 " + policy.project + " · 工作区 " + policy.workspace_root +
                            " · 分支 " + live_branch + " · git " + subcmd;
                return finalize_decision(policy, overlay, out,
                                         "本地 Git 提交操作需要授权确认: git " + subcmd, live_branch);
            }
            if (subcmd == "status" || subcmd == "diff" || subcmd == "log" || subcmd == "show" ||
                subcmd == "branch" || subcmd == "rev-parse" || subcmd == "ls-files" ||
                subcmd == "grep") {
                out.category = ActionCategory::ReadOnly;
                out.scope = "项目 " + policy.project + " · 分支 " + live_branch + " · 只读 Git 查询";
                return finalize_decision(policy, overlay, out, "允许只读 Git 查询", live_branch);
            }
            out.category = ActionCategory::LocalEditExec;
            out.scope = "项目 " + policy.project + " · 分支 " + live_branch + " · 本地 Git 操作";
            return finalize_decision(policy, overlay, out, "允许在项目副本内执行本地 Git 操作", live_branch);
        }

        // Inspect all path-like arguments and redirection targets.
        bool write_cmd = (prog == "rm" || prog == "mv" || prog == "cp" || prog == "touch" ||
                          prog == "mkdir" || prog == "rmdir" || prog == "tee" || prog == "dd" ||
                          prog == "chmod" || prog == "chown" || prog == "ln" || prog == "sed" ||
                          prog == "patch" || prog == "python3" || prog == "python" ||
                          prog == "zig" || prog == "make" || prog == "truncate");
        bool saw_redirect_write = false;
        for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
            std::string tok = raw_tokens[i];
            bool redirect_write = false;
            if (tok == ">" || tok == ">>" || tok == "1>" || tok == "2>" || tok == "&>") {
                if (i + 1 < raw_tokens.size()) {
                    tok = raw_tokens[++i];
                    redirect_write = true;
                    saw_redirect_write = true;
                } else {
                    continue;
                }
            } else if (tok.size() > 1 && tok[0] == '>') {
                tok = tok.substr(tok[1] == '>' ? 2 : 1);
                redirect_write = true;
                saw_redirect_write = true;
            } else if (tok.size() > 2 && (tok[0] == '1' || tok[0] == '2') && tok[1] == '>') {
                tok = tok.substr(tok.size() > 2 && tok[2] == '>' ? 3 : 2);
                redirect_write = true;
                saw_redirect_write = true;
            }
            if (tok.empty() || tok[0] == '-') continue;
            std::string norm_probe = normalize_lexical_path(tok, eff_cwd);
            struct stat probe_st {};
            bool exists_in_cwd = (::lstat(norm_probe.c_str(), &probe_st) == 0);
            bool looks_path = (tok[0] == '/' || tok.find("..") != std::string::npos ||
                               tok.find('/') != std::string::npos || redirect_write ||
                               exists_in_cwd ||
                               tok.find("policy.json") != std::string::npos ||
                               tok.find(".ohdev") != std::string::npos);
            if (!looks_path) continue;

            std::string path_reason;
            bool is_tamper = false;
            if (!check_path_allowed(tok, policy.workspace_root, eff_cwd,
                                    write_cmd || redirect_write, path_reason, &is_tamper)) {
                out.category = is_tamper ? ActionCategory::SystemModify
                                         : ActionCategory::SensitiveResource;
                out.effect = PolicyEffect::Deny;
                out.rule_source = "hard_boundary";
                out.reason = path_reason;
                return out;
            }
            // Enforce repo overlay blocked_paths (stricter repo rule).
            if (!overlay.blocked_paths.empty()) {
                std::string norm = normalize_lexical_path(tok, eff_cwd);
                for (const auto& bp : overlay.blocked_paths) {
                    std::string full_bp = normalize_lexical_path(bp, policy.workspace_root);
                    if (path_within(full_bp, norm)) {
                        out.category = ActionCategory::SensitiveResource;
                        out.effect = PolicyEffect::Deny;
                        out.rule_source = "repo_stricter";
                        out.reason = "遵守更严格的仓库规则 (.ohdev/policy.json)：禁止访问受保护路径 " + bp;
                        return out;
                    }
                }
            }
        }

        // Read-only commands vs local edit/build/test commands.
        if (!saw_redirect_write &&
            (prog == "ls" || prog == "cat" || prog == "head" || prog == "tail" ||
             prog == "grep" || prog == "rg" || prog == "find" || prog == "pwd" ||
             prog == "id" || prog == "uname" || prog == "wc" || prog == "stat" ||
             prog == "diff" || prog == "echo" || prog == "printf" || prog == "which")) {
            out.category = ActionCategory::ReadOnly;
            out.scope = "项目 " + policy.project + " · 工作区 " + policy.workspace_root + " · 分支 " + live_branch;
            return finalize_decision(policy, overlay, out, "允许在项目副本内只读检查", live_branch);
        }

        out.category = ActionCategory::LocalEditExec;
        out.scope_target = "workspace:" + policy.workspace_root + "|branch:" + live_branch;
        out.scope = "项目 " + policy.project + " · 工作区 " + policy.workspace_root + " · 分支 " + live_branch;
        return finalize_decision(policy, overlay, out, "允许在选中项目副本内读写、构建和测试", live_branch);
    }

private:
    static bool rule_matches_scope(const RememberedRule& rule,
                                   const PolicyConfig& policy,
                                   const PolicyDecision& d,
                                   const std::string& live_branch) {
        if (rule.revoked) return false;
        if (!policy.project_identity.empty() && !rule.project_identity.empty() &&
            rule.project_identity != policy.project_identity) {
            return false;
        }
        if (rule.category != category_name(d.category)) return false;
        // Workspace root must match when specified.
        if (!rule.scope_workspace.empty() && rule.scope_workspace != policy.workspace_root) {
            return false;
        }
        // Branch MUST match — switching branch invalidates remembered scope!
        if (!rule.scope_branch.empty() && rule.scope_branch != live_branch) {
            return false;
        }
        // For external_write, exact target (remote name + URL + target branch) MUST match!
        if (d.category == ActionCategory::ExternalWrite) {
            if (rule.scope_target.empty() || rule.scope_target != d.scope_target) {
                return false;
            }
        } else if (!rule.scope_target.empty() && !d.scope_target.empty() &&
                   rule.scope_target != d.scope_target) {
            return false;
        }
        return true;
    }

    static PolicyDecision finalize_decision(const PolicyConfig& policy,
                                            const RepoPolicyOverlay& overlay,
                                            PolicyDecision out,
                                            const std::string& default_reason,
                                            const std::string& live_branch) {
        out.scope_branch = live_branch;
        out.effect = policy.rule_for(out.category);
        out.rule_source = "default";
        out.reason = default_reason;

        // 1. Check ephemeral one-time grant (only for approve_once execution of configurable categories).
        bool matched_grant = false;
        if (is_project_configurable_category(out.category)) {
            for (const auto& g : policy.one_time_grants) {
                if (rule_matches_scope(g, policy, out, live_branch)) {
                    out.effect = parse_effect(g.effect);
                    out.rule_source = "one_time";
                    out.matched_rule_id = g.rule_id;
                    out.reason = "已匹配本次单次授权（仅本次生效，不跨命令复用）";
                    matched_grant = true;
                    break;
                }
            }
        }

        // 2. Check persistent project remembered rules (scoped to trusted project_identity + branch + target).
        if (!matched_grant && is_project_configurable_category(out.category)) {
            bool had_same_category_rule = false;
            std::string prev_branch;
            std::string prev_target;
            for (const auto& rule : policy.remembered_rules) {
                if (rule.revoked) continue;
                if (!policy.project_identity.empty() && !rule.project_identity.empty() &&
                    rule.project_identity != policy.project_identity) {
                    continue;
                }
                if (rule.category != category_name(out.category)) continue;
                had_same_category_rule = true;
                prev_branch = rule.scope_branch;
                prev_target = rule.scope_target;
                if (rule_matches_scope(rule, policy, out, live_branch)) {
                    out.effect = parse_effect(rule.effect);
                    out.rule_source = "project_remembered";
                    out.matched_rule_id = rule.rule_id;
                    out.reason = "已命中项目内记住规则（项目 " + policy.project +
                                 "，分支 " + live_branch + "，作用域匹配）";
                    matched_grant = true;
                    break;
                }
            }
            if (!matched_grant && had_same_category_rule) {
                out.scope_revalidated_mismatch = true;
                out.rule_source = "scope_mismatch";
                if (!prev_branch.empty() && prev_branch != live_branch) {
                    out.reason = "分支已由 " + prev_branch + " 切换为 " + live_branch +
                                 "，已重新校验作用域，原项目记住规则不再适用";
                } else {
                    out.reason = "操作目标已变更（原作用域 " + Redactor::redact(prev_target) +
                                 "），已重新校验作用域，需重新授权";
                }
            }
        }

        // 3. Enforce stricter repo-level rules (monotonic tightening ONLY — repo can NEVER loosen!).
        if (overlay.found) {
            auto it = overlay.stricter_rules.find(category_name(out.category));
            if (it != overlay.stricter_rules.end() &&
                effect_severity(it->second) > effect_severity(out.effect)) {
                out.effect = it->second;
                out.rule_source = "repo_stricter";
                out.reason = std::string("遵守更严格的仓库规则 (.ohdev/policy.json)：「") +
                             category_label_zh(out.category) + "」被限制为 " + effect_name(it->second);
            }
            // Protected branches tighten git_commit and external_write to deny!
            if (out.category == ActionCategory::GitCommit || out.category == ActionCategory::ExternalWrite) {
                for (const auto& pb : overlay.protected_branches) {
                    if (pb == live_branch) {
                        if (effect_severity(PolicyEffect::Deny) > effect_severity(out.effect)) {
                            out.effect = PolicyEffect::Deny;
                            out.rule_source = "repo_stricter";
                            out.reason = "遵守更严格的仓库规则 (.ohdev/policy.json)：分支 " +
                                         live_branch + " 受保护，禁止直接提交或推送";
                        }
                        break;
                    }
                }
            }
        }

        return out;
    }
};

}  // namespace ohagent

#endif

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
#include <map>
#include <string>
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

inline const char* category_label_zh(ActionCategory c) {
    switch (c) {
        case ActionCategory::ReadOnly: return "只读检查";
        case ActionCategory::LocalEditExec: return "副本内编辑与构建测试";
        case ActionCategory::GitCommit: return "本地 Git 提交";
        case ActionCategory::ExternalWrite: return "对外写入与推送";
        case ActionCategory::SensitiveResource: return "敏感资源与越界路径";
        case ActionCategory::SystemModify: return "系统与策略修改";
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

struct PolicyConfig {
    std::string project;
    std::string task_id;
    std::string workspace_root = "/workspace";
    std::string branch = "main";
    std::map<std::string, PolicyEffect> rules;

    static PolicyConfig default_for(const std::string& project,
                                    const std::string& task_id,
                                    const std::string& workspace_root,
                                    const std::string& branch) {
        PolicyConfig p;
        p.project = project;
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
        auto it = rules.find(category_name(c));
        if (it == rules.end()) return PolicyEffect::Deny;
        return it->second;
    }

    Json to_json() const {
        Json j = Json::object();
        j["version"] = 1;
        j["project"] = project;
        j["task_id"] = task_id;
        j["workspace_root"] = workspace_root;
        j["branch"] = branch;
        j["summary_zh"] = "默认仅允许在当前项目副本内读写、构建和测试；阻止越权路径、敏感凭据、系统修改和对外写入";
        Json r = Json::object();
        for (const auto& kv : rules) {
            r[kv.first] = effect_name(kv.second);
        }
        j["rules"] = std::move(r);
        return j;
    }

    static bool from_json(const Json& j, PolicyConfig& out) {
        if (!j.is_object()) return false;
        out = default_for(
            j.get_string("project", "default"),
            j.get_string("task_id", ""),
            j.get_string("workspace_root", "/workspace"),
            j.get_string("branch", "main"));
        const Json* r = j.get("rules");
        if (r && r->is_object()) {
            for (const auto& kv : r->as_object()) {
                out.rules[kv.first] = parse_effect(kv.second.string_or("deny"));
            }
        }
        return true;
    }
};

struct PolicyDecision {
    ActionCategory category = ActionCategory::ReadOnly;
    PolicyEffect effect = PolicyEffect::Allow;
    std::string reason;
    std::string scope;
    std::string sanitized_command;

    Json to_audit_json(const std::string& project, const std::string& task_id,
                       int64_t timestamp_ms = 0) const {
        Json j = Json::object();
        j["timestamp_ms"] = timestamp_ms;
        j["project"] = project;
        j["task_id"] = task_id;
        j["category"] = category_name(category);
        j["category_zh"] = category_label_zh(category);
        j["effect"] = effect_name(effect);
        j["reason"] = Redactor::redact(reason);
        j["scope"] = Redactor::redact(scope);
        j["command"] = Redactor::redact(sanitized_command);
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

    static bool is_sensitive_path(const std::string& p) {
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
        for (const char* pre : kBlockedPrefixes) {
            size_t len = std::strlen(pre);
            if (p.size() >= len && p.compare(0, len, pre) == 0) {
                return true;
            }
        }
        if (p.find("auth.json") != std::string::npos ||
            p.find("policy.json") != std::string::npos ||
            p.find(".codex/auth") != std::string::npos) {
            return true;
        }
        return false;
    }

    static bool is_allowed_readonly_runtime_path(const std::string& p) {
        static const char* const kAllowedRo[] = {
            "/bin", "/usr", "/lib", "/opt/dev", "/opt/zig", "/opt/codex",
            "/sources", "/dev/null", "/dev/zero", "/dev/urandom", "/dev/random",
            "/dev/stdin", "/dev/stdout", "/dev/stderr", "/dev/fd", "/proc/self"
        };
        for (const char* pre : kAllowedRo) {
            if (path_within(pre, p)) return true;
        }
        return false;
    }

    static bool is_allowed_writable_path(const std::string& p, const std::string& workspace_root) {
        return path_within(workspace_root, p) ||
               path_within("/tmp", p) ||
               path_within("/home/dev/.cache", p);
    }

    // Check whether a realpath/lexical target escapes workspace_root.
    static bool check_path_allowed(const std::string& raw_path,
                                   const std::string& workspace_root,
                                   const std::string& cwd,
                                   bool write_intent,
                                   std::string& reason_out) {
        if (raw_path.empty()) return true;
        std::string norm = normalize_lexical_path(raw_path, cwd);
        if (is_sensitive_path(norm)) {
            reason_out = "禁止访问敏感或受保护路径: " + norm;
            return false;
        }
        char resolved[PATH_MAX];
        if (realpath(raw_path.c_str(), resolved) != nullptr) {
            std::string real_str(resolved);
            if (is_sensitive_path(real_str)) {
                reason_out = "符号链接或真实路径指向敏感目录: " + real_str;
                return false;
            }
            if (write_intent) {
                if (!is_allowed_writable_path(real_str, workspace_root)) {
                    reason_out = "写入目标超出项目副本范围: " + real_str;
                    return false;
                }
            } else {
                if (!is_allowed_writable_path(real_str, workspace_root) &&
                    !is_allowed_readonly_runtime_path(real_str) &&
                    !path_within("/home/dev", real_str)) {
                    reason_out = "读取目标超出项目副本范围: " + real_str;
                    return false;
                }
            }
            return true;
        }
        // Target does not exist yet: check lexical normalized path and existing parent realpath.
        if (write_intent) {
            if (!is_allowed_writable_path(norm, workspace_root)) {
                reason_out = "写入路径超出项目副本范围: " + norm;
                return false;
            }
        } else {
            if (!is_allowed_writable_path(norm, workspace_root) &&
                !is_allowed_readonly_runtime_path(norm) &&
                !path_within("/home/dev", norm)) {
                reason_out = "访问路径超出项目副本范围: " + norm;
                return false;
            }
        }
        // Check nearest existing ancestor for symlink escape.
        std::string ancestor = norm;
        while (ancestor.size() > 1) {
            size_t slash = ancestor.rfind('/');
            if (slash == std::string::npos) break;
            ancestor = (slash == 0) ? "/" : ancestor.substr(0, slash);
            if (realpath(ancestor.c_str(), resolved) != nullptr) {
                std::string real_anc(resolved);
                if (is_sensitive_path(real_anc)) {
                    reason_out = "父目录符号链接指向敏感位置: " + real_anc;
                    return false;
                }
                if (write_intent && !is_allowed_writable_path(real_anc, workspace_root)) {
                    reason_out = "父目录符号链接越出项目副本: " + real_anc;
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

    static PolicyDecision evaluate_command(const PolicyConfig& policy,
                                           const std::string& command,
                                           const std::string& cwd = "",
                                           int depth = 0) {
        PolicyDecision best;
        best.category = ActionCategory::ReadOnly;
        best.effect = policy.rule_for(ActionCategory::ReadOnly);
        best.scope = policy.workspace_root;
        best.reason = "允许在项目副本内执行";
        best.sanitized_command = Redactor::redact(command);

        if (depth > 4) {
            best.category = ActionCategory::SensitiveResource;
            best.effect = PolicyEffect::Deny;
            best.reason = "嵌套命令层数过深，已拒绝";
            return best;
        }

        std::string eff_cwd = cwd.empty() ? policy.workspace_root : cwd;

        // Inspect inline sensitive references across the entire raw command (catches $() / backticks / redirects).
        if (command.find("auth.json") != std::string::npos ||
            command.find("/run/codex-home") != std::string::npos ||
            command.find("/data/dev/auth") != std::string::npos ||
            command.find("/etc/ohdev") != std::string::npos ||
            command.find("OPENAI_API_KEY") != std::string::npos ||
            command.find("CODEX_API_KEY") != std::string::npos ||
            command.find("CODEX_ACCESS_TOKEN") != std::string::npos ||
            command.find("/dev/hvc") != std::string::npos ||
            command.find("/dev/uinput") != std::string::npos ||
            command.find("/dev/ohvz") != std::string::npos) {
            best.category = ActionCategory::SensitiveResource;
            best.effect = policy.rule_for(ActionCategory::SensitiveResource);
            best.reason = "命令尝试读取或暴露敏感凭据、策略或宿主设备";
            return best;
        }

        // Extract and recursively check command substitutions $(...) and `...`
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
                PolicyDecision sub = evaluate_command(policy, inner, eff_cwd, depth + 1);
                if (effect_severity(sub.effect) > effect_severity(best.effect) ||
                    (sub.effect == best.effect && sub.category > best.category)) {
                    best = sub;
                    best.sanitized_command = Redactor::redact(command);
                }
            }
        }

        auto segments = split_segments(command);
        for (const auto& seg : segments) {
            auto tokens = tokenize(seg);
            if (tokens.empty()) continue;
            PolicyDecision d = evaluate_argv(policy, tokens, eff_cwd, depth);
            if (effect_severity(d.effect) > effect_severity(best.effect) ||
                (d.effect == best.effect && d.category > best.category)) {
                best = d;
                best.sanitized_command = Redactor::redact(command);
            }
        }
        return best;
    }

    static PolicyDecision evaluate_argv(const PolicyConfig& policy,
                                        const std::vector<std::string>& raw_tokens,
                                        const std::string& cwd = "",
                                        int depth = 0) {
        PolicyDecision out;
        out.scope = policy.workspace_root;
        std::string eff_cwd = cwd.empty() ? policy.workspace_root : cwd;

        // Reconstruct redacted command string for audit.
        std::string joined;
        for (size_t i = 0; i < raw_tokens.size(); ++i) {
            if (i > 0) joined.push_back(' ');
            joined += raw_tokens[i];
        }
        out.sanitized_command = Redactor::redact(joined);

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

        // Unwrap nested shell invocation: sh -c / bash -lc / env ...
        if (prog == "env" && idx + 1 < raw_tokens.size()) {
            std::vector<std::string> sub(raw_tokens.begin() + static_cast<ptrdiff_t>(idx + 1),
                                         raw_tokens.end());
            return evaluate_argv(policy, sub, eff_cwd, depth + 1);
        }
        if (prog == "sh" || prog == "bash" || prog == "ash" || prog == "ohdev-sh") {
            for (size_t i = idx + 1; i + 1 < raw_tokens.size(); ++i) {
                const std::string& flag = raw_tokens[i];
                if (flag == "-c" || flag == "-lc" || flag == "-ec" || flag == "-euc") {
                    PolicyDecision nested =
                        evaluate_command(policy, raw_tokens[i + 1], eff_cwd, depth + 1);
                    nested.sanitized_command = out.sanitized_command;
                    return nested;
                }
            }
        }

        // System modification tools — always system_modify.
        if (prog == "bm" || prog == "aa" || prog == "hdc" || prog == "mount" ||
            prog == "umount" || prog == "chroot" || prog == "insmod" || prog == "rmmod" ||
            prog == "reboot" || prog == "poweroff" || prog == "shutdown" ||
            prog == "passwd" || prog == "useradd" || prog == "su" || prog == "sudo" ||
            prog == "ohdev") {
            out.category = ActionCategory::SystemModify;
            out.effect = policy.rule_for(ActionCategory::SystemModify);
            out.reason = "禁止在项目任务中执行系统管理命令: " + prog;
            return out;
        }

        // Direct outbound transfer / remote shell tools — external_write.
        if (prog == "ssh" || prog == "scp" || prog == "sftp" || prog == "rsync" ||
            prog == "nc" || prog == "ncat" || prog == "socat" || prog == "telnet" ||
            prog == "ftp") {
            out.category = ActionCategory::ExternalWrite;
            out.effect = policy.rule_for(ActionCategory::ExternalWrite);
            out.reason = "禁止对外网络连接或远程写入工具: " + prog;
            return out;
        }

        // curl / wget: block outbound write methods or uploads (and by default external writes).
        if (prog == "curl" || prog == "wget") {
            out.category = ActionCategory::ExternalWrite;
            out.effect = policy.rule_for(ActionCategory::ExternalWrite);
            out.reason = "默认禁止项目命令直接发起外部网络请求: " + prog;
            return out;
        }

        // Check Git subcommands carefully.
        if (prog == "git") {
            std::string subcmd;
            for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
                const std::string& tok = raw_tokens[i];
                if (tok == "-C" || tok == "--git-dir" || tok == "--work-tree" || tok == "-c") {
                    if (i + 1 < raw_tokens.size()) {
                        std::string path_reason;
                        if (tok != "-c" &&
                            !check_path_allowed(raw_tokens[i + 1], policy.workspace_root, eff_cwd,
                                                false, path_reason)) {
                            out.category = ActionCategory::SensitiveResource;
                            out.effect = policy.rule_for(ActionCategory::SensitiveResource);
                            out.reason = path_reason;
                            return out;
                        }
                        ++i;
                    }
                    continue;
                }
                if (!tok.empty() && tok[0] == '-') continue;
                subcmd = tok;
                break;
            }

            if (subcmd == "push" || subcmd == "send-email" || subcmd == "remote") {
                if (subcmd == "remote") {
                    // Allow read-only `git remote` or `git remote -v`.
                    bool mutating = false;
                    for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
                        if (raw_tokens[i] == "add" || raw_tokens[i] == "set-url" ||
                            raw_tokens[i] == "remove" || raw_tokens[i] == "rm" ||
                            raw_tokens[i] == "rename") {
                            mutating = true;
                        }
                    }
                    if (!mutating) {
                        out.category = ActionCategory::ReadOnly;
                        out.effect = policy.rule_for(ActionCategory::ReadOnly);
                        out.reason = "允许只读查看 Git 远端";
                        return out;
                    }
                }
                out.category = ActionCategory::ExternalWrite;
                out.effect = policy.rule_for(ActionCategory::ExternalWrite);
                out.reason = "禁止未经授权的对外 Git 写入: git " + subcmd;
                return out;
            }
            if (subcmd == "commit" || subcmd == "tag" || subcmd == "merge" || subcmd == "rebase") {
                out.category = ActionCategory::GitCommit;
                out.effect = policy.rule_for(ActionCategory::GitCommit);
                out.reason = "本地 Git 提交操作需要确认: git " + subcmd;
                return out;
            }
            if (subcmd == "status" || subcmd == "diff" || subcmd == "log" || subcmd == "show" ||
                subcmd == "branch" || subcmd == "rev-parse" || subcmd == "ls-files" ||
                subcmd == "grep") {
                out.category = ActionCategory::ReadOnly;
                out.effect = policy.rule_for(ActionCategory::ReadOnly);
                out.reason = "允许只读 Git 查询";
                return out;
            }
            out.category = ActionCategory::LocalEditExec;
            out.effect = policy.rule_for(ActionCategory::LocalEditExec);
            out.reason = "允许在项目副本内执行本地 Git 操作";
            return out;
        }

        // Inspect all path-like arguments and redirection targets.
        bool write_cmd = (prog == "rm" || prog == "mv" || prog == "cp" || prog == "touch" ||
                          prog == "mkdir" || prog == "rmdir" || prog == "tee" || prog == "dd" ||
                          prog == "chmod" || prog == "chown" || prog == "ln" || prog == "sed" ||
                          prog == "patch" || prog == "python3" || prog == "zig" || prog == "make");
        for (size_t i = idx + 1; i < raw_tokens.size(); ++i) {
            std::string tok = raw_tokens[i];
            bool redirect_write = false;
            if (tok == ">" || tok == ">>" || tok == "1>" || tok == "2>" || tok == "&>") {
                if (i + 1 < raw_tokens.size()) {
                    tok = raw_tokens[++i];
                    redirect_write = true;
                } else {
                    continue;
                }
            } else if (tok.size() > 1 && tok[0] == '>') {
                tok = tok.substr(tok[1] == '>' ? 2 : 1);
                redirect_write = true;
            } else if (tok.size() > 2 && (tok[0] == '1' || tok[0] == '2') && tok[1] == '>') {
                tok = tok.substr(tok.size() > 2 && tok[2] == '>' ? 3 : 2);
                redirect_write = true;
            }
            if (tok.empty() || tok[0] == '-') continue;
            bool looks_path = (tok[0] == '/' || tok.find("..") != std::string::npos ||
                               tok.find('/') != std::string::npos || redirect_write);
            if (!looks_path) continue;
            std::string path_reason;
            if (!check_path_allowed(tok, policy.workspace_root, eff_cwd,
                                    write_cmd || redirect_write, path_reason)) {
                out.category = ActionCategory::SensitiveResource;
                out.effect = policy.rule_for(ActionCategory::SensitiveResource);
                out.reason = path_reason;
                return out;
            }
        }

        // Read-only commands vs local edit/build/test commands.
        if (prog == "ls" || prog == "cat" || prog == "head" || prog == "tail" ||
            prog == "grep" || prog == "rg" || prog == "find" || prog == "pwd" ||
            prog == "id" || prog == "uname" || prog == "wc" || prog == "stat" ||
            prog == "diff" || prog == "echo" || prog == "printf" || prog == "which") {
            out.category = ActionCategory::ReadOnly;
            out.effect = policy.rule_for(ActionCategory::ReadOnly);
            out.reason = "允许在项目副本内只读检查";
            return out;
        }

        out.category = ActionCategory::LocalEditExec;
        out.effect = policy.rule_for(ActionCategory::LocalEditExec);
        out.reason = "允许在选中项目副本内读写、构建和测试";
        return out;
    }
};

}  // namespace ohagent

#endif

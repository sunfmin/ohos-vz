#ifndef OHAGENT_PROJECT_POLICY_STORE_H
#define OHAGENT_PROJECT_POLICY_STORE_H

#include "agent_policy.h"
#include "json.h"
#include "redactor.h"
#include "task_store.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct TrustedProjectIdentity {
    std::string identity_id;
    std::string project_name;
    std::string repo_name;
    std::string canonical_workspace;
    std::string canonical_repo;
    int uid = -1;
    uint64_t workspace_ino = 0;
    uint64_t repo_ino = 0;

    static TrustedProjectIdentity compute(const std::string& project_name,
                                          int uid,
                                          const std::string& workspace_host_path,
                                          const std::string& repo_subdir) {
        TrustedProjectIdentity id;
        id.project_name = project_name;
        id.uid = uid;
        id.canonical_workspace = SharedPolicyEvaluator::canonical_path_or_self(workspace_host_path);
        std::string repo_dir = (repo_subdir.empty() || repo_subdir == ".")
                                   ? workspace_host_path
                                   : (workspace_host_path + "/" + repo_subdir);
        id.canonical_repo = SharedPolicyEvaluator::canonical_path_or_self(repo_dir);
        id.repo_name = (repo_subdir.empty() || repo_subdir == ".")
                           ? project_name
                           : SharedPolicyEvaluator::basename_of(repo_subdir);

        struct stat st_ws {};
        if (::lstat(id.canonical_workspace.c_str(), &st_ws) == 0) {
            id.workspace_ino = static_cast<uint64_t>(st_ws.st_ino);
        }
        struct stat st_repo {};
        if (::lstat(id.canonical_repo.c_str(), &st_repo) == 0) {
            id.repo_ino = static_cast<uint64_t>(st_repo.st_ino);
        }

        // Deterministic trusted fingerprint computed ONLY from host-side root-owned metadata
        // (never from files inside /workspace). Two same-named repos in different projects or
        // recreated directories get distinct identity_ids.
        std::string material1 = "v2|" + id.project_name + "|" + std::to_string(id.uid) + "|" +
                                id.canonical_workspace + "|" + std::to_string(id.workspace_ino);
        std::string material2 = id.canonical_repo + "|" + std::to_string(id.repo_ino) + "|" +
                                id.repo_name + "|" + std::to_string(id.uid);
        id.identity_id = "pid-" + fnv1a_hex(material1).substr(0, 12) + fnv1a_hex(material2).substr(0, 8);
        return id;
    }

    Json to_json() const {
        Json j = Json::object();
        j["identity_id"] = identity_id;
        j["project_name"] = project_name;
        j["repo_name"] = repo_name;
        j["canonical_workspace"] = canonical_workspace;
        j["canonical_repo"] = canonical_repo;
        j["uid"] = uid;
        j["workspace_ino"] = static_cast<int64_t>(workspace_ino);
        j["repo_ino"] = static_cast<int64_t>(repo_ino);
        return j;
    }

    static TrustedProjectIdentity from_json(const Json& j) {
        TrustedProjectIdentity id;
        if (!j.is_object()) return id;
        id.identity_id = j.get_string("identity_id");
        id.project_name = j.get_string("project_name");
        id.repo_name = j.get_string("repo_name");
        id.canonical_workspace = j.get_string("canonical_workspace");
        id.canonical_repo = j.get_string("canonical_repo");
        id.uid = static_cast<int>(j.get_int("uid", -1));
        id.workspace_ino = static_cast<uint64_t>(j.get_int("workspace_ino", 0));
        id.repo_ino = static_cast<uint64_t>(j.get_int("repo_ino", 0));
        return id;
    }
};

struct StoredProjectPolicy {
    TrustedProjectIdentity identity;
    std::map<std::string, PolicyEffect> base_rules;
    std::vector<RememberedRule> remembered_rules;
    int64_t updated_at = 0;

    static StoredProjectPolicy conservative_default(const TrustedProjectIdentity& id) {
        StoredProjectPolicy p;
        p.identity = id;
        p.base_rules["read_only"] = PolicyEffect::Allow;
        p.base_rules["local_edit_exec"] = PolicyEffect::Allow;
        p.base_rules["git_commit"] = PolicyEffect::Ask;
        p.base_rules["external_write"] = PolicyEffect::Deny;
        p.base_rules["sensitive_resource"] = PolicyEffect::Deny;
        p.base_rules["system_modify"] = PolicyEffect::Deny;
        p.updated_at = epoch_ms();
        return p;
    }

    int active_remembered_count() const {
        int n = 0;
        for (const auto& r : remembered_rules) {
            if (!r.revoked) ++n;
        }
        return n;
    }

    PolicyConfig build_effective_policy(const std::string& task_id,
                                        const std::string& workspace_root,
                                        const std::string& branch,
                                        const std::string& live_cwd) const {
        PolicyConfig cfg = PolicyConfig::default_for(
            identity.project_name, task_id, workspace_root, branch,
            identity.identity_id, identity.repo_name);
        for (const auto& kv : base_rules) {
            ActionCategory cat = ActionCategory::SensitiveResource;
            if (parse_category(kv.first, cat) && is_project_configurable_category(cat)) {
                cfg.rules[kv.first] = kv.second;
            }
        }
        // Hard invariant: sensitive_resource & system_modify stay locked to deny.
        cfg.rules["sensitive_resource"] = PolicyEffect::Deny;
        cfg.rules["system_modify"] = PolicyEffect::Deny;

        for (const auto& r : remembered_rules) {
            if (!r.revoked && r.project_identity == identity.identity_id) {
                cfg.remembered_rules.push_back(r);
            }
        }
        cfg.repo_overlay = SharedPolicyEvaluator::load_repo_overlay(
            cfg, live_cwd, identity.canonical_workspace);
        return cfg;
    }

    Json to_json() const {
        Json j = Json::object();
        j["version"] = 2;
        j["identity"] = identity.to_json();
        Json r = Json::object();
        for (const auto& kv : base_rules) {
            if (kv.first == "sensitive_resource" || kv.first == "system_modify") {
                r[kv.first] = "deny";
            } else {
                r[kv.first] = effect_name(kv.second);
            }
        }
        j["base_rules"] = std::move(r);
        Json rem = Json::array();
        for (const auto& rr : remembered_rules) rem.push_back(rr.to_json());
        j["remembered_rules"] = std::move(rem);
        j["updated_at"] = updated_at;
        return j;
    }

    static bool from_json(const Json& j, StoredProjectPolicy& out) {
        if (!j.is_object()) return false;
        const Json* idj = j.get("identity");
        if (!idj || !idj->is_object()) return false;
        TrustedProjectIdentity id = TrustedProjectIdentity::from_json(*idj);
        if (id.identity_id.empty()) return false;
        out = conservative_default(id);
        if (const Json* br = j.get("base_rules")) {
            if (br->is_object()) {
                for (const auto& kv : br->as_object()) {
                    ActionCategory cat = ActionCategory::SensitiveResource;
                    if (parse_category(kv.first, cat) && is_project_configurable_category(cat)) {
                        out.base_rules[kv.first] = parse_effect(kv.second.string_or("deny"));
                    }
                }
            }
        }
        out.base_rules["sensitive_resource"] = PolicyEffect::Deny;
        out.base_rules["system_modify"] = PolicyEffect::Deny;
        if (const Json* rem = j.get("remembered_rules")) {
            for (const auto& item : rem->as_array()) {
                RememberedRule rr;
                if (RememberedRule::from_json(item, rr) && rr.project_identity == id.identity_id) {
                    out.remembered_rules.push_back(std::move(rr));
                }
            }
        }
        out.updated_at = j.get_int("updated_at", 0);
        return true;
    }
};

class ProjectPolicyStore {
public:
    explicit ProjectPolicyStore(std::string state_dir) : state_dir_(std::move(state_dir)) {
        ensure_dir_recursive(policies_dir(), 0755);
    }

    std::string policies_dir() const { return state_dir_ + "/policies"; }

    std::string policy_file(const std::string& identity_id) const {
        return policies_dir() + "/" + identity_id + ".json";
    }

    std::string project_audit_file(const std::string& identity_id) const {
        return policies_dir() + "/" + identity_id + ".audit.jsonl";
    }

    StoredProjectPolicy load_or_default(const TrustedProjectIdentity& id) const {
        std::ifstream in(policy_file(id.identity_id));
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            Json j;
            if (Json::parse(ss.str(), j)) {
                StoredProjectPolicy p;
                if (StoredProjectPolicy::from_json(j, p) &&
                    p.identity.identity_id == id.identity_id) {
                    p.identity = id;
                    return p;
                }
            }
        }
        return StoredProjectPolicy::conservative_default(id);
    }

    bool save(const StoredProjectPolicy& policy) const {
        if (!ensure_dir_recursive(policies_dir(), 0755)) return false;
        return atomic_write_file(policy_file(policy.identity.identity_id),
                                 policy.to_json().dump() + "\n", 0644);
    }

    bool append_audit(const std::string& identity_id, const Json& entry) const {
        if (identity_id.empty()) return false;
        if (!ensure_dir_recursive(policies_dir(), 0755)) return false;
        std::string path = project_audit_file(identity_id);
        int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
        if (fd < 0) return false;
        std::string line = Redactor::redact(entry.dump()) + "\n";
        const char* p = line.data();
        size_t left = line.size();
        while (left > 0) {
            ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            p += n;
            left -= static_cast<size_t>(n);
        }
        ::close(fd);
        return left == 0;
    }

    std::vector<Json> load_audit(const std::string& identity_id, size_t max_entries = 100) const {
        std::vector<Json> out;
        std::ifstream in(project_audit_file(identity_id));
        if (!in) return out;
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            Json j;
            if (Json::parse(line, j) && j.is_object()) out.push_back(std::move(j));
        }
        if (out.size() > max_entries) {
            out.erase(out.begin(), out.begin() + static_cast<ptrdiff_t>(out.size() - max_entries));
        }
        return out;
    }

private:
    std::string state_dir_;
};

// Independent System Change Authorization & Rollback Manager.
// Completely separated from project policies: normal project permissions can NEVER authorize
// system modifications. Every system change requires explicit separate approval, has a short
// expiry timeout (never auto-executes on timeout/cancel), captures a before-snapshot, and
// supports deterministic rollback.
struct SystemChangeRecord {
    std::string change_id;
    std::string action_kind;      // runtime_setting | devspace_routing | system_config
    std::string title;
    std::string description;
    std::string scope;            // affected system path / component
    std::string target_key;       // bounded managed key (e.g. "ghostty_dev_entry", "codex_proxy_mode", "runtime_notice")
    std::string desired_value;
    std::string previous_value;
    bool previous_existed = false;
    std::string rollback_plan;
    std::string status = "pending";  // pending | applied | rolled_back | rejected | cancelled | expired
    std::string reason;
    int64_t created_at = 0;
    int64_t expires_at = 0;
    int64_t applied_at = 0;
    int64_t rolled_back_at = 0;
    bool rollback_available = false;

    Json to_json() const {
        Json j = Json::object();
        j["change_id"] = change_id;
        j["action_kind"] = action_kind;
        j["title"] = Redactor::redact(title);
        j["description"] = Redactor::redact(description);
        j["scope"] = Redactor::redact(scope);
        j["target_key"] = target_key;
        j["desired_value"] = Redactor::redact(desired_value);
        j["previous_value"] = Redactor::redact(previous_value);
        j["previous_existed"] = previous_existed;
        j["rollback_plan"] = Redactor::redact(rollback_plan);
        j["status"] = status;
        j["reason"] = Redactor::redact(reason);
        j["created_at"] = created_at;
        j["expires_at"] = expires_at;
        j["applied_at"] = applied_at;
        j["rolled_back_at"] = rolled_back_at;
        j["rollback_available"] = rollback_available;
        return j;
    }

    static bool from_json(const Json& j, SystemChangeRecord& out) {
        if (!j.is_object()) return false;
        out = SystemChangeRecord{};
        out.change_id = j.get_string("change_id");
        out.action_kind = j.get_string("action_kind", "runtime_setting");
        out.title = j.get_string("title");
        out.description = j.get_string("description");
        out.scope = j.get_string("scope");
        out.target_key = j.get_string("target_key");
        out.desired_value = j.get_string("desired_value");
        out.previous_value = j.get_string("previous_value");
        out.previous_existed = j.get_bool("previous_existed", false);
        out.rollback_plan = j.get_string("rollback_plan");
        out.status = j.get_string("status", "pending");
        out.reason = j.get_string("reason");
        out.created_at = j.get_int("created_at", 0);
        out.expires_at = j.get_int("expires_at", 0);
        out.applied_at = j.get_int("applied_at", 0);
        out.rolled_back_at = j.get_int("rolled_back_at", 0);
        out.rollback_available = j.get_bool("rollback_available", false);
        return !out.change_id.empty();
    }
};

class SystemChangeManager {
public:
    SystemChangeManager(std::string dev_root, std::string state_dir)
        : dev_root_(std::move(dev_root)), state_dir_(std::move(state_dir)) {
        ensure_dir_recursive(snapshots_dir(), 0755);
        ensure_dir_recursive(managed_system_dir(), 0755);
        load();
    }

    std::string records_file() const { return state_dir_ + "/system_changes.json"; }
    std::string snapshots_dir() const { return state_dir_ + "/system-snapshots"; }
    std::string managed_system_dir() const { return dev_root_ + "/runtime/system-config"; }

    static bool valid_key(const std::string& k) {
        if (k.empty() || k.size() > 48) return false;
        for (unsigned char c : k) {
            if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
        }
        return k[0] != '.' && k.find("..") == std::string::npos;
    }

    std::string target_file_for_key(const std::string& key) const {
        return managed_system_dir() + "/" + key + ".conf";
    }

    void expire_stale(std::vector<SystemChangeRecord>& newly_expired) {
        int64_t now = epoch_ms();
        bool changed = false;
        for (auto& rec : records_) {
            if (rec.status == "pending" && rec.expires_at > 0 && now >= rec.expires_at) {
                rec.status = "expired";
                rec.reason = "系统变更授权已超时，不会自动执行";
                newly_expired.push_back(rec);
                changed = true;
            }
        }
        if (changed) save();
    }

    bool request_change(const std::string& action_kind,
                        const std::string& title,
                        const std::string& description,
                        const std::string& target_key,
                        const std::string& desired_value,
                        int64_t timeout_ms,
                        SystemChangeRecord& out,
                        std::string& err_out) {
        if (!valid_key(target_key)) {
            err_out = "无效的系统配置项名称";
            return false;
        }
        int64_t now = epoch_ms();
        int64_t ttl = (timeout_ms > 0) ? timeout_ms : 60000;
        SystemChangeRecord rec;
        rec.change_id = "sys-" + std::to_string(records_.size() + 1) + "-" +
                        fnv1a_hex(target_key + "|" + std::to_string(now)).substr(0, 6);
        rec.action_kind = action_kind.empty() ? "runtime_setting" : action_kind;
        rec.title = title.empty() ? ("系统配置变更: " + target_key) : title;
        rec.description = description.empty() ? ("更新系统配置 " + target_key) : description;
        rec.target_key = target_key;
        rec.desired_value = desired_value;
        rec.scope = target_file_for_key(target_key) + "（独立系统级变更，不受普通项目许可控制）";
        rec.rollback_plan = "应用前自动保存系统快照到 " + snapshots_dir() + "/" + rec.change_id +
                            ".json，随时可一键恢复变更前文件状态";
        rec.status = "pending";
        rec.reason = "等待独立系统授权确认（超时或取消均不会自动执行）";
        rec.created_at = now;
        rec.expires_at = now + ttl;
        records_.push_back(rec);
        save();
        out = rec;
        return true;
    }

    bool resolve_change(const std::string& change_id,
                        const std::string& action,
                        SystemChangeRecord& out,
                        std::string& err_out) {
        std::vector<SystemChangeRecord> expired_tmp;
        expire_stale(expired_tmp);

        SystemChangeRecord* target = find(change_id);
        if (!target) {
            err_out = "未找到系统变更请求: " + change_id;
            return false;
        }
        if (target->status != "pending") {
            err_out = "系统变更请求已结束（当前状态: " + target->status + "），不会再次执行";
            out = *target;
            return false;
        }
        if (action == "reject") {
            target->status = "rejected";
            target->reason = "用户已拒绝该系统变更，系统未作任何修改";
            save();
            out = *target;
            return true;
        }
        if (action == "cancel") {
            target->status = "cancelled";
            target->reason = "用户已取消该系统变更，后续不会自动执行";
            save();
            out = *target;
            return true;
        }
        if (action != "approve_and_apply") {
            err_out = "不支持的系统变更动作: " + action;
            return false;
        }

        // Capture rollback snapshot before touching the system file.
        ensure_dir_recursive(managed_system_dir(), 0755);
        ensure_dir_recursive(snapshots_dir(), 0755);
        std::string path = target_file_for_key(target->target_key);
        struct stat st {};
        target->previous_existed = (::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode));
        target->previous_value.clear();
        if (target->previous_existed) {
            std::ifstream in(path);
            std::ostringstream ss;
            ss << in.rdbuf();
            target->previous_value = ss.str();
        }

        Json snap = Json::object();
        snap["change_id"] = target->change_id;
        snap["target_path"] = path;
        snap["existed"] = target->previous_existed;
        snap["content"] = target->previous_value;
        snap["captured_at"] = epoch_ms();
        if (!atomic_write_file(snapshots_dir() + "/" + target->change_id + ".json",
                               snap.dump() + "\n", 0600)) {
            err_out = "保存系统回退快照失败，已中止应用";
            return false;
        }

        if (!atomic_write_file(path, target->desired_value + "\n", 0644)) {
            err_out = "写入受管系统配置失败";
            return false;
        }

        target->status = "applied";
        target->applied_at = epoch_ms();
        target->rollback_available = true;
        target->reason = "已通过独立系统授权并生效，可随时一键回退到变更前快照";
        save();
        out = *target;
        return true;
    }

    bool rollback_change(const std::string& change_id,
                         SystemChangeRecord& out,
                         std::string& err_out) {
        SystemChangeRecord* target = find(change_id);
        if (!target) {
            err_out = "未找到系统变更记录: " + change_id;
            return false;
        }
        if (target->status != "applied" || !target->rollback_available) {
            err_out = "该系统变更当前不可回退（状态: " + target->status + "）";
            out = *target;
            return false;
        }
        std::string snap_path = snapshots_dir() + "/" + target->change_id + ".json";
        std::ifstream in(snap_path);
        if (!in) {
            err_out = "缺少回退快照文件";
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        Json snap;
        if (!Json::parse(ss.str(), snap) || !snap.is_object()) {
            err_out = "回退快照格式损坏";
            return false;
        }
        std::string path = target_file_for_key(target->target_key);
        bool existed = snap.get_bool("existed", false);
        if (existed) {
            std::string prev = snap.get_string("content");
            if (!atomic_write_file(path, prev, 0644)) {
                err_out = "恢复变更前系统配置失败";
                return false;
            }
        } else {
            ::unlink(path.c_str());
        }
        target->status = "rolled_back";
        target->rolled_back_at = epoch_ms();
        target->rollback_available = false;
        target->reason = existed ? "已从快照回退系统配置到变更前版本"
                                 : "已回退并移除新增的系统配置文件";
        save();
        out = *target;
        return true;
    }

    const std::vector<SystemChangeRecord>& records() const { return records_; }

    Json to_json_array() const {
        Json arr = Json::array();
        for (const auto& r : records_) arr.push_back(r.to_json());
        return arr;
    }

private:
    std::string dev_root_;
    std::string state_dir_;
    std::vector<SystemChangeRecord> records_;

    SystemChangeRecord* find(const std::string& id) {
        for (auto& r : records_) {
            if (r.change_id == id) return &r;
        }
        return nullptr;
    }

    void load() {
        records_.clear();
        std::ifstream in(records_file());
        if (!in) return;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json j;
        if (!Json::parse(ss.str(), j) || !j.is_object()) return;
        if (const Json* arr = j.get("changes")) {
            for (const auto& item : arr->as_array()) {
                SystemChangeRecord r;
                if (SystemChangeRecord::from_json(item, r)) records_.push_back(std::move(r));
            }
        }
    }

    void save() const {
        Json root = Json::object();
        root["version"] = 1;
        root["changes"] = to_json_array();
        atomic_write_file(records_file(), root.dump() + "\n", 0644);
    }
};

}  // namespace ohagent

#endif

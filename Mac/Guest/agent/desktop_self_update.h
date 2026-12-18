#ifndef OHAGENT_DESKTOP_SELF_UPDATE_H
#define OHAGENT_DESKTOP_SELF_UPDATE_H

#include "agent_policy.h"
#include "json.h"
#include "redactor.h"
#include "task_store.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct DesktopControlTarget {
    std::string id;
    std::string label;
    std::string description;
    std::string source_file;
    int source_line = 1;
    // Normalized [0..1] bounding box so portrait & landscape map to the same control.
    double nx = 0.0;
    double ny = 0.0;
    double nw = 1.0;
    double nh = 0.2;

    Json to_json() const {
        Json j = Json::object();
        j["id"] = id;
        j["label"] = label;
        j["description"] = description;
        j["source_file"] = source_file;
        j["source_line"] = source_line;
        Json r = Json::object();
        r["nx"] = nx;
        r["ny"] = ny;
        r["nw"] = nw;
        r["nh"] = nh;
        j["norm_rect"] = std::move(r);
        return j;
    }
};

struct DesktopRecoverabilityProof {
    bool proved = false;
    bool stable_ok = false;
    std::string stable_bundle = "com.sunfmin.agent";
    std::string stable_version = "1.0.0";
    bool rescue_ok = false;
    std::string rescue_entry = "com.sunfmin.desktop";
    bool cli_ok = false;
    bool snapshot_ok = false;
    std::string recovery_command = "/data/tools/ohdesktop recover";
    int64_t checked_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["proved"] = proved;
        j["stable_ok"] = stable_ok;
        j["stable_bundle"] = stable_bundle;
        j["stable_version"] = stable_version;
        j["rescue_ok"] = rescue_ok;
        j["rescue_entry"] = rescue_entry;
        j["cli_ok"] = cli_ok;
        j["snapshot_ok"] = snapshot_ok;
        j["recovery_command"] = recovery_command;
        j["checked_at"] = checked_at;
        return j;
    }

    static DesktopRecoverabilityProof from_json(const Json& j) {
        DesktopRecoverabilityProof p;
        if (!j.is_object()) return p;
        p.proved = j.get_bool("proved", false);
        p.stable_ok = j.get_bool("stable_ok", false);
        p.stable_bundle = j.get_string("stable_bundle", "com.sunfmin.agent");
        p.stable_version = j.get_string("stable_version", "1.0.0");
        p.rescue_ok = j.get_bool("rescue_ok", false);
        p.rescue_entry = j.get_string("rescue_entry", "com.sunfmin.desktop");
        p.cli_ok = j.get_bool("cli_ok", false);
        p.snapshot_ok = j.get_bool("snapshot_ok", false);
        p.recovery_command = j.get_string("recovery_command", "/data/tools/ohdesktop recover");
        p.checked_at = j.get_int("checked_at", 0);
        return p;
    }
};

struct DesktopRecoveryEvent {
    std::string event_id;
    std::string reason;  // build_failed | launch_crash | update_interrupted | unresponsive | manual_undo | manual_rescue
    std::string from_bundle;
    std::string from_version;
    std::string to_bundle = "com.sunfmin.agent";
    std::string to_version = "1.0.0";
    std::string recovery_command = "/data/tools/ohdesktop recover";
    int64_t duration_ms = 0;
    bool entered_bad_desktop = false;
    bool projects_intact = true;
    bool auth_intact = true;
    int64_t timestamp_ms = 0;

    Json to_json() const {
        Json j = Json::object();
        j["event_id"] = event_id;
        j["reason"] = reason;
        j["from_bundle"] = from_bundle;
        j["from_version"] = from_version;
        j["to_bundle"] = to_bundle;
        j["to_version"] = to_version;
        j["recovery_command"] = recovery_command;
        j["duration_ms"] = duration_ms;
        j["entered_bad_desktop"] = entered_bad_desktop;
        j["projects_intact"] = projects_intact;
        j["auth_intact"] = auth_intact;
        j["timestamp_ms"] = timestamp_ms;
        return j;
    }

    static DesktopRecoveryEvent from_json(const Json& j) {
        DesktopRecoveryEvent e;
        if (!j.is_object()) return e;
        e.event_id = j.get_string("event_id");
        e.reason = j.get_string("reason");
        e.from_bundle = j.get_string("from_bundle");
        e.from_version = j.get_string("from_version");
        e.to_bundle = j.get_string("to_bundle", "com.sunfmin.agent");
        e.to_version = j.get_string("to_version", "1.0.0");
        e.recovery_command = j.get_string("recovery_command", "/data/tools/ohdesktop recover");
        e.duration_ms = j.get_int("duration_ms", 0);
        e.entered_bad_desktop = j.get_bool("entered_bad_desktop", false);
        e.projects_intact = j.get_bool("projects_intact", true);
        e.auth_intact = j.get_bool("auth_intact", true);
        e.timestamp_ms = j.get_int("timestamp_ms", 0);
        return e;
    }
};

struct DesktopUpdateProposal {
    std::string proposal_id;
    std::string status = "idle";  // idle | draft | generating | ready_for_auth | test_failed | build_failed | trying | kept | rolled_back | rejected | cancelled | expired
    std::string trigger_source = "prompt";  // circle | prompt | circle_and_prompt
    std::string prompt;
    std::string control_id;
    std::string control_label;
    std::string source_file;
    int source_line = 1;
    std::string selection_summary;
    std::string diff_text;
    std::string diff_sha256;
    std::vector<std::string> changed_files;
    std::vector<std::string> risks;
    bool test_passed = false;
    int test_exit_code = -1;
    std::string test_summary;
    DesktopRecoverabilityProof proof;
    std::string auth_request_id;
    std::string auth_status = "none";  // none | pending | approved | rejected | cancelled | expired
    int64_t auth_expires_at = 0;
    std::string auth_reason;
    std::string candidate_release;
    std::string candidate_version;
    std::string candidate_sha256;
    std::string trial_nonce;
    std::string model_summary;
    int64_t created_at = 0;
    int64_t updated_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["proposal_id"] = proposal_id;
        j["status"] = status;
        j["trigger_source"] = trigger_source;
        j["prompt"] = Redactor::redact(prompt);
        j["control_id"] = control_id;
        j["control_label"] = control_label;
        j["source_file"] = source_file;
        j["source_line"] = source_line;
        j["selection_summary"] = selection_summary;
        j["diff_text"] = Redactor::redact(diff_text);
        j["diff_sha256"] = diff_sha256;
        Json cf = Json::array();
        for (const auto& f : changed_files) cf.push_back(f);
        j["changed_files"] = std::move(cf);
        Json rk = Json::array();
        for (const auto& r : risks) rk.push_back(r);
        j["risks"] = std::move(rk);
        j["test_passed"] = test_passed;
        j["test_exit_code"] = test_exit_code;
        j["test_summary"] = Redactor::redact(test_summary);
        j["proof"] = proof.to_json();
        j["auth_request_id"] = auth_request_id;
        j["auth_status"] = auth_status;
        j["auth_expires_at"] = auth_expires_at;
        j["auth_reason"] = auth_reason;
        j["candidate_release"] = candidate_release;
        j["candidate_version"] = candidate_version;
        j["candidate_sha256"] = candidate_sha256;
        j["trial_nonce"] = trial_nonce;
        j["model_summary"] = Redactor::redact(model_summary);
        j["created_at"] = created_at;
        j["updated_at"] = updated_at;
        return j;
    }

    static DesktopUpdateProposal from_json(const Json& j) {
        DesktopUpdateProposal p;
        if (!j.is_object()) return p;
        p.proposal_id = j.get_string("proposal_id");
        p.status = j.get_string("status", "idle");
        p.trigger_source = j.get_string("trigger_source", "prompt");
        p.prompt = j.get_string("prompt");
        p.control_id = j.get_string("control_id");
        p.control_label = j.get_string("control_label");
        p.source_file = j.get_string("source_file");
        p.source_line = static_cast<int>(j.get_int("source_line", 1));
        p.selection_summary = j.get_string("selection_summary");
        p.diff_text = j.get_string("diff_text");
        p.diff_sha256 = j.get_string("diff_sha256");
        if (const Json* arr = j.get("changed_files")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) p.changed_files.push_back(item.as_string());
            }
        }
        if (const Json* arr = j.get("risks")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) p.risks.push_back(item.as_string());
            }
        }
        p.test_passed = j.get_bool("test_passed", false);
        p.test_exit_code = static_cast<int>(j.get_int("test_exit_code", -1));
        p.test_summary = j.get_string("test_summary");
        if (const Json* pr = j.get("proof")) {
            p.proof = DesktopRecoverabilityProof::from_json(*pr);
        }
        p.auth_request_id = j.get_string("auth_request_id");
        p.auth_status = j.get_string("auth_status", "none");
        p.auth_expires_at = j.get_int("auth_expires_at", 0);
        p.auth_reason = j.get_string("auth_reason");
        p.candidate_release = j.get_string("candidate_release");
        p.candidate_version = j.get_string("candidate_version");
        p.candidate_sha256 = j.get_string("candidate_sha256");
        p.trial_nonce = j.get_string("trial_nonce");
        p.model_summary = j.get_string("model_summary");
        p.created_at = j.get_int("created_at", 0);
        p.updated_at = j.get_int("updated_at", 0);
        return p;
    }
};

struct DesktopSelfUpdateState {
    std::string active_channel = "stable";  // stable | candidate
    std::string active_bundle = "com.sunfmin.agent";
    std::string stable_bundle = "com.sunfmin.agent";
    std::string stable_version = "1.0.0";
    std::string candidate_bundle = "com.sunfmin.agent.candidate";
    std::string candidate_release;
    std::string candidate_version;
    std::string kept_release;
    bool candidate_disabled = false;
    bool trial_pending = false;
    bool first_frame_ok = false;
    int64_t trial_started_at = 0;
    int64_t startup_timeout_ms = 15000;
    int64_t hang_timeout_ms = 15000;
    int64_t last_heartbeat_ms = 0;
    std::string last_boot_id;
    std::string last_error;
    DesktopRecoverabilityProof last_proof;
    DesktopUpdateProposal proposal;
    DesktopRecoveryEvent last_recovery;
    std::vector<DesktopRecoveryEvent> recovery_history;
    int64_t updated_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["version"] = 1;
        j["active_channel"] = active_channel;
        j["active_bundle"] = active_bundle;
        j["stable_bundle"] = stable_bundle;
        j["stable_version"] = stable_version;
        j["candidate_bundle"] = candidate_bundle;
        j["candidate_release"] = candidate_release;
        j["candidate_version"] = candidate_version;
        j["kept_release"] = kept_release;
        j["candidate_disabled"] = candidate_disabled;
        j["trial_pending"] = trial_pending;
        j["first_frame_ok"] = first_frame_ok;
        j["trial_started_at"] = trial_started_at;
        j["startup_timeout_ms"] = startup_timeout_ms;
        j["hang_timeout_ms"] = hang_timeout_ms;
        j["last_heartbeat_ms"] = last_heartbeat_ms;
        j["last_boot_id"] = last_boot_id;
        j["last_error"] = Redactor::redact(last_error);
        j["last_proof"] = last_proof.to_json();
        j["proposal"] = proposal.to_json();
        j["last_recovery"] = last_recovery.to_json();
        Json hist = Json::array();
        for (const auto& ev : recovery_history) hist.push_back(ev.to_json());
        j["recovery_history"] = std::move(hist);
        j["updated_at"] = updated_at;
        return j;
    }

    static DesktopSelfUpdateState from_json(const Json& j) {
        DesktopSelfUpdateState s;
        if (!j.is_object()) return s;
        s.active_channel = j.get_string("active_channel", "stable");
        if (s.active_channel != "stable" && s.active_channel != "candidate") {
            s.active_channel = "stable";
        }
        s.active_bundle = j.get_string("active_bundle", "com.sunfmin.agent");
        s.stable_bundle = j.get_string("stable_bundle", "com.sunfmin.agent");
        s.stable_version = j.get_string("stable_version", "1.0.0");
        s.candidate_bundle = j.get_string("candidate_bundle", "com.sunfmin.agent.candidate");
        s.candidate_release = j.get_string("candidate_release");
        s.candidate_version = j.get_string("candidate_version");
        s.kept_release = j.get_string("kept_release");
        s.candidate_disabled = j.get_bool("candidate_disabled", false);
        s.trial_pending = j.get_bool("trial_pending", false);
        s.first_frame_ok = j.get_bool("first_frame_ok", false);
        s.trial_started_at = j.get_int("trial_started_at", 0);
        s.startup_timeout_ms = j.get_int("startup_timeout_ms", 15000);
        s.hang_timeout_ms = j.get_int("hang_timeout_ms", 15000);
        s.last_heartbeat_ms = j.get_int("last_heartbeat_ms", 0);
        s.last_boot_id = j.get_string("last_boot_id");
        s.last_error = j.get_string("last_error");
        if (const Json* lp = j.get("last_proof")) {
            s.last_proof = DesktopRecoverabilityProof::from_json(*lp);
        }
        if (const Json* pr = j.get("proposal")) {
            s.proposal = DesktopUpdateProposal::from_json(*pr);
        }
        if (const Json* lr = j.get("last_recovery")) {
            s.last_recovery = DesktopRecoveryEvent::from_json(*lr);
        }
        if (const Json* arr = j.get("recovery_history")) {
            for (const auto& item : arr->as_array()) {
                s.recovery_history.push_back(DesktopRecoveryEvent::from_json(item));
            }
        }
        s.updated_at = j.get_int("updated_at", 0);
        return s;
    }
};

class DesktopSelfUpdateManager {
public:
    DesktopSelfUpdateManager(std::string dev_root, std::string state_dir, std::string auth_dir)
        : dev_root_(std::move(dev_root)),
          state_dir_(std::move(state_dir)),
          auth_dir_(std::move(auth_dir)) {
        ensure_dir_recursive(state_dir_, 0755);
        ensure_dir_recursive(snapshots_dir(), 0755);
        load();
    }

    std::string state_file() const { return state_dir_ + "/desktop_self_update.json"; }
    std::string active_bundle_file() const { return state_dir_ + "/desktop-active.bundle"; }
    std::string tx_state_file() const { return state_dir_ + "/desktop-tx.state"; }
    std::string trial_pending_file() const { return state_dir_ + "/desktop-trial.pending"; }
    std::string disabled_flag_file() const { return state_dir_ + "/desktop-candidate.disabled"; }
    std::string snapshots_dir() const { return state_dir_ + "/desktop-snapshots"; }
    std::string last_recovery_file() const { return state_dir_ + "/last-desktop-recovery.json"; }

    static std::vector<DesktopControlTarget> control_catalog() {
        return {
            {
                "desktop_topbar",
                "开发桌面顶栏",
                "顶部模式徽标、主题、应用抽屉、改桌面与授权入口",
                "entry/src/main/ets/Home.ets",
                1785,
                0.0, 0.0, 1.0, 0.12
            },
            {
                "coord_greeting_card",
                "总管欢迎卡片",
                "冷启动与现场恢复说明卡片",
                "entry/src/main/ets/Home.ets",
                2175,
                0.02, 0.12, 0.96, 0.14
            },
            {
                "coord_waiting_card",
                "待确认 / 需拍板任务区",
                "等待人类拍板的任务提醒与一键接手入口",
                "entry/src/main/ets/Home.ets",
                2205,
                0.02, 0.26, 0.96, 0.16
            },
            {
                "coord_task_header",
                "活跃任务会话栏（按需确认排序入口）",
                "活跃任务列表标题栏与按需确认排序切换逻辑",
                "entry/src/main/ets/DesktopTaskSort.ets",
                1,
                0.02, 0.42, 0.96, 0.36
            },
        };
    }

    static Json controls_json() {
        Json arr = Json::array();
        for (const auto& c : control_catalog()) arr.push_back(c.to_json());
        return arr;
    }

    static DesktopControlTarget map_selection(double x, double y, double w, double h,
                                              double vw, double vh,
                                              const std::string& explicit_control_id = "") {
        auto catalog = control_catalog();
        if (!explicit_control_id.empty()) {
            for (const auto& c : catalog) {
                if (c.id == explicit_control_id) return c;
            }
        }
        if (vw <= 0.0) vw = 1280.0;
        if (vh <= 0.0) vh = 800.0;
        double sx1 = std::max(0.0, std::min(1.0, x / vw));
        double sy1 = std::max(0.0, std::min(1.0, y / vh));
        double sx2 = std::max(sx1, std::min(1.0, (x + std::max(1.0, w)) / vw));
        double sy2 = std::max(sy1, std::min(1.0, (y + std::max(1.0, h)) / vh));
        double cx = (sx1 + sx2) * 0.5;
        double cy = (sy1 + sy2) * 0.5;

        double best_score = -1.0;
        DesktopControlTarget best = catalog.back();
        for (const auto& c : catalog) {
            double ix1 = std::max(sx1, c.nx);
            double iy1 = std::max(sy1, c.ny);
            double ix2 = std::min(sx2, c.nx + c.nw);
            double iy2 = std::min(sy2, c.ny + c.nh);
            double inter = std::max(0.0, ix2 - ix1) * std::max(0.0, iy2 - iy1);
            double dist = std::hypot(cx - (c.nx + c.nw * 0.5), cy - (c.ny + c.nh * 0.5));
            double score = inter * 100.0 - dist;
            if (score > best_score) {
                best_score = score;
                best = c;
            }
        }
        return best;
    }

    static bool looks_like_desktop_self_modify_prompt(const std::string& prompt) {
        if (prompt.empty()) return false;
        return prompt.find("按需确认排序") != std::string::npos ||
               prompt.find("确认排序的任务入口") != std::string::npos ||
               prompt.find("修改桌面") != std::string::npos ||
               prompt.find("改桌面") != std::string::npos ||
               prompt.find("开发桌面") != std::string::npos;
    }

    static std::vector<std::string> build_risk_summary(const std::vector<std::string>& changed_files,
                                                       const DesktopRecoverabilityProof& proof) {
        std::vector<std::string> risks;
        risks.push_back("仅作用于独立候选桌面包 com.sunfmin.agent.candidate；稳定版 com.sunfmin.agent、自适应 Home (com.sunfmin.desktop) 与 Ghostty 保持原样不可覆盖。");
        risks.push_back("需要独立系统级授权（system_modify），普通项目许可与全局推荐设置均不可代替。");
        if (!changed_files.empty()) {
            std::string list;
            for (size_t i = 0; i < changed_files.size() && i < 6; ++i) {
                if (i > 0) list += ", ";
                list += changed_files[i];
            }
            risks.push_back("本次改动文件（" + std::to_string(changed_files.size()) + " 个）：" + list);
        }
        if (proof.proved) {
            risks.push_back("已预先证明可恢复：稳定版 " + proof.stable_bundle + " (" + proof.stable_version +
                            ") 与独立救援入口 (" + proof.rescue_entry + ") 就绪；崩溃、中断或无响应将自动恢复，手动恢复命令：" +
                            proof.recovery_command);
        } else {
            risks.push_back("警告：尚未通过可恢复性预检，系统将禁止激活候选桌面。");
        }
        return risks;
    }

    const DesktopSelfUpdateState& state() const { return state_; }
    DesktopSelfUpdateState& mutable_state() { return state_; }

    bool file_exists(const std::string& p) const {
        struct stat st {};
        return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

    bool dir_exists(const std::string& p) const {
        struct stat st {};
        return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    }

    bool tx_dirty() const { return file_exists(tx_state_file()); }
    bool trial_pending_flag() const { return file_exists(trial_pending_file()); }
    bool candidate_disabled_flag() const { return file_exists(disabled_flag_file()); }

    void sync_flags_from_disk() {
        state_.candidate_disabled = candidate_disabled_flag();
        std::ifstream in(active_bundle_file());
        if (in) {
            std::string line;
            if (std::getline(in, line)) {
                while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) {
                    line.pop_back();
                }
                if (line == state_.candidate_bundle && !state_.candidate_disabled) {
                    state_.active_channel = "candidate";
                    state_.active_bundle = state_.candidate_bundle;
                } else if (line == state_.stable_bundle) {
                    state_.active_channel = "stable";
                    state_.active_bundle = state_.stable_bundle;
                }
            }
        }
        if (state_.candidate_disabled) {
            state_.active_channel = "stable";
            state_.active_bundle = state_.stable_bundle;
            state_.trial_pending = false;
        }
    }

    DesktopUpdateProposal prepare_proposal(const std::string& prompt,
                                           bool has_selection,
                                           double x, double y, double w, double h,
                                           double vw, double vh,
                                           const std::string& explicit_control_id,
                                           const DesktopRecoverabilityProof& proof) {
        int64_t now = epoch_ms();
        DesktopUpdateProposal prop;
        prop.proposal_id = "dsu-" + std::to_string(now % 1000000) + "-" +
                           fnv1a_hex(prompt + "|" + std::to_string(now)).substr(0, 6);
        prop.status = "draft";
        if (has_selection && !prompt.empty()) prop.trigger_source = "circle_and_prompt";
        else if (has_selection) prop.trigger_source = "circle";
        else prop.trigger_source = "prompt";

        DesktopControlTarget ctrl = map_selection(x, y, w, h, vw, vh,
                                                  explicit_control_id.empty() && !has_selection
                                                      ? "coord_task_header"
                                                      : explicit_control_id);
        prop.control_id = ctrl.id;
        prop.control_label = ctrl.label;
        prop.source_file = ctrl.source_file;
        prop.source_line = ctrl.source_line;
        prop.prompt = prompt.empty() ? "给我一个按需确认排序的任务入口" : prompt;
        if (has_selection) {
            std::ostringstream ss;
            ss << "圈选控件「" << ctrl.label << "」(" << static_cast<int>(x) << "," << static_cast<int>(y)
               << " " << static_cast<int>(w) << "x" << static_cast<int>(h) << " @ "
               << static_cast<int>(vw) << "x" << static_cast<int>(vh) << ") -> "
               << ctrl.source_file << ":" << ctrl.source_line;
            prop.selection_summary = ss.str();
        } else {
            prop.selection_summary = "目标控件「" + ctrl.label + "」-> " + ctrl.source_file + ":" +
                                     std::to_string(ctrl.source_line);
        }
        prop.proof = proof;
        prop.risks = build_risk_summary({}, proof);
        prop.created_at = now;
        prop.updated_at = now;

        state_.last_proof = proof;
        state_.proposal = prop;
        state_.last_error.clear();
        state_.updated_at = now;
        save();
        return prop;
    }

    bool cancel_proposal(const std::string& proposal_id) {
        if (!proposal_id.empty() && state_.proposal.proposal_id != proposal_id) return false;
        state_.proposal.status = "cancelled";
        state_.proposal.auth_status = "cancelled";
        state_.proposal.auth_reason = "用户已取消桌面自修改草稿，未修改系统组件";
        state_.proposal.updated_at = epoch_ms();
        state_.updated_at = state_.proposal.updated_at;
        save();
        return true;
    }

    void record_generation_result(const std::string& proposal_id,
                                  bool test_passed,
                                  int test_exit_code,
                                  const std::string& test_summary,
                                  const std::string& diff_text,
                                  const std::vector<std::string>& changed_files,
                                  const std::string& model_summary,
                                  const DesktopRecoverabilityProof& proof,
                                  int64_t auth_timeout_ms = 120000) {
        int64_t now = epoch_ms();
        if (state_.proposal.proposal_id != proposal_id) {
            state_.proposal.proposal_id = proposal_id;
        }
        state_.proposal.test_passed = test_passed;
        state_.proposal.test_exit_code = test_exit_code;
        state_.proposal.test_summary = test_summary;
        state_.proposal.diff_text = diff_text;
        state_.proposal.diff_sha256 = fnv1a_hex(diff_text + "|" + std::to_string(changed_files.size()));
        state_.proposal.changed_files = changed_files;
        state_.proposal.model_summary = model_summary;
        state_.proposal.proof = proof;
        state_.proposal.risks = build_risk_summary(changed_files, proof);
        state_.proposal.updated_at = now;
        state_.last_proof = proof;

        if (!test_passed || diff_text.empty()) {
            state_.proposal.status = "test_failed";
            state_.proposal.auth_status = "none";
            state_.proposal.auth_reason = test_passed
                                              ? "未产生可验证的桌面源码差异，拒绝进入候选授权"
                                              : "桌面回归测试未通过，已拦截候选构建，稳定版未受影响";
            state_.last_error = state_.proposal.auth_reason;
        } else {
            state_.proposal.status = "ready_for_auth";
            state_.proposal.auth_request_id = "dauth-" + std::to_string(now % 1000000) + "-" +
                                              state_.proposal.diff_sha256.substr(0, 8);
            state_.proposal.auth_status = "pending";
            state_.proposal.auth_expires_at = now + (auth_timeout_ms > 0 ? auth_timeout_ms : 120000);
            state_.proposal.auth_reason = proof.proved
                                              ? "回归测试通过且已证明可恢复，等待用户单独确认系统级桌面候选授权"
                                              : "可恢复性预检未通过，禁止授权切换";
            state_.last_error.clear();
        }
        state_.updated_at = now;
        save();
    }

    // Strict execution-layer gate: ordinary project policy or global recommended settings
    // can NEVER substitute for explicit separate system authorization + recoverability proof.
    bool validate_separate_authorization(const std::string& proposal_id,
                                         const std::string& auth_request_id,
                                         const std::string& action,
                                         bool explicit_system_confirm,
                                         bool via_project_policy,
                                         bool via_global_recommended,
                                         const std::string& expected_diff_sha,
                                         int64_t now_ms,
                                         std::string& err_out) {
        if (state_.proposal.proposal_id.empty() || state_.proposal.proposal_id != proposal_id) {
            err_out = "未找到匹配的桌面自修改提案";
            return false;
        }
        if (state_.proposal.auth_status == "pending" && state_.proposal.auth_expires_at > 0 &&
            now_ms >= state_.proposal.auth_expires_at) {
            state_.proposal.auth_status = "expired";
            state_.proposal.status = "expired";
            state_.proposal.auth_reason = "桌面候选系统授权已超时，不会自动执行";
            state_.updated_at = now_ms;
            save();
            err_out = state_.proposal.auth_reason;
            return false;
        }
        if (state_.proposal.status != "ready_for_auth" || state_.proposal.auth_status != "pending") {
            err_out = "桌面自修改提案当前不在待授权状态（" + state_.proposal.status + "/" +
                      state_.proposal.auth_status + "）";
            return false;
        }
        if (auth_request_id.empty() || state_.proposal.auth_request_id != auth_request_id) {
            err_out = "独立系统授权编号不匹配，已拒绝执行";
            return false;
        }
        if (action == "reject") {
            state_.proposal.auth_status = "rejected";
            state_.proposal.status = "rejected";
            state_.proposal.auth_reason = "用户已拒绝本次桌面候选更新，稳定桌面未改动";
            state_.updated_at = now_ms;
            save();
            return true;
        }
        if (action == "cancel") {
            state_.proposal.auth_status = "cancelled";
            state_.proposal.status = "cancelled";
            state_.proposal.auth_reason = "用户已取消本次桌面候选更新，不会自动执行";
            state_.updated_at = now_ms;
            save();
            return true;
        }
        if (action != "approve") {
            err_out = "不支持的桌面授权动作: " + action;
            return false;
        }
        if (via_project_policy || via_global_recommended || !explicit_system_confirm) {
            err_out = "普通项目授权或全局推荐设置不能代替此次桌面系统授权，必须显式单独确认";
            return false;
        }
        if (state_.candidate_disabled || candidate_disabled_flag()) {
            err_out = "候选桌面通道已禁用（Undo），请先启用后再发起试用";
            return false;
        }
        if (!state_.proposal.test_passed) {
            err_out = "回归测试未通过，禁止构建或切换候选桌面";
            return false;
        }
        if (!state_.proposal.proof.proved) {
            err_out = "尚未证明稳定版与独立救援入口可恢复，禁止切换候选桌面";
            return false;
        }
        if (!expected_diff_sha.empty() && expected_diff_sha != state_.proposal.diff_sha256) {
            err_out = "源码差异指纹已变化，请重新查看差异并单独授权";
            return false;
        }
        return true;
    }

    void mark_build_failed(const std::string& error_detail) {
        int64_t now = epoch_ms();
        state_.proposal.status = "build_failed";
        state_.proposal.auth_reason = "候选桌面构建或校验失败，已保留稳定桌面";
        state_.last_error = error_detail;
        state_.active_channel = "stable";
        state_.active_bundle = state_.stable_bundle;
        state_.trial_pending = false;
        state_.first_frame_ok = false;

        DesktopRecoveryEvent ev;
        ev.event_id = "rec-" + std::to_string(now % 1000000);
        ev.reason = "build_failed";
        ev.from_bundle = state_.candidate_bundle;
        ev.from_version = state_.proposal.candidate_version.empty() ? "candidate-failed" : state_.proposal.candidate_version;
        ev.to_bundle = state_.stable_bundle;
        ev.to_version = state_.stable_version;
        ev.recovery_command = "none (blocked before activation)";
        ev.duration_ms = 0;
        ev.entered_bad_desktop = false;
        ev.projects_intact = dir_exists(dev_root_ + "/projects");
        ev.auth_intact = dir_exists(auth_dir_);
        ev.timestamp_ms = now;
        state_.last_recovery = ev;
        state_.recovery_history.push_back(ev);
        if (state_.recovery_history.size() > 20) {
            state_.recovery_history.erase(state_.recovery_history.begin());
        }
        state_.updated_at = now;
        sync_active_bundle_file();
        save();
    }

    void mark_trial_started(const std::string& release_id,
                            const std::string& version_name,
                            const std::string& hap_sha256,
                            const std::string& boot_id,
                            int64_t startup_timeout_ms = 15000,
                            int64_t hang_timeout_ms = 15000) {
        int64_t now = epoch_ms();
        state_.proposal.auth_status = "approved";
        state_.proposal.status = "trying";
        state_.proposal.auth_reason = "已通过独立系统授权并激活候选桌面试用";
        state_.proposal.candidate_release = release_id;
        state_.proposal.candidate_version = version_name;
        state_.proposal.candidate_sha256 = hap_sha256;
        state_.proposal.trial_nonce = "tn-" + fnv1a_hex(release_id + "|" + std::to_string(now)).substr(0, 10);
        state_.proposal.updated_at = now;

        state_.active_channel = "candidate";
        state_.active_bundle = state_.candidate_bundle;
        state_.candidate_release = release_id;
        state_.candidate_version = version_name;
        state_.trial_pending = true;
        state_.first_frame_ok = false;
        state_.trial_started_at = now;
        state_.startup_timeout_ms = startup_timeout_ms > 0 ? startup_timeout_ms : 15000;
        state_.hang_timeout_ms = hang_timeout_ms > 0 ? hang_timeout_ms : 15000;
        state_.last_heartbeat_ms = 0;
        state_.last_boot_id = boot_id;
        state_.last_error.clear();
        state_.updated_at = now;
        sync_active_bundle_file();
        save();
    }

    bool record_heartbeat(const std::string& bundle,
                          const std::string& release_id,
                          int64_t now_ms) {
        if (bundle != state_.candidate_bundle) return false;
        if (state_.active_channel != "candidate") return false;
        if (!release_id.empty() && !state_.candidate_release.empty() &&
            release_id != state_.candidate_release) {
            return false;
        }
        state_.first_frame_ok = true;
        state_.last_heartbeat_ms = now_ms;
        state_.updated_at = now_ms;
        save();
        return true;
    }

    bool keep_candidate(std::string& err_out) {
        if (state_.active_channel != "candidate" || state_.candidate_release.empty()) {
            err_out = "当前没有运行中的候选桌面可供保留";
            return false;
        }
        if (!state_.first_frame_ok) {
            err_out = "候选桌面尚未完成首帧健康检查，无法保留";
            return false;
        }
        int64_t now = epoch_ms();
        state_.kept_release = state_.candidate_release;
        state_.trial_pending = false;
        state_.proposal.status = "kept";
        state_.proposal.auth_reason = "用户已确认保留此候选桌面版本，重启后保持生效；稳定版仍独立保留可回退";
        state_.proposal.updated_at = now;
        state_.updated_at = now;
        ::unlink(trial_pending_file().c_str());
        ::unlink(tx_state_file().c_str());
        sync_active_bundle_file();
        save();
        return true;
    }

    // Evaluates whether watchdog must auto-recover without entering the bad desktop.
    bool evaluate_watchdog(int64_t now_ms,
                           const std::string& current_boot_id,
                           bool candidate_process_alive,
                           std::string& reason_out) const {
        if (tx_dirty()) {
            reason_out = "update_interrupted";
            return true;
        }
        if (state_.active_channel != "candidate") return false;
        if (state_.trial_pending && !current_boot_id.empty() && !state_.last_boot_id.empty() &&
            current_boot_id != state_.last_boot_id) {
            reason_out = "update_interrupted";
            return true;
        }
        if (state_.trial_pending && !state_.first_frame_ok) {
            int64_t elapsed = now_ms - state_.trial_started_at;
            if (!candidate_process_alive && elapsed >= 1500) {
                reason_out = "launch_crash";
                return true;
            }
            if (elapsed >= state_.startup_timeout_ms) {
                reason_out = "launch_crash";
                return true;
            }
            return false;
        }
        if (state_.first_frame_ok && state_.last_heartbeat_ms > 0) {
            if ((now_ms - state_.last_heartbeat_ms) >= state_.hang_timeout_ms) {
                reason_out = "unresponsive";
                return true;
            }
        }
        return false;
    }

    DesktopRecoveryEvent record_recovery(const std::string& reason,
                                         const std::string& recovery_cmd,
                                         int64_t duration_ms,
                                         bool entered_bad_desktop = false,
                                         const std::string& to_bundle = "") {
        int64_t now = epoch_ms();
        DesktopRecoveryEvent ev;
        ev.event_id = "rec-" + std::to_string(now % 1000000) + "-" + fnv1a_hex(reason).substr(0, 4);
        ev.reason = reason;
        ev.from_bundle = state_.active_bundle;
        ev.from_version = state_.candidate_version.empty()
                              ? (state_.candidate_release.empty() ? "candidate" : state_.candidate_release)
                              : (state_.candidate_version +
                                 (state_.candidate_release.empty() ? "" : (" (" + state_.candidate_release + ")")));
        ev.to_bundle = to_bundle.empty() ? state_.stable_bundle : to_bundle;
        ev.to_version = state_.stable_version;
        ev.recovery_command = recovery_cmd.empty() ? ("/data/tools/ohdesktop recover --reason " + reason) : recovery_cmd;
        ev.duration_ms = std::max<int64_t>(0, duration_ms);
        ev.entered_bad_desktop = entered_bad_desktop;
        ev.projects_intact = dir_exists(dev_root_ + "/projects");
        ev.auth_intact = dir_exists(auth_dir_);
        ev.timestamp_ms = now;

        state_.active_channel = "stable";
        state_.active_bundle = ev.to_bundle;
        state_.trial_pending = false;
        state_.first_frame_ok = false;
        state_.last_heartbeat_ms = 0;
        if (reason == "manual_undo" || reason == "candidate_disabled") {
            state_.kept_release.clear();
            state_.proposal.status = "rolled_back";
            state_.proposal.auth_reason = "已手动撤销并切回已验证稳定版，桌面项目改动仍保留可查";
        } else {
            state_.proposal.status = "rolled_back";
            state_.proposal.auth_reason = "检测到故障（" + reason + "），已自动回退到独立稳定桌面";
            state_.last_error = state_.proposal.auth_reason;
        }
        state_.last_recovery = ev;
        state_.recovery_history.push_back(ev);
        if (state_.recovery_history.size() > 20) {
            state_.recovery_history.erase(state_.recovery_history.begin());
        }
        state_.updated_at = now;

        ::unlink(tx_state_file().c_str());
        ::unlink(trial_pending_file().c_str());
        sync_active_bundle_file();
        atomic_write_file(last_recovery_file(), ev.to_json().dump() + "\n", 0644);
        save();
        return ev;
    }

    void set_candidate_disabled(bool disabled) {
        int64_t now = epoch_ms();
        state_.candidate_disabled = disabled;
        if (disabled) {
            atomic_write_file(disabled_flag_file(), "disabled\n", 0644);
            if (state_.active_channel == "candidate") {
                record_recovery("candidate_disabled", "/data/tools/ohdesktop disable-candidate", 0, false);
                return;
            }
        } else {
            ::unlink(disabled_flag_file().c_str());
        }
        state_.updated_at = now;
        save();
    }

    void save() const {
        ensure_dir_recursive(state_dir_, 0755);
        atomic_write_file(state_file(), state_.to_json().dump() + "\n", 0644);
    }

private:
    std::string dev_root_;
    std::string state_dir_;
    std::string auth_dir_;
    DesktopSelfUpdateState state_;

    void sync_active_bundle_file() const {
        atomic_write_file(active_bundle_file(), state_.active_bundle + "\n", 0644);
    }

    void load() {
        std::ifstream in(state_file());
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            Json j;
            if (Json::parse(ss.str(), j)) {
                state_ = DesktopSelfUpdateState::from_json(j);
            }
        }
        // Also pick up any recovery recorded while ohagentd was offline (e.g. cold boot recovery).
        std::ifstream rin(last_recovery_file());
        if (rin) {
            std::ostringstream rss;
            rss << rin.rdbuf();
            Json rj;
            if (Json::parse(rss.str(), rj) && rj.is_object()) {
                DesktopRecoveryEvent disk_ev = DesktopRecoveryEvent::from_json(rj);
                if (!disk_ev.reason.empty() && disk_ev.reason != state_.last_recovery.reason) {
                    state_.last_recovery = disk_ev;
                }
            }
        }
        sync_flags_from_disk();
    }
};

}  // namespace ohagent

#endif

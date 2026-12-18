#ifndef OHAGENT_SERVICE_H
#define OHAGENT_SERVICE_H

#include "agent_policy.h"
#include "codex_adapter.h"
#include "desktop_self_update.h"
#include "dev_desktop.h"
#include "json.h"
#include "network_probe.h"
#include "power_scheduler.h"
#include "project_policy_store.h"
#include "redactor.h"
#include "selection_handoff.h"
#include "system_capture.h"
#include "task_store.h"
#include "voice_asr.h"
#include "web_service.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct ServiceConfig {
    std::string dev_root = "/data/dev";
    std::string state_dir = "/data/dev/agent";
    std::string auth_dir = "/data/dev/auth/codex";
    std::string ohdev_enter_bin = "/data/dev/runtime/bin/ohdev-enter";
    std::string ohapp_bin = "/data/dev/runtime/bin/ohapp";
    std::string ohdesktop_bin = "/data/dev/runtime/bin/ohdesktop";
    std::string ohsvc_bin = "/data/dev/runtime/bin/ohsvc";
    std::string ohdev_guard_bin = "/data/dev/runtime/agent/bin/ohdev-guard";
    std::string codex_bin = "/opt/codex/bin/codex";
    std::string sysfs_root = "/sys";
    std::string whisper_bin = "/data/dev/runtime/speech/bin/whisper-cli";
    std::string whisper_model = "/data/dev/runtime/speech/models/ggml-base.bin";
    std::string capture_files_dir = "/data/app/el2/100/base/com.sunfmin.capture/haps/entry/files";
    bool direct_exec = false;  // true only in offline host tests
};

enum class StopKind : int {
    None = 0,
    Cancel = 1,
    Suspend = 2,
    HardPowerPause = 3,
};

struct SelectionTurnCtx {
    bool enabled = false;
    bool is_web = false;
    SelectionDraft draft;
    std::string turn_id;
    std::string snap_dir;
    std::string repo_host_dir;
    std::string web_build_cmd;
    std::string evidence_image_path;
};

struct WebSelectionDraft {
    std::string draft_id;
    std::string project;
    std::string repo_path;
    WebDomTarget target;
    WebSourceMatch match;
    std::string test_command;
    std::string build_command;
    std::string target_task_id;
    std::string evidence_summary_zh;
    int viewport_w = 0;
    int viewport_h = 0;
    std::string orientation = "landscape";
    int64_t created_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["draft_id"] = draft_id;
        j["kind"] = "web";
        j["project"] = project;
        j["repo_path"] = repo_path;
        j["url"] = Redactor::redact(target.url);
        j["page_title"] = Redactor::redact(target.page_title);
        j["dom_target"] = target.to_json();
        j["has_match"] = match.found;
        if (match.found) {
            Json mc = Json::object();
            mc["id"] = target.dom_id.empty() ? target.tag : target.dom_id;
            mc["label"] = Redactor::redact(target.text.empty() ? target.tag : target.text);
            mc["source_file"] = match.rel_file;
            mc["source_line"] = match.line;
            mc["rect"] = target.rect.to_json();
            j["matched_control"] = std::move(mc);
        }
        j["source_snippet"] = match.snippet;
        j["test_command"] = test_command;
        j["build_command"] = build_command;
        j["target_task_id"] = target_task_id;
        j["viewport_w"] = viewport_w;
        j["viewport_h"] = viewport_h;
        j["orientation"] = orientation;
        j["evidence_summary_zh"] = Redactor::redact(evidence_summary_zh);
        j["created_at"] = created_at;
        return j;
    }
};

struct TaskWorker {
    std::mutex mu;
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<pid_t> pgid{-1};
    std::atomic<bool> cancel_flag{false};
    std::atomic<int> stop_kind{0};
    std::mutex reason_mu;
    std::string pending_pause_code;
    std::string pending_pause_reason;
    std::string pending_resume_hint;
};

class AgentService {
public:
    explicit AgentService(ServiceConfig cfg, std::unique_ptr<EngineAdapter> engine = nullptr)
        : cfg_(std::move(cfg)),
          store_(cfg_.state_dir),
          coord_store_(cfg_.state_dir),
          desktop_store_(cfg_.state_dir),
          power_store_(cfg_.state_dir, cfg_.sysfs_root),
          policy_store_(cfg_.state_dir),
          system_mgr_(cfg_.dev_root, cfg_.state_dir),
          desktop_update_mgr_(cfg_.dev_root, cfg_.state_dir, cfg_.auth_dir),
          engine_(engine ? std::move(engine)
                         : std::make_unique<CodexAdapter>(cfg_.ohdev_enter_bin, cfg_.codex_bin)) {
        ensure_dir_recursive(cfg_.state_dir, 0755);
        ensure_dir_recursive(cfg_.auth_dir, 0700);
        ::chmod(cfg_.auth_dir.c_str(), 0700);
        coordinator_ = coord_store_.load();
        desktop_ = desktop_store_.load();
        boot_id_ = DesktopEnvironment::current_boot_id();
        if (desktop_.last_boot_id != boot_id_) {
            cold_boot_pending_ = true;
            desktop_.tiled_mode = false;
            desktop_.open_panes.clear();
            desktop_.focused_pane = "chat";
        } else {
            cold_boot_pending_ = false;
        }
        power_ = power_store_.load();
        power_store_.save(power_);
        auto projects = scan_projects();
        auto loaded = store_.load_all();
        for (auto& t : loaded) {
            t.recover_after_restart();
            std::vector<PendingConfirmation> expired_list;
            t.expire_pending_confirmations(expired_list);
            for (const auto& p : projects) {
                if (p.name == t.project) {
                    std::string repo_dir = task_repo_host_dir(t, p);
                    t.workspace_reconnected = is_dir(repo_dir) &&
                                              (is_dir(repo_dir + "/.git") || is_file(repo_dir + "/.git"));
                    refresh_task_policy_locked(t, p);
                    if (t.workspace_reconnected) {
                        refresh_git_evidence(t, p);
                    }
                    break;
                }
            }
            if (t.coordinator_managed) coordinator_.track_task(t.task_id);
            store_.save(t);
            tasks_[t.task_id] = std::move(t);
        }
        if (!desktop_.active_task_id.empty() && tasks_.count(desktop_.active_task_id)) {
            active_task_id_ = desktop_.active_task_id;
        }
        desktop_store_.save(desktop_);
        coord_store_.save(coordinator_);
    }

    ~AgentService() {
        stop_all_workers();
        pty_mgr_.stop_all();
    }

    std::string active_preview_socket_path() {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj = desktop_.preview_project;
        if (proj.empty() && !active_task_id_.empty()) {
            auto it = tasks_.find(active_task_id_);
            if (it != tasks_.end()) proj = it->second.project;
        }
        if (!proj.empty()) {
            std::string sock = cfg_.dev_root + "/projects/" + proj + "/app/preview/rfb.sock";
            struct stat st {};
            if (::stat(sock.c_str(), &st) == 0) return sock;
        }
        // Fallback to active-preview pointer managed by ohapp.
        std::string ptr_raw;
        read_file_content(cfg_.dev_root + "/runtime/active-preview", ptr_raw);
        std::string ptr = trim(ptr_raw);
        if (!ptr.empty()) {
            std::string sock = cfg_.dev_root + "/projects/" + ptr + "/app/preview/rfb.sock";
            struct stat st {};
            if (::stat(sock.c_str(), &st) == 0) return sock;
        }
        return "";
    }

    Json handle_request(const Json& req) {
        std::string op = req.get_string("op");
        if (op == "ping") {
            Json r = Json::object();
            r["ok"] = true;
            r["engine"] = engine_->engine_name();
            return r;
        }
        if (op == "get_overview") return op_get_overview();
        if (op == "list_projects") return op_list_projects();
        if (op == "select_project") return op_select_project(req);
        if (op == "refresh_git") return op_refresh_git(req);
        if (op == "run_local_test") return op_run_local_test(req);
        if (op == "app_action") return op_app_action(req);
        if (op == "get_device_health") return op_get_device_health();
        if (op == "create_task") return op_create_task(req);
        if (op == "get_task") return op_get_task(req);
        if (op == "poll_events") return op_poll_events(req);
        if (op == "send_prompt") return op_send_prompt(req);
        if (op == "stop_turn") return op_stop_turn(req);
        if (op == "retry_turn" || op == "resume_turn") return op_retry_turn(req);
        if (op == "compact_context") return op_compact_context(req);
        if (op == "check_policy") return op_check_policy(req);
        if (op == "resolve_confirmation") return op_resolve_confirmation(req);
        if (op == "get_project_policy") return op_get_project_policy(req);
        if (op == "set_project_rule") return op_set_project_rule(req);
        if (op == "remember_project_rule") return op_remember_project_rule(req);
        if (op == "revoke_project_rule") return op_revoke_project_rule(req);
        if (op == "reset_project_policy") return op_reset_project_policy(req);
        if (op == "exec_guarded") return op_exec_guarded(req);
        if (op == "system_request_change") return op_system_request_change(req);
        if (op == "system_resolve_change") return op_system_resolve_change(req);
        if (op == "system_rollback_change") return op_system_rollback_change(req);
        if (op == "system_list_changes") return op_system_list_changes();
        if (op == "auth_status") return op_auth_status();
        if (op == "auth_set_api_key") return op_auth_set_api_key(req);
        if (op == "auth_start_device") return op_auth_start_device();
        if (op == "auth_revoke") return op_auth_revoke();
        if (op == "get_preview_status") return op_get_preview_status(req);
        if (op == "prepare_selection") return op_prepare_selection(req);
        if (op == "cancel_selection") return op_cancel_selection(req);
        if (op == "submit_selection_fix") return op_submit_selection_fix(req);
        if (op == "keep_candidate") return op_keep_candidate(req);
        if (op == "rollback_candidate") return op_rollback_candidate(req);
        if (op == "recover_preview") return op_recover_preview(req);
        if (op == "set_handoff_enabled") return op_set_handoff_enabled(req);
        if (op == "get_web_service") return op_get_web_service(req);
        if (op == "start_web_service") return op_control_web_service(req, "start");
        if (op == "stop_web_service") return op_control_web_service(req, "stop");
        if (op == "restart_web_service") return op_control_web_service(req, "restart");
        if (op == "prepare_web_selection") return op_prepare_web_selection(req);
        if (op == "submit_web_selection_fix") return op_submit_web_selection_fix(req);
        if (op == "keep_web_fix") return op_keep_web_fix(req);
        if (op == "rollback_web_fix") return op_rollback_web_fix(req);
        if (op == "get_system_capture_status") return op_get_system_capture_status(req);
        if (op == "set_system_entry_enabled") return op_set_system_entry_enabled(req);
        if (op == "set_voice_enabled") return op_set_voice_enabled(req);
        if (op == "record_recent_action") return op_record_recent_action(req);
        if (op == "start_system_capture") return op_start_system_capture(req);
        if (op == "get_system_capture_session") return op_get_system_capture_session(req);
        if (op == "prepare_system_capture_crop") return op_prepare_system_capture_crop(req);
        if (op == "transcribe_voice") return op_transcribe_voice(req);
        if (op == "cancel_voice") return op_cancel_voice(req);
        if (op == "cancel_system_capture") return op_cancel_system_capture(req);
        if (op == "submit_system_capture") return op_submit_system_capture(req);
        if (op == "return_to_source_app") return op_return_to_source_app(req);
        if (op == "get_coordinator") return op_get_coordinator();
        if (op == "set_coordinator_enabled") return op_set_coordinator_enabled(req);
        if (op == "coordinator_dispatch") return op_coordinator_dispatch(req);
        if (op == "task_terminal_exec") return op_task_terminal_exec(req);
        if (op == "update_task_brief") return op_update_task_brief(req);
        if (op == "handoff_evidence") return op_handoff_evidence(req);
        if (op == "resolve_handoff") return op_resolve_handoff(req);
        if (op == "check_conflicts") return op_check_conflicts(req);
        if (op == "integrate_task") return op_integrate_task(req);
        if (op == "resolve_conflict") return op_resolve_conflict(req);
        if (op == "recover_task") return op_recover_task(req);
        if (op == "get_desktop_state") return op_get_desktop_state(req);
        if (op == "save_desktop_state") return op_save_desktop_state(req);
        if (op == "set_dev_desktop_mode") return op_set_dev_desktop_mode(req);
        if (op == "set_keyboard_state") return op_set_keyboard_state(req);
        if (op == "set_network_offline") return op_set_network_offline(req);
        if (op == "toggle_tiling") return op_toggle_tiling(req);
        if (op == "task_list_files") return op_task_list_files(req);
        if (op == "task_read_file") return op_task_read_file(req);
        if (op == "task_write_file") return op_task_write_file(req);
        if (op == "task_pty_open") return op_task_pty_open(req);
        if (op == "task_pty_exec") return op_task_pty_exec(req);
        if (op == "task_pty_write") return op_task_pty_write(req);
        if (op == "task_pty_status") return op_task_pty_status(req);
        if (op == "task_preview_info") return op_task_preview_info(req);
        if (op == "task_preview_start") return op_task_preview_start(req);
        if (op == "open_native_desktop") return op_open_native_desktop();
        if (op == "get_power_status") return op_get_power_status();
        if (op == "report_power_event") return op_report_power_event(req);
        if (op == "set_task_run_to_completion") return op_set_task_run_to_completion(req);
        if (op == "set_background_continue") return op_set_background_continue(req);
        if (op == "set_lock_privacy") return op_set_lock_privacy(req);
        if (op == "enqueue_round") return op_enqueue_round(req);
        if (op == "pause_task") return op_pause_task(req);
        if (op == "resume_task") return op_resume_task(req);
        if (op == "desktop_self_update_status") return op_desktop_self_update_status();
        if (op == "desktop_self_update_prove_recovery") return op_desktop_self_update_prove_recovery();
        if (op == "desktop_self_update_prepare") return op_desktop_self_update_prepare(req);
        if (op == "desktop_self_update_cancel") return op_desktop_self_update_cancel(req);
        if (op == "desktop_self_update_generate") return op_desktop_self_update_generate(req);
        if (op == "desktop_self_update_authorize") return op_desktop_self_update_authorize(req);
        if (op == "desktop_self_update_heartbeat") return op_desktop_self_update_heartbeat(req);
        if (op == "desktop_self_update_keep") return op_desktop_self_update_keep();
        if (op == "desktop_self_update_rollback") return op_desktop_self_update_rollback();
        if (op == "desktop_self_update_recover") return op_desktop_self_update_recover(req);
        if (op == "desktop_self_update_set_candidate_enabled") return op_desktop_self_update_set_candidate_enabled(req);
        if (op == "desktop_self_update_check_watchdog") return op_desktop_self_update_check_watchdog(req);
        return error_resp("unknown_op", "未知请求操作: " + op);
    }

    void tick_desktop_watchdog() {
        if (desktop_update_in_progress_.load()) return;
        Json req = Json::object();
        req["op"] = "desktop_self_update_check_watchdog";
        (void)op_desktop_self_update_check_watchdog(req);
    }

    void wait_idle(const std::string& tid = "") {
        std::vector<std::shared_ptr<TaskWorker>> targets;
        {
            std::lock_guard<std::mutex> lk(workers_mu_);
            if (!tid.empty()) {
                auto it = workers_.find(tid);
                if (it != workers_.end()) targets.push_back(it->second);
            } else {
                for (const auto& kv : workers_) targets.push_back(kv.second);
            }
        }
        for (auto& w : targets) {
            std::thread to_join;
            {
                std::lock_guard<std::mutex> wlk(w->mu);
                if (w->thread.joinable()) to_join = std::move(w->thread);
            }
            if (to_join.joinable()) to_join.join();
        }
    }

private:
    ServiceConfig cfg_;
    TaskStore store_;
    CoordinatorStore coord_store_;
    DesktopStateStore desktop_store_;
    PowerStateStore power_store_;
    ProjectPolicyStore policy_store_;
    SystemChangeManager system_mgr_;
    DesktopSelfUpdateManager desktop_update_mgr_;
    std::unique_ptr<EngineAdapter> engine_;
    std::mutex mu_;
    std::map<std::string, TaskState> tasks_;
    CoordinatorState coordinator_;
    DesktopState desktop_;
    std::string boot_id_;
    bool cold_boot_pending_ = false;
    PersistentTerminalManager pty_mgr_;
    PowerRuntimeState power_;
    std::map<std::string, SelectionDraft> drafts_;
    std::map<std::string, WebSelectionDraft> web_drafts_;
    std::map<std::string, SystemCaptureSession> capture_sessions_;
    std::map<std::string, Json> capture_layouts_;
    std::string latest_capture_session_id_;
    std::map<std::string, std::vector<RecentActionEntry>> recent_actions_;
    std::string active_task_id_;
    int64_t cancelled_selections_ = 0;
    int64_t cancelled_system_captures_ = 0;
    std::atomic<bool> voice_cancel_flag_{false};
    std::atomic<bool> desktop_update_in_progress_{false};

    mutable std::mutex workers_mu_;
    std::map<std::string, std::shared_ptr<TaskWorker>> workers_;

    std::string device_login_status_;
    std::string device_login_url_;
    std::string device_login_code_;

    static Json error_resp(const std::string& code, const std::string& msg) {
        Json r = Json::object();
        r["ok"] = false;
        r["error_code"] = code;
        r["error"] = Redactor::redact(msg);
        return r;
    }

    std::shared_ptr<TaskWorker> get_or_create_worker(const std::string& tid) {
        std::lock_guard<std::mutex> lk(workers_mu_);
        auto it = workers_.find(tid);
        if (it != workers_.end()) return it->second;
        auto w = std::make_shared<TaskWorker>();
        workers_[tid] = w;
        return w;
    }

    bool is_task_running(const std::string& tid) const {
        if (tid.empty()) return false;
        std::lock_guard<std::mutex> lk(workers_mu_);
        auto it = workers_.find(tid);
        return it != workers_.end() && it->second->running.load();
    }

    bool any_task_running() const {
        std::lock_guard<std::mutex> lk(workers_mu_);
        for (const auto& kv : workers_) {
            if (kv.second->running.load()) return true;
        }
        return false;
    }

    void stop_worker_with_kind(const std::string& tid, StopKind kind,
                               const std::string& pause_code = "",
                               const std::string& pause_reason = "",
                               const std::string& resume_hint = "") {
        std::shared_ptr<TaskWorker> w;
        {
            std::lock_guard<std::mutex> lk(workers_mu_);
            auto it = workers_.find(tid);
            if (it != workers_.end()) w = it->second;
        }
        if (!w) return;
        {
            std::lock_guard<std::mutex> rlk(w->reason_mu);
            w->pending_pause_code = pause_code;
            w->pending_pause_reason = pause_reason;
            w->pending_resume_hint = resume_hint;
        }
        w->stop_kind.store(static_cast<int>(kind));
        w->cancel_flag.store(true);
        pid_t pgid = w->pgid.load();
        if (pgid > 0) {
            ::kill(-pgid, SIGTERM);
            for (int i = 0; i < 20; ++i) {
                if (w->pgid.load() <= 0) break;
                ::usleep(50000);
            }
            pgid = w->pgid.load();
            if (pgid > 0) ::kill(-pgid, SIGKILL);
        }
        wait_idle(tid);
    }

    void stop_worker(const std::string& tid) {
        stop_worker_with_kind(tid, StopKind::Cancel);
    }

    void stop_all_workers() {
        std::vector<std::shared_ptr<TaskWorker>> all;
        {
            std::lock_guard<std::mutex> lk(workers_mu_);
            for (const auto& kv : workers_) all.push_back(kv.second);
        }
        for (auto& w : all) {
            w->cancel_flag.store(true);
            pid_t pgid = w->pgid.load();
            if (pgid > 0) ::kill(-pgid, SIGTERM);
        }
        for (int i = 0; i < 20; ++i) {
            bool any_pgid = false;
            for (auto& w : all) {
                if (w->pgid.load() > 0) any_pgid = true;
            }
            if (!any_pgid) break;
            ::usleep(50000);
        }
        for (auto& w : all) {
            pid_t pgid = w->pgid.load();
            if (pgid > 0) ::kill(-pgid, SIGKILL);
        }
        wait_idle();
    }

    struct ProjectInfo {
        std::string name;
        int uid = -1;
        std::string workspace_host_path;
        std::string repo_subdir;
        std::string branch;
        std::string head_commit;
        std::string default_test_cmd;
        std::string build_cmd;
        std::string kind = "generic";
        bool has_web_service = false;
        TrustedProjectIdentity identity;

        std::string repo_host_dir() const {
            return (repo_subdir.empty() || repo_subdir == ".")
                       ? workspace_host_path
                       : (workspace_host_path + "/" + repo_subdir);
        }
    };

    static std::string trim(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    static bool is_dir(const std::string& path) {
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    }

    static bool is_file(const std::string& path) {
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

    static std::string task_workspace_host_path(const TaskState& task, const ProjectInfo& proj) {
        if (task.isolated_workspace && !task.workspace_copy_dir.empty()) {
            return task.workspace_copy_dir;
        }
        return proj.workspace_host_path;
    }

    static std::string task_repo_host_dir(const TaskState& task, const ProjectInfo& proj) {
        std::string ws = task_workspace_host_path(task, proj);
        return (task.repo_name.empty() || task.repo_name == ".") ? ws : (ws + "/" + task.repo_name);
    }

    static std::string sanitize_task_copy_id(const std::string& raw) {
        std::string out;
        for (unsigned char c : raw) {
            if (std::islower(c) || std::isdigit(c) || c == '-' || c == '_' || c == '.') {
                if (c == '.' && !out.empty() && out.back() == '.') continue;
                out.push_back(static_cast<char>(c));
            } else if (std::isupper(c)) {
                out.push_back(static_cast<char>(std::tolower(c)));
            } else {
                out.push_back('-');
            }
            if (out.size() >= 60) break;
        }
        if (out.empty() || !(std::islower(static_cast<unsigned char>(out[0])) ||
                             std::isdigit(static_cast<unsigned char>(out[0])))) {
            out = "t-" + out;
        }
        if (out.size() > 64) out.resize(64);
        return out;
    }

    static std::vector<std::string> parse_git_status_files(const std::string& status_out) {
        std::vector<std::string> files;
        std::istringstream iss(status_out);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.size() < 4) continue;
            std::string path = trim(line.substr(3));
            size_t arrow = path.find(" -> ");
            if (arrow != std::string::npos) path = trim(path.substr(arrow + 4));
            if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
                path = path.substr(1, path.size() - 2);
            }
            if (!path.empty() && std::find(files.begin(), files.end(), path) == files.end()) {
                files.push_back(path);
            }
        }
        std::sort(files.begin(), files.end());
        return files;
    }

    static bool read_file_content(const std::string& path, std::string& out) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        out = ss.str();
        return true;
    }

    int run_in_project(const std::string& project,
                       const std::string& host_workspace,
                       const std::string& repo_subdir,
                       const std::string& policy_dir_or_file,
                       const std::string& audit_file,
                       const std::string& task_id,
                       const std::vector<std::string>& cmd_argv,
                       std::string& output_out,
                       int64_t& elapsed_ms_out,
                       bool guarded = true,
                       const std::string& task_copy_id = "",
                       bool mount_primary_ro = false) const {
        auto t0 = std::chrono::steady_clock::now();
        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            output_out = "pipe failed";
            elapsed_ms_out = 0;
            return -1;
        }
        int audit_fd = -1;
        if (!audit_file.empty()) {
            audit_fd = ::open(audit_file.c_str(), O_CREAT | O_WRONLY | O_APPEND, 0644);
        }

        std::vector<std::string> argv;
        std::string work_dir = (repo_subdir.empty() || repo_subdir == ".")
                                   ? (cfg_.direct_exec ? host_workspace : "/workspace")
                                   : (cfg_.direct_exec ? (host_workspace + "/" + repo_subdir)
                                                       : ("/workspace/" + repo_subdir));
        std::string policy_file_env = policy_dir_or_file;
        bool policy_is_dir = !policy_dir_or_file.empty() && is_dir(policy_dir_or_file);
        if (policy_is_dir) policy_file_env = policy_dir_or_file + "/policy.json";

        if (!cfg_.direct_exec) {
            argv.push_back(cfg_.ohdev_enter_bin);
            argv.push_back("--project");
            argv.push_back(project);
            if (!task_copy_id.empty()) {
                argv.push_back("--task-copy");
                argv.push_back(task_copy_id);
            }
            if (mount_primary_ro) {
                argv.push_back("--mount-primary-ro");
            }
            if (policy_is_dir) {
                argv.push_back("--policy-dir");
                argv.push_back(policy_dir_or_file);
            } else if (!policy_dir_or_file.empty()) {
                argv.push_back("--policy");
                argv.push_back(policy_dir_or_file);
            }
            argv.push_back("--workdir");
            argv.push_back(work_dir);
            if (!task_id.empty()) {
                argv.push_back("--task-id");
                argv.push_back(task_id);
            }
            if (audit_fd >= 3) {
                argv.push_back("--audit-fd");
                argv.push_back(std::to_string(audit_fd));
            }
            if (guarded) argv.push_back("--agent-guard");
            argv.push_back("--");
            if (guarded && cmd_argv.size() >= 3 &&
                (cmd_argv[0] == "/bin/sh" || cmd_argv[0] == "sh" || cmd_argv[0] == "ohdev-sh") &&
                cmd_argv[1] == "-c") {
                argv.push_back("ohdev-sh");
                argv.push_back("-c");
                argv.push_back(cmd_argv[2]);
            } else {
                for (const auto& a : cmd_argv) argv.push_back(a);
            }
        } else {
            if (guarded && !cfg_.ohdev_guard_bin.empty() &&
                ::access(cfg_.ohdev_guard_bin.c_str(), X_OK) == 0 &&
                cmd_argv.size() >= 3 &&
                (cmd_argv[0] == "/bin/sh" || cmd_argv[0] == "sh" || cmd_argv[0] == "ohdev-sh") &&
                cmd_argv[1] == "-c") {
                argv.push_back(cfg_.ohdev_guard_bin);
                if (!policy_file_env.empty()) {
                    argv.push_back("--policy");
                    argv.push_back(policy_file_env);
                }
                argv.push_back("--exec");
                argv.push_back(cmd_argv[2]);
            } else {
                argv = cmd_argv;
            }
        }

        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            if (audit_fd >= 0) ::close(audit_fd);
            output_out = "fork failed";
            elapsed_ms_out = 0;
            return -1;
        }
        if (pid == 0) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            if (cfg_.direct_exec) {
                if (!work_dir.empty()) (void)::chdir(work_dir.c_str());
                if (!policy_file_env.empty()) ::setenv("OHDEV_POLICY", policy_file_env.c_str(), 1);
                if (audit_fd >= 3) {
                    std::string fds = std::to_string(audit_fd);
                    ::setenv("OHDEV_AUDIT_FD", fds.c_str(), 1);
                }
            }
            std::vector<char*> cargv;
            for (auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            std::fprintf(stderr, "exec %s failed: %s\n", cargv[0], std::strerror(errno));
            _exit(127);
        }

        ::close(pipefd[1]);
        if (audit_fd >= 0) ::close(audit_fd);
        output_out.clear();
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            if (output_out.size() < 65536) {
                output_out.append(buf, static_cast<size_t>(n));
            }
        }
        ::close(pipefd[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        auto t1 = std::chrono::steady_clock::now();
        elapsed_ms_out = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        output_out = Redactor::redact(output_out);
        if (WIFEXITED(st)) return WEXITSTATUS(st);
        if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
        return -1;
    }

    std::vector<ProjectInfo> scan_projects() const {
        std::vector<ProjectInfo> list;
        std::string projects_dir = cfg_.dev_root + "/projects";
        DIR* dir = ::opendir(projects_dir.c_str());
        if (!dir) return list;
        struct dirent* ent;
        while ((ent = ::readdir(dir)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            std::string name = ent->d_name;
            std::string meta_path = projects_dir + "/" + name + "/meta";
            std::ifstream in(meta_path);
            if (!in) continue;
            ProjectInfo info;
            info.name = name;
            info.workspace_host_path = projects_dir + "/" + name + "/workspace";
            std::string line;
            while (std::getline(in, line)) {
                if (line.rfind("uid=", 0) == 0) info.uid = std::atoi(line.c_str() + 4);
            }
            detect_repo(info);
            info.identity = TrustedProjectIdentity::compute(
                info.name, info.uid, info.workspace_host_path, info.repo_subdir);
            list.push_back(std::move(info));
        }
        ::closedir(dir);
        std::sort(list.begin(), list.end(),
                  [](const ProjectInfo& a, const ProjectInfo& b) { return a.name < b.name; });
        return list;
    }

    void detect_repo(ProjectInfo& info) const {
        info.repo_subdir = ".";
        if (!is_dir(info.workspace_host_path + "/.git")) {
            DIR* d = ::opendir(info.workspace_host_path.c_str());
            if (d) {
                struct dirent* e;
                while ((e = ::readdir(d)) != nullptr) {
                    if (e->d_name[0] == '.') continue;
                    std::string sub = info.workspace_host_path + "/" + e->d_name;
                    if (is_dir(sub + "/.git")) {
                        info.repo_subdir = e->d_name;
                        break;
                    }
                }
                ::closedir(d);
            }
        }
        std::string repo_dir = (info.repo_subdir == ".")
                                   ? info.workspace_host_path
                                   : (info.workspace_host_path + "/" + info.repo_subdir);
        Json prof_json;
        std::string prof_path = cfg_.dev_root + "/projects/" + info.name + "/profile.json";
        if (read_json_file(prof_path, prof_json)) {
            info.kind = prof_json.get_string("kind", "generic");
            info.has_web_service = prof_json.get_bool("has_web_service", false);
            info.default_test_cmd = prof_json.get_string("test_command");
            info.build_cmd = prof_json.get_string("build_command");
        }
        if (info.default_test_cmd.empty()) {
            if (is_file(repo_dir + "/build.zig")) {
                info.default_test_cmd = "zig build test";
            } else if (is_file(repo_dir + "/backend/package.json")) {
                info.default_test_cmd = "(cd backend && npm test)";
                info.has_web_service = true;
                if (info.kind == "generic") info.kind = "fullstack_web";
            } else if (is_file(repo_dir + "/package.json")) {
                info.default_test_cmd = "npm test";
            } else if (is_file(repo_dir + "/go.mod")) {
                info.default_test_cmd = "go test ./...";
            } else if (is_file(repo_dir + "/pyproject.toml")) {
                info.default_test_cmd = "python3 -m unittest discover";
            } else if (is_file(repo_dir + "/Cargo.toml")) {
                info.default_test_cmd = "cargo test";
            } else if (is_file(repo_dir + "/Makefile")) {
                info.default_test_cmd = "make test";
            } else if (is_file(repo_dir + "/test.sh")) {
                info.default_test_cmd = "sh test.sh";
            }
        }

        std::string out;
        int64_t ms = 0;
        if (run_in_project(info.name, info.workspace_host_path, info.repo_subdir,
                           "", "", "", {"git", "rev-parse", "--abbrev-ref", "HEAD"},
                           out, ms, false) == 0) {
            info.branch = trim(out);
        }
        if (info.branch.empty()) info.branch = "main";
        if (run_in_project(info.name, info.workspace_host_path, info.repo_subdir,
                           "", "", "", {"git", "rev-parse", "--short", "HEAD"},
                           out, ms, false) == 0) {
            info.head_commit = trim(out);
        }
    }

    void refresh_git_evidence(TaskState& task, const ProjectInfo& proj) const {
        std::string ws_host = task_workspace_host_path(task, proj);
        std::string out;
        int64_t ms = 0;
        if (run_in_project(task.project, ws_host, task.repo_name,
                           "", "", task.task_id, {"git", "rev-parse", "--abbrev-ref", "HEAD"},
                           out, ms, false, task.task_copy_id) == 0) {
            std::string b = trim(out);
            if (!b.empty()) {
                task.branch = b;
                if (task.isolated_workspace) task.task_branch = b;
                task.policy.branch = b;
            }
        }
        if (run_in_project(task.project, ws_host, task.repo_name,
                           "", "", task.task_id, {"git", "diff"}, out, ms, false, task.task_copy_id) == 0) {
            task.evidence.git_diff = out;
        }
        if (run_in_project(task.project, ws_host, task.repo_name,
                           "", "", task.task_id, {"git", "status", "--short"}, out, ms, false, task.task_copy_id) == 0) {
            task.evidence.git_status = out;
            task.modified_files = parse_git_status_files(out);
        }
    }

    bool find_project(const std::string& name, ProjectInfo& out) const {
        for (const auto& p : scan_projects()) {
            if (p.name == name) {
                out = p;
                return true;
            }
        }
        return false;
    }

    void record_audit_locked(TaskState* task, const std::string& identity_id, const Json& entry) {
        if (task) task->audit_log.push_back(entry);
        if (!identity_id.empty()) policy_store_.append_audit(identity_id, entry);
    }

    void refresh_task_policy_locked(TaskState& task, const ProjectInfo& proj) {
        std::string task_ws_host = task_workspace_host_path(task, proj);
        std::string ws_root = cfg_.direct_exec ? task_ws_host : "/workspace";
        std::string repo_dir = task_repo_host_dir(task, proj);
        std::string primary_repo_dir = (task.repo_name.empty() || task.repo_name == ".")
                                           ? proj.workspace_host_path
                                           : (proj.workspace_host_path + "/" + task.repo_name);
        TrustedProjectIdentity id = TrustedProjectIdentity::compute(
            proj.name, proj.uid, proj.workspace_host_path, task.repo_name);
        std::string live_branch = SharedPolicyEvaluator::detect_live_branch(
            repo_dir, task_ws_host, task.branch.empty() ? proj.branch : task.branch);
        task.branch = live_branch;
        if (task.isolated_workspace && task.task_branch.empty()) task.task_branch = live_branch;
        StoredProjectPolicy stored = policy_store_.load_or_default(id);
        PolicyConfig next_pol = stored.build_effective_policy(task.task_id, ws_root, live_branch, primary_repo_dir);
        if (task.project == "ask-only") {
            next_pol.rules["local_edit_exec"] = PolicyEffect::Deny;
            next_pol.rules["git_commit"] = PolicyEffect::Deny;
            next_pol.rules["external_write"] = PolicyEffect::Deny;
            next_pol.rules["sensitive_resource"] = PolicyEffect::Deny;
            next_pol.rules["system_modify"] = PolicyEffect::Deny;
        }

        // Log any newly detected repo policy privilege-escalation attempts once into audit.
        for (const auto& warn : next_pol.repo_overlay.escalation_warnings) {
            bool already = false;
            for (const auto& a : task.audit_log) {
                if (a.get_string("action_type") == "repo_escalation_blocked" &&
                    a.get_string("reason") == warn) {
                    already = true;
                    break;
                }
            }
            if (!already) {
                Json a = Json::object();
                a["timestamp_ms"] = epoch_ms();
                a["project"] = task.project;
                a["project_identity"] = id.identity_id;
                a["task_id"] = task.task_id;
                a["action_type"] = "repo_escalation_blocked";
                a["category"] = "system_modify";
                a["category_zh"] = category_label_zh(ActionCategory::SystemModify);
                a["effect"] = "deny";
                a["rule_source"] = "hard_boundary";
                a["scope_branch"] = live_branch;
                a["scope_target"] = ".ohdev/policy.json";
                a["scope"] = "项目 " + task.project + " · 仓库策略文件 .ohdev/policy.json";
                a["reason"] = Redactor::redact(warn);
                a["command"] = ".ohdev/policy.json";
                a["repo_escalation_blocked"] = true;
                record_audit_locked(&task, id.identity_id, a);
            }
        }
        task.policy = std::move(next_pol);
        store_.write_live_policy(task.task_id, task.policy);
    }

    void sync_project_policy_to_tasks_locked(const StoredProjectPolicy& stored, const ProjectInfo& proj) {
        for (auto& kv : tasks_) {
            if (kv.second.policy.project_identity == stored.identity.identity_id ||
                kv.second.project == proj.name) {
                refresh_task_policy_locked(kv.second, proj);
                store_.save(kv.second);
            }
        }
    }

    void expire_and_audit_locked(TaskState& task) {
        std::vector<PendingConfirmation> newly_expired;
        if (task.expire_pending_confirmations(newly_expired)) {
            for (const auto& c : newly_expired) {
                Json a = Json::object();
                a["timestamp_ms"] = epoch_ms();
                a["project"] = task.project;
                a["project_identity"] = task.policy.project_identity;
                a["task_id"] = task.task_id;
                a["action_type"] = "timeout";
                a["category"] = c.category;
                a["category_zh"] = c.category_zh;
                a["effect"] = "expired";
                a["rule_source"] = "timeout";
                a["scope_branch"] = c.scope_branch;
                a["scope_target"] = c.scope_target;
                a["scope"] = c.scope;
                a["reason"] = "授权确认已超时（未自动执行，也不会在稍后补发执行）";
                a["command"] = c.command;
                record_audit_locked(&task, task.policy.project_identity, a);
            }
            store_.save(task);
        }
    }

    void expire_system_and_audit_locked() {
        std::vector<SystemChangeRecord> expired_sys;
        system_mgr_.expire_stale(expired_sys);
        for (const auto& sc : expired_sys) {
            if (!active_task_id_.empty() && tasks_.count(active_task_id_)) {
                Json a = Json::object();
                a["timestamp_ms"] = epoch_ms();
                a["project"] = tasks_[active_task_id_].project;
                a["project_identity"] = tasks_[active_task_id_].policy.project_identity;
                a["task_id"] = active_task_id_;
                a["action_type"] = "timeout";
                a["category"] = "system_modify";
                a["category_zh"] = category_label_zh(ActionCategory::SystemModify);
                a["effect"] = "expired";
                a["rule_source"] = "system_separate";
                a["scope"] = sc.scope;
                a["reason"] = "独立系统变更授权已超时，不会自动应用: " + sc.title;
                a["command"] = sc.target_key + "=" + Redactor::redact(sc.desired_value);
                record_audit_locked(&tasks_[active_task_id_],
                                    tasks_[active_task_id_].policy.project_identity, a);
                store_.save(tasks_[active_task_id_]);
            }
        }
    }

    void ingest_audit_file(TaskState& task) {
        std::string ap = store_.audit_path(task.task_id);
        std::ifstream in(ap);
        if (!in) return;
        std::string line;
        size_t seen = 0;
        size_t ingested = 0;
        for (const auto& existing : task.audit_log) {
            if (existing.get_bool("_from_guard_fd", false)) ++ingested;
        }
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            ++seen;
            if (seen <= ingested) continue;
            Json j;
            if (!Json::parse(line, j) || !j.is_object()) continue;
            j["_from_guard_fd"] = true;
            record_audit_locked(&task, task.policy.project_identity, j);
            std::string eff = j.get_string("effect");
            if (eff == "deny") {
                task.add_message("policy", "策略已拦截",
                                 "[" + j.get_string("category_zh") + "] " + j.get_string("reason"),
                                 j.get_string("command"), 126);
            } else if (eff == "ask") {
                task.add_pending_confirmation(j.get_string("category"),
                                              j.get_string("category_zh"),
                                              j.get_string("command"),
                                              j.get_string("reason"),
                                              j.get_string("scope"),
                                              j.get_string("scope_branch"),
                                              j.get_string("scope_target"));
                task.add_message("policy", "操作等待确认",
                                 "[" + j.get_string("category_zh") + "] " + j.get_string("reason"),
                                 j.get_string("command"), 125);
            }
        }
    }

    Json op_get_overview() {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();
        Json r = Json::object();
        r["ok"] = true;
        r["coordinator_enabled"] = coord_store_.is_enabled();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["active_task_id"] = active_task_id_;
        Json projs = Json::array();
        for (const auto& p : scan_projects()) {
            StoredProjectPolicy sp = policy_store_.load_or_default(p.identity);
            PolicyConfig eff = sp.build_effective_policy(
                "", cfg_.direct_exec ? p.workspace_host_path : "/workspace",
                p.branch, p.repo_host_dir());
            Json pj = Json::object();
            pj["name"] = p.name;
            pj["uid"] = p.uid;
            pj["repo_subdir"] = p.repo_subdir;
            pj["repo_name"] = p.identity.repo_name;
            pj["project_identity"] = p.identity.identity_id;
            pj["branch"] = p.branch;
            pj["head_commit"] = p.head_commit;
            pj["default_test_cmd"] = p.default_test_cmd;
            pj["kind"] = p.kind;
            pj["has_web_service"] = p.has_web_service;
            Json svc_st;
            if (load_web_service_state(p.name, svc_st)) {
                pj["service_status"] = svc_st.get_string("status", "stopped");
                pj["service_url"] = svc_st.get_string("url");
            } else {
                pj["service_status"] = "stopped";
                pj["service_url"] = "";
            }
            pj["remembered_rules_count"] = sp.active_remembered_count();
            pj["repo_policy_active"] = eff.repo_overlay.found;
            projs.push_back(std::move(pj));
        }
        r["projects"] = std::move(projs);
        Json tlist = Json::array();
        for (auto& kv : tasks_) {
            expire_and_audit_locked(kv.second);
            const auto& t = kv.second;
            Json tj = Json::object();
            tj["task_id"] = t.task_id;
            tj["title"] = t.title;
            tj["project"] = t.project;
            tj["project_identity"] = t.policy.project_identity;
            tj["repo_name"] = t.repo_name;
            tj["branch"] = t.branch;
            tj["task_branch"] = t.task_branch.empty() ? t.branch : t.task_branch;
            tj["isolated_workspace"] = t.isolated_workspace;
            tj["coordinator_managed"] = t.coordinator_managed;
            tj["status"] = t.status;
            tj["running"] = is_task_running(t.task_id);
            tj["needs_human"] = t.needs_human_attention();
            tj["waiting_reason"] = Redactor::redact(t.compute_waiting_reason());
            tj["run_to_completion"] = t.run_to_completion;
            tj["draining_to_pause"] = t.draining_to_pause;
            tj["schedule_state"] = t.schedule_state;
            tj["pause_reason_code"] = t.pause_reason_code;
            tj["pause_reason"] = Redactor::redact(t.pause_reason);
            tj["resume_hint"] = Redactor::redact(t.resume_hint);
            tj["queued_rounds_count"] = static_cast<int>(t.queued_rounds.size());
            tj["updated_at"] = t.updated_at;
            tlist.push_back(std::move(tj));
        }
        r["tasks"] = std::move(tlist);
        r["system_changes"] = system_mgr_.to_json_array();
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_list_projects() {
        return op_get_overview();
    }

    Json op_create_task(const Json& req) {
        std::string project = req.get_string("project");
        if (project.empty()) return error_resp("missing_project", "请选择一个项目工作区");

        auto projects = scan_projects();
        ProjectInfo found;
        bool exists = false;
        for (const auto& p : projects) {
            if (p.name == project) {
                found = p;
                exists = true;
                break;
            }
        }
        if (!exists) return error_resp("project_not_found", "未找到项目: " + project);

        std::string repo_subdir = req.get_string("repo_subdir", found.repo_subdir);
        if (repo_subdir.empty()) repo_subdir = ".";
        std::string test_cmd = req.get_string("test_command", found.default_test_cmd);
        std::string task_id = req.get_string("task_id");
        if (task_id.empty()) {
            task_id = project + "-" + std::to_string(epoch_ms() % 1000000);
        }
        bool isolated = req.get_bool("isolated_workspace", false);

        TaskState task;
        task.task_id = task_id;
        task.title = req.get_string("title", project + " 修复任务");
        task.goal = req.get_string("goal", task.title);
        task.project = found.name;
        task.repo_name = repo_subdir;
        task.branch = found.branch;
        task.base_commit = found.head_commit;
        task.status = "idle";
        task.created_at = epoch_ms();
        task.updated_at = task.created_at;
        task.terminal_id = "term-" + task.task_id;

        if (isolated) {
            std::string copy_ws;
            std::string copy_err;
            std::string copy_id = sanitize_task_copy_id(task.task_id);
            if (!create_isolated_task_copy(found, copy_id, repo_subdir, copy_ws, copy_err)) {
                return error_resp("isolated_copy_failed", copy_err);
            }
            task.isolated_workspace = true;
            task.task_copy_id = copy_id;
            task.workspace_copy_dir = copy_ws;
            task.task_branch = "agent/" + copy_id;
            task.branch = task.task_branch;
            task.workspace_reconnected = true;
        }

        std::string task_ws_host = task_workspace_host_path(task, found);
        std::string ws_root = cfg_.direct_exec ? task_ws_host : "/workspace";
        refresh_task_policy_locked(task, found);

        struct utsname u {};
        std::string arch = (::uname(&u) == 0) ? u.machine : "aarch64";
        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);

        task.evidence.test_command = test_cmd;
        task.evidence.device_uid = found.uid;
        task.evidence.device_arch = arch;
        task.evidence.workspace_path = (repo_subdir == ".") ? ws_root : (ws_root + "/" + repo_subdir);
        task.terminal_cwd = task.evidence.workspace_path;
        task.evidence.engine_name = engine_->engine_name();
        task.evidence.engine_version = auth.version;

        task.add_message("progress", "任务已绑定项目副本",
                         "项目 " + found.name + "（身份 " + task.policy.project_identity.substr(0, 14) +
                             "，分支 " + task.branch + "，uid=" +
                             std::to_string(found.uid) + "）已就绪。" +
                             task.policy.to_json().get_string("summary_zh"));

        store_.save(task);

        // Optional baseline test check right at bind time so user sees the failing test first.
        if (req.get_bool("run_baseline", false) && !test_cmd.empty()) {
            run_baseline_test_locked(task, found);
        }
        refresh_git_evidence(task, found);

        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!auth.configured) {
                task.status = "auth_required";
                task.last_error = auth.summary;
            }
            store_.save(task);
            active_task_id_ = task.task_id;
            tasks_[task.task_id] = task;
        }

        Json r = Json::object();
        r["ok"] = true;
        r["task"] = task.to_json();
        r["auth"] = auth.to_json();
        r["system_changes"] = system_mgr_.to_json_array();
        return r;
    }

    void run_baseline_test_locked(TaskState& task, const ProjectInfo& proj) {
        if (task.evidence.test_command.empty()) return;
        std::string key = "baseline:" + task.task_id + ":" + task.evidence.test_command;
        bool skip = false;
        task.begin_step(key, "baseline_test", "运行修复前基线测试", task.evidence.test_command,
                        false, skip);
        if (skip) return;
        std::string out;
        int64_t ms = 0;
        int rc = run_in_project(task.project, task_workspace_host_path(task, proj), task.repo_name,
                                store_.policy_dir(task.task_id), store_.audit_path(task.task_id),
                                task.task_id, {"/bin/sh", "-c", task.evidence.test_command},
                                out, ms, true, task.task_copy_id);
        task.evidence.baseline_exit_code = rc;
        task.evidence.baseline_output = out;
        task.evidence.commands_run += 1;
        task.complete_step(key, rc, out, ms);
        task.add_message("command",
                         "修复前测试: " + task.evidence.test_command + " (退出码 " + std::to_string(rc) + ")",
                         out.empty() ? "(无输出)" : out,
                         rc == 0 ? "" : out,
                         rc);
    }

    Json op_get_task(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        expire_and_audit_locked(it->second);
        ProjectInfo proj;
        if (find_project(it->second.project, proj)) {
            refresh_task_policy_locked(it->second, proj);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = it->second.to_json();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["running"] = is_task_running(tid);
        r["coordinator_enabled"] = coord_store_.is_enabled();
        r["system_changes"] = system_mgr_.to_json_array();
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_poll_events(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();
        std::string tid = req.get_string("task_id", active_task_id_);
        int64_t since = req.get_int("since_seq", 0);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        expire_and_audit_locked(it->second);
        Json r = Json::object();
        r["ok"] = true;
        r["status"] = it->second.status;
        r["running"] = is_task_running(tid);
        r["last_error"] = it->second.last_error;
        r["next_seq"] = it->second.next_seq;
        r["completed_steps_count"] = it->second.count_completed_steps();
        r["pending_confirmations_count"] = it->second.count_pending_confirmations();
        Json msgs = Json::array();
        for (const auto& m : it->second.messages) {
            if (m.seq > since) msgs.push_back(m.to_json());
        }
        r["messages"] = std::move(msgs);
        r["evidence"] = it->second.evidence.to_json();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["system_changes"] = system_mgr_.to_json_array();
        return r;
    }

    Json start_turn_common(const std::string& tid, const std::string& prompt,
                           const std::string& turn_key, bool is_retry, const std::string& model,
                           bool queue_if_running = false, bool from_resume_queue = false,
                           bool skip_baseline_first = false,
                           const std::vector<QueuedRound>& extra_rounds = {}) {
        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        auto net = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec);
        ProjectInfo proj;
        bool proj_found = false;
        std::string resume_tid;
        std::string test_cmd;
        std::string repo_subdir;
        std::string effective_prompt = prompt;
        std::string step_key;

        if (is_task_running(tid)) {
            if (!queue_if_running) {
                return error_resp("busy", "当前任务正在执行中，请等待或先点击停止");
            }
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;
            if (!turn_key.empty() && task.has_round_key(turn_key)) {
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                return r;
            }
            if (effective_prompt.empty()) return error_resp("empty_prompt", "请输入中文指令");
            QueuedRound qr;
            qr.round_key = turn_key.empty()
                               ? ("turn:" + tid + ":" + fnv1a_hex(effective_prompt + "|" + std::to_string(epoch_ms())))
                               : turn_key;
            qr.prompt = effective_prompt;
            qr.model = model;
            qr.skip_baseline = true;
            qr.enqueued_at = epoch_ms();
            task.submitted_round_keys.insert(qr.round_key);
            task.queued_rounds.push_back(std::move(qr));
            for (const auto& er : extra_rounds) {
                if (!er.round_key.empty() && task.has_round_key(er.round_key)) continue;
                QueuedRound copy = er;
                if (copy.round_key.empty()) {
                    copy.round_key = "turn:" + tid + ":" + fnv1a_hex(copy.prompt + "|" + std::to_string(epoch_ms()));
                }
                copy.skip_baseline = true;
                task.submitted_round_keys.insert(copy.round_key);
                task.queued_rounds.push_back(std::move(copy));
            }
            task.add_message("progress", "已加入下一轮队列",
                             "当前轮次完成后将按供电与锁屏策略决定是否立即执行下一轮（排队共 " +
                                 std::to_string(task.queued_rounds.size()) + " 轮）。");
            store_.save(task);
            Json r = Json::object();
            r["ok"] = true;
            r["running"] = true;
            r["queued"] = true;
            r["queued_rounds_count"] = static_cast<int>(task.queued_rounds.size());
            r["task"] = task.to_json();
            r["auth"] = auth.to_json();
            return r;
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            sync_power_flags_locked();
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;

            if (effective_prompt.empty()) effective_prompt = task.last_prompt;
            if (!turn_key.empty()) {
                step_key = turn_key;
            } else if (is_retry && !task.last_turn_key.empty()) {
                step_key = task.last_turn_key;
            } else if (!effective_prompt.empty()) {
                step_key = "turn:" + tid + ":" + fnv1a_hex(effective_prompt + "|" + std::to_string(epoch_ms()));
            }

            // Strict idempotency guard across completed, running, and queued rounds.
            bool is_dup = (!from_resume_queue && !is_retry && !step_key.empty() && task.has_round_key(step_key)) ||
                          (!step_key.empty() && task.has_completed_side_effect(step_key));
            if (is_dup) {
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["step_key"] = step_key;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["network"] = net.to_json();
                return r;
            }

            if (!auth.configured) {
                task.status = "auth_required";
                task.last_error = auth.summary;
                task.waiting_reason = auth.summary;
                task.add_message("error", "需要配置 Codex 授权", auth.summary,
                                 "Not logged in. Run `codex login` or configure API key.", 1);
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "auth_required";
                r["error"] = auth.summary;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["network"] = net.to_json();
                return r;
            }

            for (const auto& p : scan_projects()) {
                if (p.name == task.project) {
                    proj = p;
                    proj_found = true;
                    break;
                }
            }
            if (!proj_found) return error_resp("project_not_found", "项目目录不可用: " + task.project);

            if (effective_prompt.empty()) return error_resp("empty_prompt", "请输入中文指令");

            // Attach any extra queued rounds idempotently.
            for (const auto& er : extra_rounds) {
                if (!er.round_key.empty() && task.has_round_key(er.round_key)) continue;
                QueuedRound copy = er;
                if (copy.round_key.empty()) {
                    copy.round_key = "turn:" + tid + ":" + fnv1a_hex(copy.prompt + "|" + std::to_string(epoch_ms()));
                }
                copy.skip_baseline = true;
                task.submitted_round_keys.insert(copy.round_key);
                task.queued_rounds.push_back(std::move(copy));
            }

            // Evaluate power/lock/suspend scheduler BEFORE launching a new round!
            ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, false);
            if (dec.kind != ScheduleDecisionKind::AllowContinue) {
                QueuedRound qr;
                qr.round_key = step_key;
                qr.prompt = effective_prompt;
                qr.model = model;
                qr.skip_baseline = skip_baseline_first;
                qr.enqueued_at = epoch_ms();
                task.submitted_round_keys.insert(step_key);
                bool already_in_q = false;
                for (const auto& existing : task.queued_rounds) {
                    if (existing.round_key == step_key) {
                        already_in_q = true;
                        break;
                    }
                }
                if (!already_in_q) {
                    task.queued_rounds.insert(task.queued_rounds.begin(), std::move(qr));
                }
                task.last_prompt = effective_prompt;
                if (task.goal.empty()) task.goal = effective_prompt;
                task.status = (dec.kind == ScheduleDecisionKind::SuspendImmediately) ? "paused_suspend" : "paused_power";
                task.schedule_state = task.status;
                task.draining_to_pause = false;
                task.active_phase = "none";
                task.pause_reason_code = dec.pause_reason_code;
                task.pause_reason = dec.pause_reason;
                task.resume_hint = dec.resume_hint;
                task.paused_at = epoch_ms();
                task.waiting_reason = task.compute_waiting_reason();
                task.add_message("progress", "按供电/锁屏策略暂缓启动（检查点已保留）",
                                 dec.pause_reason + "\n恢复方式：" + dec.resume_hint);
                store_.save(task);
                Json r = Json::object();
                r["ok"] = true;
                r["running"] = false;
                r["deferred_by_power"] = true;
                r["pause_reason_code"] = dec.pause_reason_code;
                r["pause_reason"] = dec.pause_reason;
                r["resume_hint"] = dec.resume_hint;
                r["step_key"] = step_key;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["power"] = build_power_status_locked();
                return r;
            }

            task.last_prompt = effective_prompt;
            task.last_turn_key = step_key;
            if (task.goal.empty()) task.goal = effective_prompt;
            if (!net.online) {
                if (!is_retry) {
                    task.add_message("user", "开发者指令", effective_prompt);
                }
                task.status = "offline";
                task.last_error =
                    "当前处于离线模式（无可用网络），无法发起模型请求；本地查看改动、编辑、编译和缓存测试不受影响，恢复网络后点击继续即可接着执行，不重复已完成步骤。";
                task.add_message("error", "模型请求离线不可用", task.last_error,
                                 "Network is unreachable (device offline)", 101);
                refresh_git_evidence(task, proj);
                active_task_id_ = tid;
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "offline";
                r["error"] = task.last_error;
                r["step_key"] = step_key;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["network"] = net.to_json();
                return r;
            }
            task.submitted_round_keys.insert(step_key);
            task.status = "running";
            task.schedule_state = "active";
            task.draining_to_pause = false;
            task.pause_reason_code.clear();
            task.pause_reason.clear();
            task.resume_hint.clear();
            task.last_error.clear();
            task.waiting_reason.clear();
            task.evidence.engine_version = auth.version;
            if (!is_retry) {
                task.add_message("user", "开发者指令", effective_prompt);
            } else {
                task.add_decision("恢复/继续任务（不重放已完成步骤）");
                task.add_message("progress", "恢复 / 重试任务",
                                 "保留已完成步骤(" + std::to_string(task.count_completed_steps()) +
                                     ")与待确认(" + std::to_string(task.count_pending_confirmations()) +
                                     ")，继续处理未完成部分。");
            }
            resume_tid = task.evidence.codex_thread_id;
            test_cmd = task.evidence.test_command;
            repo_subdir = task.repo_name;
            if (!task.compacted_summary.empty() && resume_tid.empty()) {
                effective_prompt = "[已压缩上下文摘要]\n" + task.compacted_summary +
                                   "\n请不要重复已完成且有副作用的步骤。\n\n用户指令：" + effective_prompt;
            }
            if (!task.attached_evidence.empty()) {
                std::ostringstream ev_ctx;
                ev_ctx << "[按任务交接的已校验局部证据]\n";
                for (const auto& eh : task.attached_evidence) {
                    ev_ctx << "- 来源=" << eh.source_project
                           << " 版本=" << (!eh.version_release.empty() ? eh.version_release
                                                                       : (eh.version_branch + "@" + eh.version_commit))
                           << " 选中截图数=" << eh.screenshots.size();
                    for (const auto& s : eh.screenshots) {
                        ev_ctx << " [" << s.path << (s.caption.empty() ? "" : (":" + s.caption)) << "]";
                    }
                    if (!eh.repro_steps.empty()) {
                        ev_ctx << " 复现步骤=";
                        for (size_t ri = 0; ri < eh.repro_steps.size(); ++ri) {
                            if (ri > 0) ev_ctx << " -> ";
                            ev_ctx << eh.repro_steps[ri];
                        }
                    }
                    ev_ctx << "\n";
                }
                effective_prompt = ev_ctx.str() + "\n" + effective_prompt;
            }
            active_task_id_ = tid;
            store_.save(task);
        }

        auto worker = get_or_create_worker(tid);
        wait_idle(tid);

        worker->stop_kind.store(static_cast<int>(StopKind::None));
        worker->cancel_flag.store(false);
        worker->running.store(true);

        {
            std::lock_guard<std::mutex> wlk(worker->mu);
            worker->thread = std::thread([this, worker, tid, proj, repo_subdir, test_cmd, effective_prompt,
                                          resume_tid, step_key, model, skip_baseline_first]() {
                execute_turn_bg(worker, tid, proj, repo_subdir, test_cmd, effective_prompt,
                                resume_tid, step_key, model, SelectionTurnCtx{}, skip_baseline_first);
            });
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["running"] = true;
        r["step_key"] = step_key;
        r["task"] = tasks_[tid].to_json();
        r["auth"] = auth.to_json();
        r["power"] = build_power_status_locked();
        r["network"] = net.to_json();
        return r;
    }

    void execute_turn_bg(const std::shared_ptr<TaskWorker>& worker,
                         const std::string& tid,
                         const ProjectInfo& proj,
                         const std::string& repo_subdir,
                         const std::string& test_cmd,
                         const std::string& initial_prompt,
                         const std::string& initial_resume_tid,
                         const std::string& initial_step_key,
                         const std::string& initial_model,
                         SelectionTurnCtx sel_ctx = SelectionTurnCtx{},
                         bool initial_skip_baseline = false) {
        std::string task_ws_host = proj.workspace_host_path;
        std::string task_copy_id;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) {
                worker->running.store(false);
                return;
            }
            task_ws_host = task_workspace_host_path(it->second, proj);
            task_copy_id = it->second.task_copy_id;
        }

        std::string prompt = initial_prompt;
        std::string resume_tid = initial_resume_tid;
        std::string step_key = initial_step_key;
        std::string model = initial_model;
        bool skip_baseline = initial_skip_baseline;

        auto requeue_front_locked = [](TaskState& task, const std::string& key,
                                       const std::string& pr, const std::string& md, bool skip_base) {
            if (task.has_completed_side_effect(key)) return;
            for (const auto& q : task.queued_rounds) {
                if (q.round_key == key) return;
            }
            QueuedRound qr;
            qr.round_key = key;
            qr.prompt = pr;
            qr.model = md;
            qr.skip_baseline = skip_base;
            qr.enqueued_at = epoch_ms();
            task.submitted_round_keys.insert(key);
            task.queued_rounds.insert(task.queued_rounds.begin(), std::move(qr));
        };

        auto apply_pause_checkpoint_locked = [&](TaskState& task, const ScheduleDecision& dec,
                                                 const std::string& headline, const std::string& detail) {
            task.status = (dec.kind == ScheduleDecisionKind::SuspendImmediately) ? "paused_suspend" : "paused_power";
            task.schedule_state = task.status;
            task.draining_to_pause = false;
            task.active_phase = "none";
            task.pause_reason_code = dec.pause_reason_code;
            task.pause_reason = dec.pause_reason;
            task.resume_hint = dec.resume_hint;
            task.paused_at = epoch_ms();
            task.waiting_reason = task.compute_waiting_reason();
            task.add_message("progress", headline, detail);
            if (task.coordinator_managed) {
                coordinator_.add_message(
                    "coordinator",
                    headline + " · " + task.title,
                    "状态=" + task.status + " · 原因：" + dec.pause_reason + " · 恢复：" + dec.resume_hint,
                    task.task_id);
                coord_store_.save(coordinator_);
            }
            store_.save(task);
        };

        while (true) {
            // 1. Run baseline test if configured and never run yet (skip baseline in selection mode or resumed checkpoint).
            if (!sel_ctx.enabled && !skip_baseline && !test_cmd.empty()) {
                bool need_baseline = false;
                std::string base_key = "baseline:" + tid + ":" + test_cmd;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end() && it->second.evidence.baseline_exit_code < 0) {
                        bool skip = false;
                        it->second.active_phase = "baseline_test";
                        it->second.begin_step(base_key, "baseline_test", "运行修复前基线测试", test_cmd,
                                              false, skip);
                        need_baseline = !skip;
                        store_.save(it->second);
                    }
                }
                if (need_baseline && !worker->cancel_flag.load()) {
                    std::string out;
                    int64_t ms = 0;
                    int rc = run_in_project(proj.name, task_ws_host, repo_subdir,
                                            store_.policy_dir(tid), store_.audit_path(tid), tid,
                                            {"/bin/sh", "-c", test_cmd}, out, ms, true, task_copy_id);
                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        TaskState& task = it->second;
                        task.evidence.baseline_exit_code = rc;
                        task.evidence.baseline_output = out;
                        task.evidence.commands_run += 1;
                        task.evidence.elapsed_ms += ms;
                        task.complete_step(base_key, rc, out, ms);
                        task.add_message("command",
                                         "修复前测试: " + test_cmd + " (退出码 " + std::to_string(rc) + ")",
                                         out.empty() ? "(无输出)" : out,
                                         rc == 0 ? "" : out,
                                         rc);

                        // Checkpoint gate right after finishing current compile/test (baseline):
                        // If battery+lock or hard power limit fired during baseline test, finish it and pause BEFORE model_turn!
                        sync_power_flags_locked();
                        int sk = worker->stop_kind.load();
                        if (worker->cancel_flag.load() && sk == static_cast<int>(StopKind::Cancel)) {
                            task.status = "cancelled";
                            task.schedule_state = "cancelled";
                            task.draining_to_pause = false;
                            task.active_phase = "none";
                            task.run_to_completion = false;
                            task.queued_rounds.clear();
                            store_.save(task);
                            worker->running.store(false);
                            return;
                        }
                        ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, false);
                        if (dec.kind != ScheduleDecisionKind::AllowContinue || task.draining_to_pause) {
                            if (dec.kind == ScheduleDecisionKind::AllowContinue && task.draining_to_pause) {
                                dec.kind = ScheduleDecisionKind::DrainCurrentThenPauseNext;
                                dec.pause_reason_code = task.pause_reason_code.empty() ? "battery_screen_locked" : task.pause_reason_code;
                                dec.pause_reason = task.pause_reason.empty() ? "电池供电且已锁屏：已收尾当前编译与测试，暂停下一轮。" : task.pause_reason;
                                dec.resume_hint = task.resume_hint.empty() ? "接入电源自动续跑，或解锁后点击「恢复任务」" : task.resume_hint;
                            }
                            requeue_front_locked(task, step_key, prompt, model, /*skip_base=*/true);
                            apply_pause_checkpoint_locked(
                                task, dec,
                                "已收尾当前编译与测试，暂停下一轮",
                                "基线编译测试已收尾（退出码 " + std::to_string(rc) + "）；" + dec.pause_reason +
                                    "\n恢复方式：" + dec.resume_hint);
                            worker->running.store(false);
                            return;
                        }
                        store_.save(task);
                    }
                }
            }

            // 2. Idempotent reservation of the Codex modification turn.
            bool skip_turn = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = tasks_.find(tid);
                if (it == tasks_.end()) {
                    worker->running.store(false);
                    return;
                }
                it->second.active_phase = "model_turn";
                it->second.begin_step(step_key, "model_turn", "Codex 本地分析与修复", "codex exec",
                                      true, skip_turn);
                store_.save(it->second);
            }

            if (!skip_turn) {
                EngineTurnRequest er;
                er.project = proj.name;
                er.task_id = tid;
                er.task_copy_id = task_copy_id;
                er.workspace_host_path = task_ws_host;
                er.repo_subdir = repo_subdir;
                er.policy_file = store_.policy_path(tid);
                er.policy_dir = store_.policy_dir(tid);
                er.audit_file = store_.audit_path(tid);
                er.auth_dir = cfg_.auth_dir;
                er.evidence_image_path = sel_ctx.evidence_image_path;
                er.prompt = prompt;
                er.resume_thread_id = resume_tid;
                er.model = model;
                er.direct_exec = cfg_.direct_exec;

                auto result = engine_->run_turn(
                    er, worker->pgid, worker->cancel_flag,
                    [this, &tid](const EngineEvent& ev) {
                        std::lock_guard<std::mutex> lk(mu_);
                        auto it = tasks_.find(tid);
                        if (it == tasks_.end()) return;
                        TaskState& task = it->second;
                        if (!ev.thread_id.empty()) {
                            task.evidence.codex_thread_id = ev.thread_id;
                        }
                        if (ev.type == "command_start") {
                            task.add_message("progress", ev.title, ev.command);
                        } else if (ev.type == "command_done") {
                            task.evidence.commands_run += 1;
                            task.add_message("command",
                                             ev.command + " (退出码 " + std::to_string(ev.exit_code) + ")",
                                             ev.text, ev.raw_error, ev.exit_code);
                        } else if (ev.type == "message") {
                            task.add_message("assistant", ev.title, ev.text);
                        } else if (ev.type == "reasoning" || ev.type == "file_change" ||
                                   ev.type == "status" || ev.type == "thread") {
                            task.add_message("progress", ev.title, ev.text);
                        } else if (ev.type == "error") {
                            task.add_message("error", ev.title, ev.text, ev.raw_error, -1);
                        }
                        store_.save(task);
                    });

                std::lock_guard<std::mutex> lk(mu_);
                auto it = tasks_.find(tid);
                if (it == tasks_.end()) {
                    worker->running.store(false);
                    return;
                }
                TaskState& task = it->second;
                if (!result.thread_id.empty()) task.evidence.codex_thread_id = result.thread_id;
                task.evidence.elapsed_ms += result.elapsed_ms;
                ingest_audit_file(task);
                refresh_git_evidence(task, proj);

                if (!result.ok) {
                    int sk = worker->stop_kind.load();
                    if (result.cancelled && (sk == static_cast<int>(StopKind::Suspend) ||
                                             sk == static_cast<int>(StopKind::HardPowerPause))) {
                        task.fail_step(step_key, "interrupted", result.exit_code,
                                       sk == static_cast<int>(StopKind::Suspend)
                                           ? "系统强制休眠，已保存检查点，恢复后不重放已完成步骤"
                                           : "设备供电/温控限制触发，已保存检查点并暂停",
                                       result.elapsed_ms);
                        requeue_front_locked(task, step_key, prompt, model, /*skip_base=*/true);
                        ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, false);
                        {
                            std::lock_guard<std::mutex> rlk(worker->reason_mu);
                            if (!worker->pending_pause_code.empty()) {
                                dec.pause_reason_code = worker->pending_pause_code;
                                dec.pause_reason = worker->pending_pause_reason;
                                dec.resume_hint = worker->pending_resume_hint;
                            }
                        }
                        dec.kind = (sk == static_cast<int>(StopKind::Suspend))
                                       ? ScheduleDecisionKind::SuspendImmediately
                                       : ScheduleDecisionKind::PauseImmediately;
                        apply_pause_checkpoint_locked(
                            task, dec,
                            sk == static_cast<int>(StopKind::Suspend) ? "系统休眠已保存检查点" : "供电/温控限制已暂停",
                            dec.pause_reason + "\n恢复方式：" + dec.resume_hint +
                                "（已完成步骤 " + std::to_string(task.count_completed_steps()) + " 步不重放）");
                        worker->running.store(false);
                        return;
                    }

                    std::string st = result.cancelled     ? "cancelled"
                                   : result.auth_missing  ? "auth_required"
                                   : result.disconnected  ? "disconnected"
                                                          : "failed";
                    task.fail_step(step_key, st, result.exit_code, result.raw_error, result.elapsed_ms);
                    task.status = st;
                    task.schedule_state = st;
                    task.draining_to_pause = false;
                    task.active_phase = "none";
                    if (st == "cancelled") {
                        task.run_to_completion = false;
                        task.queued_rounds.clear();
                    }
                    task.last_error = result.raw_error;
                    task.waiting_reason = task.compute_waiting_reason();
                    if (sel_ctx.enabled) {
                        task.active_handoff.trial_status = st;
                        task.active_handoff.error_message =
                            (st == "disconnected" ? "模型断网中断，稳定版未被替换，恢复后不重放修改。"
                             : st == "cancelled"  ? "已停止执行，稳定版未被替换。"
                                                  : "AI 执行失败，稳定版未被替换。") +
                            (result.raw_error.empty() ? "" : ("\n" + result.raw_error));
                        task.active_handoff.updated_at = epoch_ms();
                    }
                    task.add_message("error",
                                     st == "cancelled"      ? "已停止执行"
                                     : st == "auth_required" ? "Codex 授权不可用"
                                     : st == "disconnected"  ? "模型连接中断"
                                                             : "执行失败",
                                     "已保留已完成步骤(" + std::to_string(task.count_completed_steps()) +
                                         ")与待确认(" + std::to_string(task.count_pending_confirmations()) + ")。",
                                     result.raw_error, result.exit_code);
                    if (task.coordinator_managed) {
                        coordinator_.add_message(
                            "coordinator",
                            "任务进展更新 · " + task.title,
                            "状态=" + st + "，项目=" + task.project +
                                (task.waiting_reason.empty() ? "" : ("，等待原因：" + task.waiting_reason)),
                            task.task_id);
                        coord_store_.save(coordinator_);
                    }
                    store_.save(task);
                    worker->running.store(false);
                    return;
                }
                task.complete_step(step_key, 0, result.assistant_text, result.elapsed_ms);
                store_.save(task);
            }

            // 3. Independent post-fix test verification on device (outside model text, real exit code!).
            // Note: When draining_to_pause (battery+lock), we intentionally finish this current compile & test cleanly.
            int verify_rc = 0;
            if (!test_cmd.empty() && !worker->cancel_flag.load()) {
                std::string verify_key = "verify:" + step_key + ":" + test_cmd;
                bool skip_verify = false;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        it->second.active_phase = "verify_test";
                        it->second.begin_step(verify_key, "verify_test", "运行修复后验收测试", test_cmd,
                                              false, skip_verify);
                        store_.save(it->second);
                    }
                }
                if (!skip_verify) {
                    std::string out;
                    int64_t ms = 0;
                    int rc = run_in_project(proj.name, task_ws_host, repo_subdir,
                                            store_.policy_dir(tid), store_.audit_path(tid), tid,
                                            {"/bin/sh", "-c", test_cmd}, out, ms, true, task_copy_id);
                    verify_rc = rc;
                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        TaskState& task = it->second;
                        task.evidence.final_exit_code = rc;
                        task.evidence.final_output = out;
                        task.evidence.commands_run += 1;
                        task.evidence.elapsed_ms += ms;
                        task.complete_step(verify_key, rc, out, ms);
                        task.add_message("command",
                                         "修复后测试: " + test_cmd + " (退出码 " + std::to_string(rc) + ")",
                                         out.empty() ? "(测试通过，无错误输出)" : out,
                                         rc == 0 ? "" : out,
                                         rc);
                        refresh_git_evidence(task, proj);
                        ingest_audit_file(task);
                        if (sel_ctx.enabled) {
                            task.active_handoff.test_exit_code = rc;
                            task.active_handoff.turn_diff = task.evidence.git_diff;
                            task.active_handoff.updated_at = epoch_ms();
                        }
                        task.status = (task.count_pending_confirmations() > 0) ? "waiting_confirm"
                                    : (rc == 0 ? "completed" : "failed");
                        if (rc != 0) {
                            task.last_error = "修复后测试仍失败（退出码 " + std::to_string(rc) + "）";
                            if (sel_ctx.enabled) {
                                task.active_handoff.trial_status = "failed";
                                task.active_handoff.error_message =
                                    "修复后测试失败（退出码 " + std::to_string(rc) + "），稳定版未被替换。\n" + out;
                            }
                        }
                        task.waiting_reason = task.compute_waiting_reason();
                        if (task.coordinator_managed) {
                            detect_conflicts_locked(proj.name);
                            coordinator_.add_message(
                                "coordinator",
                                "真实进展汇总 · " + task.title,
                                "项目=" + task.project + " 分支=" + task.task_branch +
                                    " 状态=" + task.status + " 测试退出码=" +
                                    std::to_string(task.evidence.baseline_exit_code) + "->" +
                                    std::to_string(task.evidence.final_exit_code) +
                                    " 改动文件=" + std::to_string(task.modified_files.size()) + " 个",
                                task.task_id);
                            coord_store_.save(coordinator_);
                        }
                        store_.save(task);
                    }
                }
            } else if (!worker->cancel_flag.load()) {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = tasks_.find(tid);
                if (it != tasks_.end()) {
                    TaskState& task = it->second;
                    refresh_git_evidence(task, proj);
                    ingest_audit_file(task);
                    task.status = (task.count_pending_confirmations() > 0) ? "waiting_confirm" : "completed";
                    task.waiting_reason = task.compute_waiting_reason();
                    if (task.coordinator_managed) {
                        detect_conflicts_locked(proj.name);
                        coordinator_.add_message(
                            "coordinator",
                            "真实进展汇总 · " + task.title,
                            "项目=" + task.project + " 分支=" + task.task_branch +
                                " 状态=" + task.status + " 改动文件=" +
                                std::to_string(task.modified_files.size()) + " 个",
                            task.task_id);
                        coord_store_.save(coordinator_);
                    }
                    store_.save(task);
                }
            }

            // 4. Selection handoff mode: finalize snapshot and activate candidate (RFB ohapp OR full-stack Web ohsvc).
            if (sel_ctx.enabled && !worker->cancel_flag.load() && verify_rc == 0) {
                if (!sel_ctx.snap_dir.empty() && !sel_ctx.repo_host_dir.empty()) {
                    WorkspaceSnapshot::finalize_post_turn(sel_ctx.repo_host_dir, sel_ctx.snap_dir);
                }

                if (sel_ctx.is_web) {
                    std::string build_out;
                    int64_t build_ms = 0;
                    int build_rc = 0;
                    if (!sel_ctx.web_build_cmd.empty()) {
                        build_rc = run_in_project(proj.name, proj.workspace_host_path, repo_subdir,
                                                  "", "", tid,
                                                  {"/bin/sh", "-c", sel_ctx.web_build_cmd},
                                                  build_out, build_ms, false);
                    }
                    std::string svc_out;
                    int64_t svc_ms = 0;
                    int svc_rc = (build_rc == 0) ? run_ohsvc({"restart", proj.name}, svc_out, svc_ms) : build_rc;
                    Json svc_json;
                    (void)load_web_service_state(proj.name, svc_json);
                    std::string svc_url = svc_json.get_string("url");

                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        TaskState& task = it->second;
                        task.evidence.elapsed_ms += build_ms + svc_ms;
                        task.active_handoff.build_output = Redactor::redact(build_out + "\n" + svc_out);
                        task.active_handoff.updated_at = epoch_ms();
                        task.active_phase = "none";
                        task.draining_to_pause = false;
                        if (build_rc == 0 && svc_rc == 0) {
                            task.active_handoff.candidate_release = "web-" + sel_ctx.turn_id;
                            task.active_handoff.trial_status = "candidate_ready";
                            task.active_handoff.error_message.clear();
                            task.status = "completed";
                            task.schedule_state = "completed";
                            task.add_message("progress",
                                             "本地 Web 服务已重跑就绪: " + svc_url,
                                             "单测通过并已重启本地环回服务，请在设备内浏览器刷新查看效果后点击「保留」或「撤回」。");
                        } else {
                            task.status = "failed";
                            task.schedule_state = "failed";
                            task.last_error = (build_rc != 0)
                                                  ? ("前端构建失败（退出码 " + std::to_string(build_rc) + "）")
                                                  : ("重跑本地服务失败（退出码 " + std::to_string(svc_rc) + "）");
                            task.active_handoff.trial_status = "failed";
                            task.active_handoff.error_message = task.last_error + "\n" + task.active_handoff.build_output;
                            task.add_message("error", "Web 服务重跑失败", task.last_error,
                                             task.active_handoff.build_output, build_rc != 0 ? build_rc : svc_rc);
                        }
                        store_.save(task);
                    }
                    worker->running.store(false);
                    return;
                }

                Json live_scene;
                std::string stale_reason;
                bool still_fresh = load_app_scene(proj.name, live_scene) &&
                                   SelectionHandoff::check_version_freshness(sel_ctx.draft, live_scene, stale_reason);
                if (!still_fresh) {
                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        TaskState& task = it->second;
                        task.status = "failed";
                        task.schedule_state = "failed";
                        task.active_phase = "none";
                        task.draining_to_pause = false;
                        task.last_error = stale_reason.empty() ? "应用版本已变化，取消候选构建，稳定版未替换。" : stale_reason;
                        task.active_handoff.trial_status = "stale_version";
                        task.active_handoff.error_message = task.last_error;
                        task.active_handoff.updated_at = epoch_ms();
                        task.add_message("error", "版本已过期，取消候选构建", task.last_error);
                        store_.save(task);
                    }
                    worker->running.store(false);
                    return;
                }

                std::string try_key = "ohapp_try:" + step_key;
                bool skip_try = false;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        TaskState& task = it->second;
                        task.active_phase = "build_candidate";
                        task.active_handoff.trial_status = "building_candidate";
                        task.active_handoff.updated_at = epoch_ms();
                        task.begin_step(try_key, "build_candidate", "构建并启动候选版本试用",
                                        "ohapp try " + proj.name, true, skip_try);
                        task.add_message("progress", "正在构建候选版本",
                                         "测试已通过，正在设备普通用户工作区编译候选版本并原地切换试用…");
                        store_.save(task);
                    }
                }

                if (!skip_try) {
                    std::string try_out;
                    int64_t try_ms = 0;
                    int try_rc = run_ohapp({"try", proj.name}, try_out, try_ms);
                    Json cur_json;
                    bool has_cur = load_app_current(proj.name, cur_json);
                    std::string cand_rel = has_cur ? cur_json.get_string("candidate") : "";
                    std::string active_role = has_cur ? cur_json.get_string("active") : "";

                    std::lock_guard<std::mutex> lk(mu_);
                    auto it = tasks_.find(tid);
                    if (it != tasks_.end()) {
                        TaskState& task = it->second;
                        task.evidence.elapsed_ms += try_ms;
                        task.active_handoff.build_output = try_out;
                        task.active_handoff.updated_at = epoch_ms();
                        if (try_rc == 0 && active_role == "candidate" && !cand_rel.empty()) {
                            task.complete_step(try_key, 0, try_out, try_ms);
                            task.active_handoff.candidate_release = cand_rel;
                            task.active_handoff.trial_status = "candidate_ready";
                            task.active_handoff.error_message.clear();
                            task.status = "completed";
                            task.add_message("progress",
                                             "候选版本已就绪: " + cand_rel,
                                             "已保持原有运行状态并在原处切换至候选版本，请试用后点击「保留」或「撤回」。");
                        } else {
                            task.fail_step(try_key, "failed", try_rc, try_out, try_ms);
                            task.status = "failed";
                            task.last_error = "候选版本构建或启动失败（退出码 " + std::to_string(try_rc) + "），稳定版未被替换。";
                            task.active_handoff.trial_status = "failed";
                            task.active_handoff.error_message = task.last_error + (try_out.empty() ? "" : ("\n" + try_out));
                            task.add_message("error", "候选版本失败，已保留稳定版", task.last_error, try_out, try_rc);
                        }
                        store_.save(task);
                    }
                }
            }

            // 5. Next-round scheduler gate: decide whether to continue into the next queued round
            // or pause cleanly with checkpoint, pause reason, and resume hint.
            {
                std::lock_guard<std::mutex> lk(mu_);
                sync_power_flags_locked();
                auto it = tasks_.find(tid);
                if (it == tasks_.end()) break;
                TaskState& task = it->second;

                if (!worker->cancel_flag.load() && task.status == "completed" && !task.queued_rounds.empty()) {
                    ScheduleDecision next_dec = power_.evaluate_task(task.run_to_completion, false);
                    if (next_dec.kind == ScheduleDecisionKind::AllowContinue && !task.draining_to_pause) {
                        QueuedRound next_r = task.queued_rounds.front();
                        task.queued_rounds.erase(task.queued_rounds.begin());
                        prompt = next_r.prompt;
                        step_key = next_r.round_key;
                        model = next_r.model;
                        skip_baseline = next_r.skip_baseline;
                        resume_tid = task.evidence.codex_thread_id;
                        sel_ctx = SelectionTurnCtx{};
                        task.status = "running";
                        task.schedule_state = "active";
                        task.draining_to_pause = false;
                        task.last_prompt = prompt;
                        task.add_message("progress",
                                         task.run_to_completion ? "按单项『跑到完成』进入下一轮" : "按供电策略续跑下一轮",
                                         "继续执行下一轮（剩余排队 " + std::to_string(task.queued_rounds.size()) + " 轮）：" +
                                             prompt);
                        store_.save(task);
                        continue;
                    }
                    if (next_dec.kind == ScheduleDecisionKind::AllowContinue && task.draining_to_pause) {
                        next_dec.kind = ScheduleDecisionKind::DrainCurrentThenPauseNext;
                        next_dec.pause_reason_code = task.pause_reason_code.empty() ? "battery_screen_locked" : task.pause_reason_code;
                        next_dec.pause_reason = task.pause_reason.empty()
                                                    ? "电池供电且已锁屏：已收尾当前编译与测试并保存检查点，暂停下一轮。"
                                                    : task.pause_reason;
                        next_dec.resume_hint = task.resume_hint.empty()
                                                   ? "接入电源后自动续跑，或解锁后点击「恢复任务」继续下一轮"
                                                   : task.resume_hint;
                    }
                    apply_pause_checkpoint_locked(
                        task, next_dec,
                        "当前编译与测试已收尾，暂停下一轮",
                        "本轮编译测试已完成（退出码 " + std::to_string(verify_rc) + "），已保留剩余 " +
                            std::to_string(task.queued_rounds.size()) + " 轮待执行。\n原因：" +
                            next_dec.pause_reason + "\n恢复方式：" + next_dec.resume_hint);
                    break;
                }

                // No queued next round (or task stopped/failed/waiting_confirm): finalize phase cleanly.
                task.draining_to_pause = false;
                task.active_phase = "none";
                if (task.status == "completed" || task.status == "cancelled") {
                    task.run_to_completion = false;
                    task.schedule_state = task.status;
                } else if (task.schedule_state == "draining_to_pause") {
                    task.schedule_state = task.status;
                }
                store_.save(task);
                break;
            }
        }

        worker->running.store(false);
    }

    static std::vector<QueuedRound> parse_rounds_array(const Json& req, const std::string& tid) {
        std::vector<QueuedRound> out;
        if (const Json* arr = req.get("rounds")) {
            if (arr->is_array()) {
                for (size_t i = 0; i < arr->as_array().size(); ++i) {
                    const Json& item = arr->as_array()[i];
                    QueuedRound q;
                    if (item.is_string()) {
                        q.prompt = item.as_string();
                    } else if (item.is_object()) {
                        q.prompt = item.get_string("prompt");
                        q.round_key = item.get_string("idempotency_key");
                        q.model = item.get_string("model");
                    }
                    if (!q.prompt.empty()) {
                        if (q.round_key.empty()) {
                            q.round_key = "turn:" + tid + ":r" + std::to_string(i + 2) + ":" +
                                          fnv1a_hex(q.prompt + "|" + std::to_string(epoch_ms() + static_cast<int64_t>(i)));
                        }
                        q.skip_baseline = true;
                        q.enqueued_at = epoch_ms();
                        out.push_back(std::move(q));
                    }
                }
            }
        }
        return out;
    }

    Json op_send_prompt(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string prompt = req.get_string("prompt");
        std::string turn_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        bool queue_if_running = req.get_bool("queue_if_running", false);
        auto extra_rounds = parse_rounds_array(req, tid);
        return start_turn_common(tid, prompt, turn_key, false, model, queue_if_running, false, false, extra_rounds);
    }

    Json op_retry_turn(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string prompt = req.get_string("prompt");
        std::string turn_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        return start_turn_common(tid, prompt, turn_key, true, model);
    }

    Json op_stop_turn(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        stop_worker(tid);

        std::lock_guard<std::mutex> lk(mu_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        if (it->second.status == "running" || it->second.status == "paused_power" ||
            it->second.status == "paused_suspend" || it->second.status == "paused_manual" ||
            it->second.draining_to_pause) {
            it->second.status = "cancelled";
            it->second.schedule_state = "cancelled";
            it->second.draining_to_pause = false;
            it->second.active_phase = "none";
            it->second.run_to_completion = false;
            it->second.queued_rounds.clear();
            it->second.pause_reason_code.clear();
            it->second.pause_reason.clear();
            it->second.resume_hint.clear();
            it->second.last_error = "用户已停止当前执行";
            it->second.waiting_reason = "已被人工单独停止（不会随插电/解锁自动恢复，其他并行任务未受影响）";
            it->second.add_decision("人工单独停止本任务（清除待续队列与单项例外）");
            if (it->second.coordinator_managed) {
                coordinator_.add_message("coordinator", "已单独停止任务 · " + it->second.title,
                                         "仅停止任务 " + tid + "，其他并行任务继续运行。", tid);
                coord_store_.save(coordinator_);
            }
            store_.save(it->second);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = it->second.to_json();
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_compact_context(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        size_t keep = static_cast<size_t>(std::max<int64_t>(2, req.get_int("keep_recent", 4)));
        it->second.compact_context(keep);
        store_.save(it->second);
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = it->second.to_json();
        return r;
    }

    Json op_check_policy(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string cmd = req.get_string("command");
        int64_t timeout_ms = req.get_int("timeout_ms", 120000);
        bool request_approval = req.get_bool("request_approval", false);

        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        expire_and_audit_locked(task);

        ProjectInfo proj;
        std::string inspect_dir = task.evidence.workspace_path;
        if (find_project(task.project, proj)) {
            refresh_task_policy_locked(task, proj);
            inspect_dir = (task.repo_name.empty() || task.repo_name == ".")
                              ? proj.workspace_host_path
                              : (proj.workspace_host_path + "/" + task.repo_name);
        }

        auto decision = SharedPolicyEvaluator::evaluate_command(
            task.policy, cmd, task.evidence.workspace_path, 0, inspect_dir);
        Json audit = decision.to_audit_json(
            task.project, task.task_id, epoch_ms(), task.policy.project_identity, "evaluate");
        record_audit_locked(&task, task.policy.project_identity, audit);

        PendingConfirmation* created_cfm = nullptr;
        bool should_create_cfm =
            (decision.effect == PolicyEffect::Ask) ||
            (request_approval && decision.effect == PolicyEffect::Deny &&
             is_project_configurable_category(decision.category) &&
             decision.rule_source != "repo_stricter" &&
             decision.rule_source != "hard_boundary");

        if (should_create_cfm) {
            created_cfm = task.add_pending_confirmation(
                category_name(decision.category),
                category_label_zh(decision.category),
                decision.sanitized_command,
                decision.reason,
                decision.scope,
                decision.scope_branch,
                decision.scope_target,
                timeout_ms);
            task.status = "waiting_confirm";
            task.add_message("policy", "等待人工确认",
                             "[" + std::string(category_label_zh(decision.category)) + "] " +
                                 decision.reason + "（范围：" + decision.scope + "）",
                             decision.sanitized_command, 125);
        } else if (decision.effect == PolicyEffect::Deny) {
            task.add_message("policy", "策略阻止越权操作",
                             "[" + std::string(category_label_zh(decision.category)) + "] " + decision.reason,
                             decision.sanitized_command, 126);
        }
        store_.save(task);
        Json r = Json::object();
        r["ok"] = true;
        r["decision"] = audit;
        if (created_cfm) r["confirmation"] = created_cfm->to_json();
        r["task"] = task.to_json();
        return r;
    }

    Json op_resolve_confirmation(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string cid = req.get_string("confirmation_id");
        std::string action = req.get_string("action", "reject");  // approve_once | remember_project | reject | cancel

        ProjectInfo proj;
        std::string cmd_to_run;
        std::string exec_key;
        std::string repo_subdir;
        PolicyConfig exec_policy;
        bool should_exec = false;
        bool use_temp_one_shot_policy = false;
        std::string cfm_category;
        std::string cfm_scope;
        std::string cfm_branch;
        std::string cfm_target;

        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;
            expire_and_audit_locked(task);

            PendingConfirmation* target = nullptr;
            for (auto& c : task.pending_confirmations) {
                if (c.id == cid) {
                    target = &c;
                    break;
                }
            }
            if (!target) return error_resp("confirmation_not_found", "未找到待确认项: " + cid);

            if (target->status == "expired" || target->status == "cancelled" || target->status == "rejected") {
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "confirmation_closed";
                r["error"] = (target->status == "expired")
                                 ? "该授权请求已超时失效，不会自动执行"
                                 : (target->status == "cancelled")
                                       ? "该授权请求已取消，不会自动执行"
                                       : "该授权请求已被拒绝";
                r["executed"] = false;
                r["task"] = task.to_json();
                return r;
            }
            if (target->status != "pending") {
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["executed"] = false;
                r["task"] = task.to_json();
                return r;
            }

            ActionCategory cat = ActionCategory::SensitiveResource;
            bool cat_ok = parse_category(target->category, cat);
            cfm_category = target->category;
            cfm_scope = target->scope;
            cfm_branch = target->scope_branch;
            cfm_target = target->scope_target;

            if (action == "approve_once" || action == "remember_project") {
                if (!cat_ok || !is_project_configurable_category(cat)) {
                    return error_resp("system_policy_separate",
                                      "系统修改与敏感资源不能通过普通项目许可批准，请走独立系统变更授权");
                }
                if (!find_project(task.project, proj)) {
                    return error_resp("project_not_found", "未找到项目: " + task.project);
                }
                refresh_task_policy_locked(task, proj);
                // Re-check against stricter repo rules before executing!
                std::string repo_dir = (task.repo_name.empty() || task.repo_name == ".")
                                           ? proj.workspace_host_path
                                           : (proj.workspace_host_path + "/" + task.repo_name);
                auto recheck = SharedPolicyEvaluator::evaluate_command(
                    task.policy, target->command, task.evidence.workspace_path, 0, repo_dir);
                if (recheck.category == ActionCategory::SystemModify ||
                    recheck.category == ActionCategory::SensitiveResource) {
                    target->status = "rejected";
                    target->resolved_at = epoch_ms();
                    store_.save(task);
                    return error_resp("immutable_boundary",
                                      "命令包含系统修改或敏感资源访问，已拒绝执行: " + recheck.reason);
                }
                if (recheck.rule_source == "repo_stricter" && recheck.effect == PolicyEffect::Deny) {
                    target->status = "rejected";
                    target->resolved_at = epoch_ms();
                    store_.save(task);
                    return error_resp("repo_stricter_deny", recheck.reason);
                }

                if (action == "remember_project") {
                    TrustedProjectIdentity id = TrustedProjectIdentity::compute(
                        proj.name, proj.uid, proj.workspace_host_path, task.repo_name);
                    StoredProjectPolicy sp = policy_store_.load_or_default(id);
                    RememberedRule rr;
                    rr.rule_id = "rule-" + fnv1a_hex(id.identity_id + "|" + target->category + "|" +
                                                     target->scope_branch + "|" + target->scope_target +
                                                     "|" + std::to_string(epoch_ms()))
                                               .substr(0, 12);
                    rr.project_identity = id.identity_id;
                    rr.project_name = proj.name;
                    rr.category = target->category;
                    rr.effect = "allow";
                    rr.scope_branch = target->scope_branch.empty() ? task.branch : target->scope_branch;
                    rr.scope_target = target->scope_target;
                    rr.scope_workspace = target->scope_workspace.empty() ? task.policy.workspace_root
                                                                         : target->scope_workspace;
                    rr.label_zh = std::string("项目内记住「") + target->category_zh + "」· 分支 " +
                                  rr.scope_branch +
                                  (rr.scope_target.empty() ? "" : (" · " + Redactor::redact(rr.scope_target)));
                    rr.created_at = epoch_ms();
                    rr.revoked = false;
                    // Deactivate any older identical scope rule to avoid duplicates.
                    for (auto& old : sp.remembered_rules) {
                        if (!old.revoked && old.category == rr.category &&
                            old.scope_branch == rr.scope_branch &&
                            old.scope_target == rr.scope_target) {
                            old.revoked = true;
                            old.revoked_at = epoch_ms();
                        }
                    }
                    sp.remembered_rules.push_back(rr);
                    sp.updated_at = epoch_ms();
                    policy_store_.save(sp);
                    sync_project_policy_to_tasks_locked(sp, proj);

                    target->status = "remembered";
                    target->resolved_at = epoch_ms();

                    Json a = Json::object();
                    a["timestamp_ms"] = epoch_ms();
                    a["project"] = task.project;
                    a["project_identity"] = id.identity_id;
                    a["task_id"] = task.task_id;
                    a["action_type"] = "remember_project";
                    a["category"] = target->category;
                    a["category_zh"] = target->category_zh;
                    a["effect"] = "allow";
                    a["rule_source"] = "project_remembered";
                    a["matched_rule_id"] = rr.rule_id;
                    a["scope_branch"] = rr.scope_branch;
                    a["scope_target"] = Redactor::redact(rr.scope_target);
                    a["scope"] = target->scope;
                    a["reason"] = "用户已在项目内记住该作用域授权（同分支同目标后续不再重复询问，可随时撤销）";
                    a["command"] = target->command;
                    record_audit_locked(&task, id.identity_id, a);
                    exec_policy = task.policy;
                } else {
                    target->status = "approved_once";
                    target->resolved_at = epoch_ms();

                    Json a = Json::object();
                    a["timestamp_ms"] = epoch_ms();
                    a["project"] = task.project;
                    a["project_identity"] = task.policy.project_identity;
                    a["task_id"] = task.task_id;
                    a["action_type"] = "approve_once";
                    a["category"] = target->category;
                    a["category_zh"] = target->category_zh;
                    a["effect"] = "allow";
                    a["rule_source"] = "one_time";
                    a["scope_branch"] = target->scope_branch;
                    a["scope_target"] = target->scope_target;
                    a["scope"] = target->scope;
                    a["reason"] = "用户仅本次允许执行（不记住规则，下次同类操作继续校验）";
                    a["command"] = target->command;
                    record_audit_locked(&task, task.policy.project_identity, a);

                    // Build ephemeral one-shot policy allowing ONLY this single action scope through ohdev-guard!
                    exec_policy = task.policy;
                    RememberedRule otg;
                    otg.rule_id = "once-" + target->id;
                    otg.project_identity = task.policy.project_identity;
                    otg.project_name = task.project;
                    otg.category = target->category;
                    otg.effect = "allow";
                    otg.scope_branch = target->scope_branch.empty() ? task.branch : target->scope_branch;
                    otg.scope_target = target->scope_target;
                    otg.scope_workspace = task.policy.workspace_root;
                    exec_policy.one_time_grants.push_back(std::move(otg));
                    use_temp_one_shot_policy = true;
                }

                exec_key = "confirm_exec:" + target->idempotency_key;
                if (!task.has_completed_side_effect(exec_key)) {
                    cmd_to_run = target->command;
                    repo_subdir = task.repo_name;
                    should_exec = true;
                }
            } else if (action == "cancel") {
                target->status = "cancelled";
                target->resolved_at = epoch_ms();
                task.add_message("policy", "已取消待确认操作（不会自动执行）", target->command);
                Json a = Json::object();
                a["timestamp_ms"] = epoch_ms();
                a["project"] = task.project;
                a["project_identity"] = task.policy.project_identity;
                a["task_id"] = task.task_id;
                a["action_type"] = "cancel";
                a["category"] = target->category;
                a["category_zh"] = target->category_zh;
                a["effect"] = "cancelled";
                a["rule_source"] = "cancelled";
                a["scope_branch"] = target->scope_branch;
                a["scope_target"] = target->scope_target;
                a["scope"] = target->scope;
                a["reason"] = "用户取消了授权请求，操作未执行且不会在稍后自动执行";
                a["command"] = target->command;
                record_audit_locked(&task, task.policy.project_identity, a);
                if (task.count_pending_confirmations() == 0 && task.status == "waiting_confirm") {
                    task.status = "idle";
                }
            } else {
                target->status = "rejected";
                target->resolved_at = epoch_ms();
                task.add_message("policy", "已拒绝待确认操作", target->command);
                Json a = Json::object();
                a["timestamp_ms"] = epoch_ms();
                a["project"] = task.project;
                a["project_identity"] = task.policy.project_identity;
                a["task_id"] = task.task_id;
                a["action_type"] = "reject";
                a["category"] = target->category;
                a["category_zh"] = target->category_zh;
                a["effect"] = "deny";
                a["rule_source"] = "rejected";
                a["scope_branch"] = target->scope_branch;
                a["scope_target"] = target->scope_target;
                a["scope"] = target->scope;
                a["reason"] = "用户明确拒绝该授权请求";
                a["command"] = target->command;
                record_audit_locked(&task, task.policy.project_identity, a);
                if (task.count_pending_confirmations() == 0 && task.status == "waiting_confirm") {
                    task.status = "idle";
                }
            }
            store_.save(task);
        }

        int exec_rc = -1;
        std::string exec_out;
        if (should_exec && !proj.name.empty()) {
            bool skip = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                tasks_[tid].begin_step(exec_key, "confirm_action", "执行已确认操作", cmd_to_run,
                                       true, skip);
                store_.save(tasks_[tid]);
            }
            if (!skip) {
                std::string task_ws_host;
                std::string task_copy_id;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    task_ws_host = task_workspace_host_path(tasks_[tid], proj);
                    task_copy_id = tasks_[tid].task_copy_id;
                }
                std::string policy_arg = store_.policy_dir(tid);
                std::string temp_once_dir;
                if (use_temp_one_shot_policy) {
                    temp_once_dir = store_.task_dir(tid) + "/once-" + cid;
                    ensure_dir_recursive(temp_once_dir, 0755);
                    atomic_write_file(temp_once_dir + "/policy.json", exec_policy.to_json().dump() + "\n", 0644);
                    policy_arg = temp_once_dir;
                }
                int64_t ms = 0;
                exec_rc = run_in_project(proj.name, task_ws_host, repo_subdir,
                                         policy_arg, store_.audit_path(tid), tid,
                                         {"/bin/sh", "-c", cmd_to_run}, exec_out, ms, true, task_copy_id);
                if (!temp_once_dir.empty()) {
                    ::unlink((temp_once_dir + "/policy.json").c_str());
                    ::rmdir(temp_once_dir.c_str());
                }
                std::lock_guard<std::mutex> lk(mu_);
                TaskState& task = tasks_[tid];
                task.complete_step(exec_key, exec_rc, exec_out, ms);
                task.add_decision("已批准并执行确认项: " + cmd_to_run + " (exit " + std::to_string(exec_rc) + ")");
                task.add_message("command", "已确认执行: " + cmd_to_run, exec_out,
                                 exec_rc == 0 ? "" : exec_out, exec_rc);
                refresh_git_evidence(task, proj);
                ingest_audit_file(task);
                if (task.count_pending_confirmations() == 0 && task.status == "waiting_confirm") {
                    task.status = (exec_rc == 0) ? "completed" : "failed";
                    task.waiting_reason = task.compute_waiting_reason();
                }
                store_.save(task);
            }
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["executed"] = should_exec;
        r["exit_code"] = exec_rc;
        r["output"] = Redactor::redact(exec_out);
        r["task"] = tasks_[tid].to_json();
        return r;
    }

    Json op_get_project_policy(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj_name = req.get_string("project");
        std::string repo_subdir = req.get_string("repo_subdir");
        std::string tid = req.get_string("task_id");
        if (proj_name.empty() && !tid.empty() && tasks_.count(tid)) {
            proj_name = tasks_[tid].project;
            if (repo_subdir.empty()) repo_subdir = tasks_[tid].repo_name;
        }
        if (proj_name.empty() && !active_task_id_.empty() && tasks_.count(active_task_id_)) {
            proj_name = tasks_[active_task_id_].project;
            if (repo_subdir.empty()) repo_subdir = tasks_[active_task_id_].repo_name;
        }
        ProjectInfo proj;
        if (!find_project(proj_name, proj)) {
            return error_resp("project_not_found", "未找到项目: " + proj_name);
        }
        if (repo_subdir.empty()) repo_subdir = proj.repo_subdir;
        TrustedProjectIdentity id = TrustedProjectIdentity::compute(
            proj.name, proj.uid, proj.workspace_host_path, repo_subdir);
        StoredProjectPolicy sp = policy_store_.load_or_default(id);
        std::string ws_root = cfg_.direct_exec ? proj.workspace_host_path : "/workspace";
        std::string repo_dir = (repo_subdir.empty() || repo_subdir == ".")
                                   ? proj.workspace_host_path
                                   : (proj.workspace_host_path + "/" + repo_subdir);
        std::string live_branch = SharedPolicyEvaluator::detect_live_branch(
            repo_dir, proj.workspace_host_path, proj.branch);
        PolicyConfig eff = sp.build_effective_policy(tid, ws_root, live_branch, repo_dir);

        Json r = Json::object();
        r["ok"] = true;
        r["identity"] = id.to_json();
        r["stored_policy"] = sp.to_json();
        r["effective_policy"] = eff.to_json();
        Json aud = Json::array();
        for (const auto& a : policy_store_.load_audit(id.identity_id)) aud.push_back(a);
        r["project_audit_log"] = std::move(aud);
        r["system_changes"] = system_mgr_.to_json_array();
        return r;
    }

    Json op_set_project_rule(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj_name = req.get_string("project");
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string repo_subdir = req.get_string("repo_subdir");
        if (proj_name.empty() && !tid.empty() && tasks_.count(tid)) {
            proj_name = tasks_[tid].project;
            if (repo_subdir.empty()) repo_subdir = tasks_[tid].repo_name;
        }
        std::string cat_str = req.get_string("category");
        std::string eff_str = req.get_string("effect");

        ActionCategory cat = ActionCategory::SensitiveResource;
        if (!parse_category(cat_str, cat)) {
            return error_resp("invalid_category", "未知动作类别: " + cat_str);
        }
        if (!is_project_configurable_category(cat)) {
            return error_resp("system_policy_separate",
                              "敏感资源与系统修改属于受保护边界，不能通过普通项目策略放宽");
        }
        if (eff_str != "allow" && eff_str != "ask" && eff_str != "deny") {
            return error_resp("invalid_effect", "规则仅支持 allow / ask / deny");
        }

        ProjectInfo proj;
        if (!find_project(proj_name, proj)) {
            return error_resp("project_not_found", "未找到项目: " + proj_name);
        }
        if (repo_subdir.empty()) repo_subdir = proj.repo_subdir;
        TrustedProjectIdentity id = TrustedProjectIdentity::compute(
            proj.name, proj.uid, proj.workspace_host_path, repo_subdir);
        StoredProjectPolicy sp = policy_store_.load_or_default(id);
        sp.base_rules[cat_str] = parse_effect(eff_str);
        sp.updated_at = epoch_ms();
        policy_store_.save(sp);
        sync_project_policy_to_tasks_locked(sp, proj);

        TaskState* task_ptr = (!tid.empty() && tasks_.count(tid)) ? &tasks_[tid] : nullptr;
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["project"] = proj.name;
        a["project_identity"] = id.identity_id;
        a["task_id"] = task_ptr ? task_ptr->task_id : "";
        a["action_type"] = "set_rule";
        a["category"] = cat_str;
        a["category_zh"] = category_label_zh(cat);
        a["effect"] = eff_str;
        a["rule_source"] = "project_base";
        a["scope"] = "项目 " + proj.name + "（身份 " + id.identity_id.substr(0, 14) + "）";
        a["reason"] = std::string("用户将项目基础规则「") + category_label_zh(cat) + "」调整为 " + eff_str;
        a["command"] = "policy:" + cat_str + "=" + eff_str;
        record_audit_locked(task_ptr, id.identity_id, a);
        if (task_ptr) store_.save(*task_ptr);

        Json r = Json::object();
        r["ok"] = true;
        r["stored_policy"] = sp.to_json();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_remember_project_rule(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj_name = req.get_string("project");
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string repo_subdir = req.get_string("repo_subdir");
        if (proj_name.empty() && !tid.empty() && tasks_.count(tid)) {
            proj_name = tasks_[tid].project;
            if (repo_subdir.empty()) repo_subdir = tasks_[tid].repo_name;
        }
        std::string cat_str = req.get_string("category");
        std::string eff_str = req.get_string("effect", "allow");
        ActionCategory cat = ActionCategory::SensitiveResource;
        if (!parse_category(cat_str, cat) || !is_project_configurable_category(cat)) {
            return error_resp("system_policy_separate",
                              "系统修改与敏感资源不可记入普通项目规则，请使用独立系统变更授权");
        }
        if (eff_str != "allow" && eff_str != "deny") {
            return error_resp("invalid_effect", "项目记住规则仅支持 allow 或 deny");
        }

        ProjectInfo proj;
        if (!find_project(proj_name, proj)) {
            return error_resp("project_not_found", "未找到项目: " + proj_name);
        }
        if (repo_subdir.empty()) repo_subdir = proj.repo_subdir;
        TrustedProjectIdentity id = TrustedProjectIdentity::compute(
            proj.name, proj.uid, proj.workspace_host_path, repo_subdir);
        std::string ws_root = cfg_.direct_exec ? proj.workspace_host_path : "/workspace";
        std::string repo_dir = (repo_subdir.empty() || repo_subdir == ".")
                                   ? proj.workspace_host_path
                                   : (proj.workspace_host_path + "/" + repo_subdir);
        std::string live_branch = SharedPolicyEvaluator::detect_live_branch(
            repo_dir, proj.workspace_host_path, proj.branch);

        std::string scope_branch = req.get_string("scope_branch", live_branch);
        std::string scope_target = req.get_string("scope_target");
        std::string sample_cmd = req.get_string("command");
        if (scope_target.empty() && !sample_cmd.empty()) {
            PolicyConfig tmp = PolicyConfig::default_for(proj.name, tid, ws_root, live_branch,
                                                         id.identity_id, id.repo_name);
            auto d = SharedPolicyEvaluator::evaluate_command(tmp, sample_cmd, ws_root, 0, repo_dir);
            scope_target = d.scope_target;
            if (req.get_string("scope_branch").empty()) scope_branch = d.scope_branch;
        }
        if (scope_target.empty() && cat != ActionCategory::ExternalWrite) {
            scope_target = "workspace:" + ws_root + "|branch:" + scope_branch;
        }
        if (cat == ActionCategory::ExternalWrite && scope_target.empty()) {
            return error_resp("missing_target_scope", "外部写入记住规则必须绑定具体远端与目标分支作用域");
        }

        StoredProjectPolicy sp = policy_store_.load_or_default(id);
        RememberedRule rr;
        rr.rule_id = "rule-" + fnv1a_hex(id.identity_id + "|" + cat_str + "|" + scope_branch + "|" +
                                         scope_target + "|" + std::to_string(epoch_ms()))
                                   .substr(0, 12);
        rr.project_identity = id.identity_id;
        rr.project_name = proj.name;
        rr.category = cat_str;
        rr.effect = eff_str;
        rr.scope_branch = scope_branch;
        rr.scope_target = scope_target;
        rr.scope_workspace = ws_root;
        rr.label_zh = std::string("项目内记住「") + category_label_zh(cat) + "」· 分支 " +
                      scope_branch + (scope_target.empty() ? "" : (" · " + Redactor::redact(scope_target)));
        rr.created_at = epoch_ms();
        rr.revoked = false;

        for (auto& old : sp.remembered_rules) {
            if (!old.revoked && old.category == rr.category &&
                old.scope_branch == rr.scope_branch && old.scope_target == rr.scope_target) {
                old.revoked = true;
                old.revoked_at = epoch_ms();
            }
        }
        sp.remembered_rules.push_back(rr);
        sp.updated_at = epoch_ms();
        policy_store_.save(sp);
        sync_project_policy_to_tasks_locked(sp, proj);

        TaskState* task_ptr = (!tid.empty() && tasks_.count(tid)) ? &tasks_[tid] : nullptr;
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["project"] = proj.name;
        a["project_identity"] = id.identity_id;
        a["task_id"] = task_ptr ? task_ptr->task_id : "";
        a["action_type"] = "remember_project";
        a["category"] = cat_str;
        a["category_zh"] = category_label_zh(cat);
        a["effect"] = eff_str;
        a["rule_source"] = "project_remembered";
        a["matched_rule_id"] = rr.rule_id;
        a["scope_branch"] = scope_branch;
        a["scope_target"] = Redactor::redact(scope_target);
        a["scope"] = "项目 " + proj.name + " · 分支 " + scope_branch + " · " + Redactor::redact(scope_target);
        a["reason"] = "已持久化项目内记住规则（仅对可信身份 " + id.identity_id.substr(0, 14) + " 生效）";
        a["command"] = Redactor::redact(sample_cmd.empty() ? ("remember:" + cat_str) : sample_cmd);
        record_audit_locked(task_ptr, id.identity_id, a);
        if (task_ptr) store_.save(*task_ptr);

        Json r = Json::object();
        r["ok"] = true;
        r["rule"] = rr.to_json();
        r["stored_policy"] = sp.to_json();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_revoke_project_rule(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj_name = req.get_string("project");
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string rule_id = req.get_string("rule_id");
        std::string repo_subdir = req.get_string("repo_subdir");
        if (proj_name.empty() && !tid.empty() && tasks_.count(tid)) {
            proj_name = tasks_[tid].project;
            if (repo_subdir.empty()) repo_subdir = tasks_[tid].repo_name;
        }
        if (rule_id.empty()) return error_resp("missing_rule_id", "请指定要撤销的规则 ID");

        ProjectInfo proj;
        if (!find_project(proj_name, proj)) {
            return error_resp("project_not_found", "未找到项目: " + proj_name);
        }
        if (repo_subdir.empty()) repo_subdir = proj.repo_subdir;
        TrustedProjectIdentity id = TrustedProjectIdentity::compute(
            proj.name, proj.uid, proj.workspace_host_path, repo_subdir);
        StoredProjectPolicy sp = policy_store_.load_or_default(id);

        bool found_rule = false;
        std::string revoked_cat;
        std::string revoked_label;
        for (auto& r : sp.remembered_rules) {
            if (r.rule_id == rule_id && !r.revoked) {
                r.revoked = true;
                r.revoked_at = epoch_ms();
                found_rule = true;
                revoked_cat = r.category;
                revoked_label = r.label_zh;
                break;
            }
        }
        if (!found_rule) {
            return error_resp("rule_not_found", "未找到生效中的规则: " + rule_id);
        }
        sp.updated_at = epoch_ms();
        policy_store_.save(sp);
        sync_project_policy_to_tasks_locked(sp, proj);

        TaskState* task_ptr = (!tid.empty() && tasks_.count(tid)) ? &tasks_[tid] : nullptr;
        ActionCategory cat = ActionCategory::ReadOnly;
        parse_category(revoked_cat, cat);
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["project"] = proj.name;
        a["project_identity"] = id.identity_id;
        a["task_id"] = task_ptr ? task_ptr->task_id : "";
        a["action_type"] = "revoke";
        a["category"] = revoked_cat;
        a["category_zh"] = category_label_zh(cat);
        a["effect"] = "revoked";
        a["rule_source"] = "revoked";
        a["matched_rule_id"] = rule_id;
        a["scope"] = "项目 " + proj.name + "（身份 " + id.identity_id.substr(0, 14) + "）";
        a["reason"] = "用户已撤销项目内记住规则（对下一条命令立即生效）：" + revoked_label;
        a["command"] = "revoke:" + rule_id;
        record_audit_locked(task_ptr, id.identity_id, a);
        if (task_ptr) {
            task_ptr->add_message("policy", "已撤销项目授权规则",
                                  "规则 " + rule_id + " 已失效，下一条命令将按默认策略重新校验。");
            store_.save(*task_ptr);
        }

        Json r = Json::object();
        r["ok"] = true;
        r["revoked_rule_id"] = rule_id;
        r["stored_policy"] = sp.to_json();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_reset_project_policy(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj_name = req.get_string("project");
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string repo_subdir = req.get_string("repo_subdir");
        if (proj_name.empty() && !tid.empty() && tasks_.count(tid)) {
            proj_name = tasks_[tid].project;
            if (repo_subdir.empty()) repo_subdir = tasks_[tid].repo_name;
        }

        ProjectInfo proj;
        if (!find_project(proj_name, proj)) {
            return error_resp("project_not_found", "未找到项目: " + proj_name);
        }
        if (repo_subdir.empty()) repo_subdir = proj.repo_subdir;
        TrustedProjectIdentity id = TrustedProjectIdentity::compute(
            proj.name, proj.uid, proj.workspace_host_path, repo_subdir);
        StoredProjectPolicy sp = StoredProjectPolicy::conservative_default(id);
        policy_store_.save(sp);
        sync_project_policy_to_tasks_locked(sp, proj);

        TaskState* task_ptr = (!tid.empty() && tasks_.count(tid)) ? &tasks_[tid] : nullptr;
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["project"] = proj.name;
        a["project_identity"] = id.identity_id;
        a["task_id"] = task_ptr ? task_ptr->task_id : "";
        a["action_type"] = "revoke";
        a["category"] = "local_edit_exec";
        a["category_zh"] = "项目策略重置";
        a["effect"] = "revoked";
        a["rule_source"] = "revoked";
        a["scope"] = "项目 " + proj.name + "（身份 " + id.identity_id.substr(0, 14) + "）";
        a["reason"] = "已撤销全部持久规则，回到单项目的保守默认策略（对下一条命令立即生效）";
        a["command"] = "reset_project_policy";
        record_audit_locked(task_ptr, id.identity_id, a);
        if (task_ptr) {
            task_ptr->add_message("policy", "已恢复保守默认策略",
                                  "已撤销该项目全部持久规则，下一条命令起生效。");
            store_.save(*task_ptr);
        }

        Json r = Json::object();
        r["ok"] = true;
        r["stored_policy"] = sp.to_json();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_exec_guarded(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string cmd = req.get_string("command");
        if (cmd.empty()) return error_resp("empty_command", "缺少待执行命令");

        ProjectInfo proj;
        std::string repo_subdir;
        std::string policy_dir_path;
        std::string audit_file_path;
        std::string task_ws_host;
        std::string task_copy_id;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            if (!find_project(it->second.project, proj)) {
                return error_resp("project_not_found", "未找到项目: " + it->second.project);
            }
            expire_and_audit_locked(it->second);
            refresh_task_policy_locked(it->second, proj);
            store_.save(it->second);
            repo_subdir = it->second.repo_name;
            policy_dir_path = store_.policy_dir(tid);
            audit_file_path = store_.audit_path(tid);
            task_ws_host = task_workspace_host_path(it->second, proj);
            task_copy_id = it->second.task_copy_id;
        }

        std::string out;
        int64_t ms = 0;
        int rc = run_in_project(proj.name, task_ws_host, repo_subdir,
                                policy_dir_path, audit_file_path, tid,
                                {"/bin/sh", "-c", cmd}, out, ms, true, task_copy_id);

        std::lock_guard<std::mutex> lk(mu_);
        TaskState& task = tasks_[tid];
        ingest_audit_file(task);
        refresh_git_evidence(task, proj);
        refresh_task_policy_locked(task, proj);
        if (rc == 125 && task.count_pending_confirmations() > 0) {
            task.status = "waiting_confirm";
        }
        store_.save(task);

        Json r = Json::object();
        r["ok"] = true;
        r["exit_code"] = rc;
        r["allowed"] = (rc != 125 && rc != 126);
        r["blocked"] = (rc == 126);
        r["needs_confirmation"] = (rc == 125);
        r["elapsed_ms"] = ms;
        r["output"] = Redactor::redact(out);
        r["task"] = task.to_json();
        return r;
    }

    Json op_system_request_change(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();
        std::string action_kind = req.get_string("action_kind", "runtime_setting");
        std::string title = req.get_string("title");
        std::string description = req.get_string("description");
        std::string target_key = req.get_string("target_key");
        std::string desired_value = req.get_string("desired_value");
        int64_t timeout_ms = req.get_int("timeout_ms", 60000);

        SystemChangeRecord rec;
        std::string err;
        if (!system_mgr_.request_change(action_kind, title, description, target_key,
                                        desired_value, timeout_ms, rec, err)) {
            return error_resp("invalid_system_change", err);
        }

        TaskState* task_ptr = (!active_task_id_.empty() && tasks_.count(active_task_id_))
                                  ? &tasks_[active_task_id_]
                                  : nullptr;
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["project"] = task_ptr ? task_ptr->project : "system";
        a["project_identity"] = task_ptr ? task_ptr->policy.project_identity : "system";
        a["task_id"] = task_ptr ? task_ptr->task_id : "";
        a["action_type"] = "system_request";
        a["category"] = "system_modify";
        a["category_zh"] = category_label_zh(ActionCategory::SystemModify);
        a["effect"] = "ask";
        a["rule_source"] = "system_separate";
        a["scope"] = rec.scope;
        a["reason"] = "发起独立系统变更申请（需单独批准，普通项目许可不可替代，支持快照回退）";
        a["command"] = rec.target_key + "=" + Redactor::redact(rec.desired_value);
        if (task_ptr) {
            record_audit_locked(task_ptr, task_ptr->policy.project_identity, a);
            store_.save(*task_ptr);
        }

        Json r = Json::object();
        r["ok"] = true;
        r["change"] = rec.to_json();
        r["system_changes"] = system_mgr_.to_json_array();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_system_resolve_change(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();
        std::string change_id = req.get_string("change_id");
        std::string action = req.get_string("action", "reject");

        SystemChangeRecord rec;
        std::string err;
        bool ok = system_mgr_.resolve_change(change_id, action, rec, err);

        TaskState* task_ptr = (!active_task_id_.empty() && tasks_.count(active_task_id_))
                                  ? &tasks_[active_task_id_]
                                  : nullptr;
        if (ok) {
            Json a = Json::object();
            a["timestamp_ms"] = epoch_ms();
            a["project"] = task_ptr ? task_ptr->project : "system";
            a["project_identity"] = task_ptr ? task_ptr->policy.project_identity : "system";
            a["task_id"] = task_ptr ? task_ptr->task_id : "";
            a["action_type"] = (action == "approve_and_apply") ? "system_grant"
                             : (action == "cancel" ? "cancel" : "reject");
            a["category"] = "system_modify";
            a["category_zh"] = category_label_zh(ActionCategory::SystemModify);
            a["effect"] = (action == "approve_and_apply") ? "allow"
                        : (action == "cancel" ? "cancelled" : "deny");
            a["rule_source"] = "system_separate";
            a["scope"] = rec.scope;
            a["reason"] = rec.reason;
            a["command"] = rec.target_key + "=" + Redactor::redact(rec.desired_value);
            if (task_ptr) {
                record_audit_locked(task_ptr, task_ptr->policy.project_identity, a);
                store_.save(*task_ptr);
            }
        }

        Json r = Json::object();
        r["ok"] = ok;
        if (!ok) {
            r["error_code"] = "system_change_closed";
            r["error"] = err;
        }
        r["change"] = rec.to_json();
        r["system_changes"] = system_mgr_.to_json_array();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_system_rollback_change(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string change_id = req.get_string("change_id");
        SystemChangeRecord rec;
        std::string err;
        if (!system_mgr_.rollback_change(change_id, rec, err)) {
            return error_resp("rollback_failed", err);
        }
        TaskState* task_ptr = (!active_task_id_.empty() && tasks_.count(active_task_id_))
                                  ? &tasks_[active_task_id_]
                                  : nullptr;
        if (task_ptr) {
            Json a = Json::object();
            a["timestamp_ms"] = epoch_ms();
            a["project"] = task_ptr->project;
            a["project_identity"] = task_ptr->policy.project_identity;
            a["task_id"] = task_ptr->task_id;
            a["action_type"] = "system_rollback";
            a["category"] = "system_modify";
            a["category_zh"] = category_label_zh(ActionCategory::SystemModify);
            a["effect"] = "revoked";
            a["rule_source"] = "system_separate";
            a["scope"] = rec.scope;
            a["reason"] = rec.reason;
            a["command"] = "rollback:" + rec.change_id;
            record_audit_locked(task_ptr, task_ptr->policy.project_identity, a);
            store_.save(*task_ptr);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["change"] = rec.to_json();
        r["system_changes"] = system_mgr_.to_json_array();
        if (task_ptr) r["task"] = task_ptr->to_json();
        return r;
    }

    Json op_system_list_changes() {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();
        Json r = Json::object();
        r["ok"] = true;
        r["system_changes"] = system_mgr_.to_json_array();
        return r;
    }

    Json op_auth_status() {
        Json r = Json::object();
        r["ok"] = true;
        r["coordinator_enabled"] = coord_store_.is_enabled();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        if (!device_login_code_.empty()) {
            Json dl = Json::object();
            dl["status"] = device_login_status_;
            dl["url"] = device_login_url_;
            dl["code"] = device_login_code_;
            r["device_login"] = std::move(dl);
        }
        return r;
    }

    Json op_auth_set_api_key(const Json& req) {
        std::string key = req.get_string("api_key");
        bool saved = CodexAdapter::save_api_key(cfg_.auth_dir, key);
        std::fill(key.begin(), key.end(), '\0');
        if (!saved) {
            return error_resp("invalid_api_key", "API Key 长度不足或写入受保护凭据目录失败");
        }
        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& kv : tasks_) {
                if (kv.second.status == "auth_required") {
                    kv.second.status = "idle";
                    kv.second.last_error.clear();
                    kv.second.add_message("progress", "授权已就绪", auth.summary);
                    store_.save(kv.second);
                }
            }
        }
        Json r = Json::object();
        r["ok"] = true;
        r["auth"] = auth.to_json();
        return r;
    }

    Json op_auth_start_device() {
        // Trigger `codex login --device-auth` asynchronously and return guidance/code.
        // Secrets are never returned; only public verification URL & one-time code.
        device_login_status_ = "starting";
        device_login_url_ = "https://auth.openai.com/codex/device";
        device_login_code_.clear();
        Json r = Json::object();
        r["ok"] = true;
        r["message"] = "请在设备终端或已授权浏览器中完成 `codex login --device-auth`，或在下方粘贴 API Key。";
        r["url"] = device_login_url_;
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        return r;
    }

    Json op_auth_revoke() {
        CodexAdapter::revoke_auth(cfg_.auth_dir);
        device_login_status_.clear();
        device_login_url_.clear();
        device_login_code_.clear();
        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        Json r = Json::object();
        r["ok"] = true;
        r["message"] = "已撤销本机 Codex 授权，项目目录与本地 Git 改动保持不变。";
        r["auth"] = auth.to_json();
        return r;
    }

    // ---- Circle-to-Fix Selection Handoff & In-Place Trial ----

    bool handoff_enabled() const {
        return !is_file(cfg_.state_dir + "/handoff.disabled");
    }

    static bool read_json_file(const std::string& path, Json& out) {
        std::ifstream in(path);
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        return Json::parse(ss.str(), out) && out.is_object();
    }

    std::string resolve_preview_project(const std::string& requested) const {
        if (!requested.empty()) return requested;
        std::ifstream in(cfg_.dev_root + "/runtime/active-preview");
        if (in) {
            std::string name;
            std::getline(in, name);
            name = trim(name);
            if (!name.empty()) return name;
        }
        if (is_file(cfg_.dev_root + "/projects/focus-timer/app/scene.json")) {
            return "focus-timer";
        }
        for (const auto& p : scan_projects()) {
            if (is_file(cfg_.dev_root + "/projects/" + p.name + "/app/scene.json")) {
                return p.name;
            }
        }
        return "";
    }

    bool load_app_scene(const std::string& project, Json& out) const {
        return read_json_file(cfg_.dev_root + "/projects/" + project + "/app/scene.json", out);
    }

    bool load_app_current(const std::string& project, Json& out) const {
        return read_json_file(cfg_.dev_root + "/projects/" + project + "/app/current.json", out);
    }

    bool load_app_controls(const std::string& project, Json& out) const {
        return read_json_file(cfg_.dev_root + "/projects/" + project + "/app/preview/controls.json", out);
    }

    int run_ohapp(const std::vector<std::string>& args, std::string& output_out, int64_t& elapsed_ms_out) const {
        auto t0 = std::chrono::steady_clock::now();
        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            output_out = "pipe failed";
            elapsed_ms_out = 0;
            return -1;
        }
        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            output_out = "fork failed";
            elapsed_ms_out = 0;
            return -1;
        }
        if (pid == 0) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            ::setenv("OHDEV_ROOT", cfg_.dev_root.c_str(), 1);
            std::vector<std::string> full;
            full.push_back(cfg_.ohapp_bin);
            for (const auto& a : args) full.push_back(a);
            std::vector<char*> cargv;
            for (auto& s : full) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            std::fprintf(stderr, "exec %s failed: %s\n", cargv[0], std::strerror(errno));
            _exit(127);
        }
        ::close(pipefd[1]);
        output_out.clear();
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            if (output_out.size() < 65536) output_out.append(buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        auto t1 = std::chrono::steady_clock::now();
        elapsed_ms_out = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        output_out = Redactor::redact(output_out);
        if (WIFEXITED(st)) return WEXITSTATUS(st);
        if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
        return -1;
    }

    bool find_project_info(const std::string& project, ProjectInfo& out) const {
        for (const auto& p : scan_projects()) {
            if (p.name == project) {
                out = p;
                return true;
            }
        }
        return false;
    }

    std::string find_task_for_project_locked(const std::string& project) const {
        if (!active_task_id_.empty()) {
            auto it = tasks_.find(active_task_id_);
            if (it != tasks_.end() && it->second.project == project) return it->first;
        }
        std::string best_id;
        int64_t best_ts = -1;
        for (const auto& kv : tasks_) {
            if (kv.second.project == project && kv.second.updated_at >= best_ts) {
                best_ts = kv.second.updated_at;
                best_id = kv.first;
            }
        }
        return best_id;
    }

    TaskState& ensure_task_for_project_locked(const ProjectInfo& found, const AuthStatus& auth) {
        std::string existing = find_task_for_project_locked(found.name);
        if (!existing.empty()) {
            active_task_id_ = existing;
            refresh_task_policy_locked(tasks_[existing], found);
            return tasks_[existing];
        }
        TaskState task;
        task.task_id = found.name + "-" + std::to_string(epoch_ms() % 1000000);
        task.title = found.name + " 原处圈选修复";
        task.project = found.name;
        task.repo_name = found.repo_subdir;
        task.branch = found.branch;
        task.base_commit = found.head_commit;
        task.status = auth.configured ? "idle" : "auth_required";
        if (!auth.configured) task.last_error = auth.summary;
        task.created_at = epoch_ms();
        task.updated_at = task.created_at;

        std::string ws_root = cfg_.direct_exec ? found.workspace_host_path : "/workspace";
        refresh_task_policy_locked(task, found);

        struct utsname u {};
        std::string arch = (::uname(&u) == 0) ? u.machine : "aarch64";
        task.evidence.test_command = found.default_test_cmd;
        task.evidence.device_uid = found.uid;
        task.evidence.device_arch = arch;
        task.evidence.workspace_path = (found.repo_subdir == ".") ? ws_root : (ws_root + "/" + found.repo_subdir);
        task.evidence.engine_name = engine_->engine_name();
        task.evidence.engine_version = auth.version;
        task.add_message("progress", "任务已绑定预览项目",
                         "项目 " + found.name + "（分支 " + found.branch + "，uid=" +
                             std::to_string(found.uid) + "）已绑定，可接收圈选局部证据。");
        store_.save(task);
        active_task_id_ = task.task_id;
        tasks_[task.task_id] = std::move(task);
        return tasks_[active_task_id_];
    }

    static std::string repo_host_dir_for(const ProjectInfo& proj) {
        return (proj.repo_subdir.empty() || proj.repo_subdir == ".")
                   ? proj.workspace_host_path
                   : (proj.workspace_host_path + "/" + proj.repo_subdir);
    }

    void sync_external_trial_resolution_locked(const std::string& project,
                                               const ProjectInfo* proj,
                                               const Json& cur_json) {
        std::string tid = find_task_for_project_locked(project);
        if (tid.empty()) return;
        TaskState& task = tasks_[tid];
        if (task.active_handoff.trial_status != "candidate_ready") return;
        std::string live_active = cur_json.get_string("active");
        std::string live_stable = cur_json.get_string("stable");
        if (live_active != "stable") return;

        if (!task.active_handoff.candidate_release.empty() &&
            live_stable == task.active_handoff.candidate_release) {
            task.active_handoff.trial_status = "kept";
            task.active_handoff.kept_release = live_stable;
            task.active_handoff.updated_at = epoch_ms();
            task.handoff_history.push_back(task.active_handoff);
            task.add_message("progress", "已在应用内保留候选版本: " + live_stable,
                             "候选版本已升级为稳定版，计时与工作区编辑已保留。");
            if (proj) refresh_git_evidence(task, *proj);
            store_.save(task);
        } else {
            // Candidate was rolled back externally (e.g. via in-app RFB UNDO tap).
            std::vector<std::string> restored, manual;
            if (proj && !task.active_handoff.snapshot_dir.empty()) {
                WorkspaceSnapshot::rollback_turn_safely(repo_host_dir_for(*proj),
                                                        task.active_handoff.snapshot_dir,
                                                        restored, manual);
            }
            task.active_handoff.trial_status = "rolled_back";
            task.active_handoff.updated_at = epoch_ms();
            task.handoff_history.push_back(task.active_handoff);
            task.add_message("progress", "已撤回候选版本至稳定版: " + live_stable,
                             "稳定版已恢复，原有编辑与计时状态未丢。");
            if (proj) refresh_git_evidence(task, *proj);
            store_.save(task);
        }
    }

    Json op_get_preview_status(const Json& req) {
        std::string project = resolve_preview_project(req.get_string("project"));
        Json r = Json::object();
        r["ok"] = true;
        r["handoff_enabled"] = handoff_enabled();
        r["project"] = project;
        r["running"] = any_task_running();
        r["cancelled_selections"] = cancelled_selections_;
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();

        ProjectInfo proj_info;
        bool has_proj = !project.empty() && find_project_info(project, proj_info);

        Json scene_json, cur_json, ctrl_json;
        if (!project.empty()) {
            if (load_app_scene(project, scene_json)) r["scene"] = scene_json;
            if (load_app_current(project, cur_json)) r["current"] = cur_json;
            if (load_app_controls(project, ctrl_json)) r["controls"] = ctrl_json;
        }

        std::lock_guard<std::mutex> lk(mu_);
        if (!project.empty() && cur_json.is_object()) {
            sync_external_trial_resolution_locked(project, has_proj ? &proj_info : nullptr, cur_json);
        }
        std::string tid = !project.empty() ? find_task_for_project_locked(project) : "";
        r["task_id"] = tid;
        if (!tid.empty()) {
            r["task"] = tasks_[tid].to_json();
        }
        return r;
    }

    Json op_set_handoff_enabled(const Json& req) {
        bool enabled = req.get_bool("enabled", true);
        std::string flag_path = cfg_.state_dir + "/handoff.disabled";
        if (enabled) {
            ::unlink(flag_path.c_str());
        } else {
            ensure_dir_recursive(cfg_.state_dir, 0755);
            atomic_write_file(flag_path, "disabled\n", 0644);
            std::lock_guard<std::mutex> lk(mu_);
            drafts_.clear();
        }
        Json r = Json::object();
        r["ok"] = true;
        r["handoff_enabled"] = handoff_enabled();
        r["message"] = enabled
                           ? "已启用应用圈选交接。"
                           : "已停用选区交接；独立项目对话与应用自身的试用、恢复能力保持可用。";
        return r;
    }

    Json op_prepare_selection(const Json& req) {
        if (!handoff_enabled()) {
            return error_resp("handoff_disabled", "选区交接已停用；请使用独立项目对话或重新启用选区交接。");
        }
        std::string project = resolve_preview_project(req.get_string("project"));
        if (project.empty()) {
            return error_resp("no_active_preview", "未检测到运行中的本地预览应用");
        }
        Json scene_json, ctrl_json;
        if (!load_app_scene(project, scene_json)) {
            return error_resp("scene_missing", "无法读取预览应用版本元数据 (scene.json)");
        }
        if (!load_app_controls(project, ctrl_json)) {
            return error_resp("controls_missing", "无法读取预览应用实时控件布局 (controls.json)");
        }
        ProjectInfo proj_info;
        bool has_proj = find_project_info(project, proj_info);

        int vp_w = static_cast<int>(req.get_int("viewport_w", 0));
        int vp_h = static_cast<int>(req.get_int("viewport_h", 0));
        RectI raw_rect{
            static_cast<int>(req.get_int("x", 0)),
            static_cast<int>(req.get_int("y", 0)),
            static_cast<int>(req.get_int("w", 0)),
            static_cast<int>(req.get_int("h", 0)),
        };

        RectI mapped_rect;
        ControlMatch matched;
        std::vector<std::string> overlapping_ids;
        bool has_match = SelectionHandoff::resolve_selection_against_controls(
            raw_rect, vp_w, vp_h, ctrl_json, mapped_rect, matched, overlapping_ids);

        SelectionDraft draft;
        draft.draft_id = "sel-" + fnv1a_hex(project + "|" + std::to_string(epoch_ms()) + "|" +
                                            std::to_string(mapped_rect.x) + "," + std::to_string(mapped_rect.y));
        draft.project = project;
        draft.repo_path = scene_json.get_string("repo_path", "/workspace/" + project);
        draft.bundle = scene_json.get_string("bundle", "com.sunfmin.preview");
        draft.base_release = scene_json.get_string("active_release");
        draft.base_stable = scene_json.get_string("stable_release");
        draft.base_role = scene_json.get_string("active_role", "stable");
        draft.base_artifact_sha256 = scene_json.get_string("artifact_sha256");
        draft.base_git_head = scene_json.get_string("git_head");
        draft.base_git_dirty = scene_json.get_bool("git_dirty", false);
        draft.viewport_w = vp_w;
        draft.viewport_h = vp_h;
        if (const Json* vp = ctrl_json.get("viewport")) {
            draft.controls_vw = static_cast<int>(vp->get_int("width", vp_w));
            draft.controls_vh = static_cast<int>(vp->get_int("height", vp_h));
            draft.orientation = vp->get_string("orientation", draft.controls_vw > draft.controls_vh ? "landscape" : "portrait");
        } else {
            draft.controls_vw = vp_w;
            draft.controls_vh = vp_h;
            draft.orientation = (vp_w > vp_h) ? "landscape" : "portrait";
        }
        draft.viewport_rect = SelectionHandoff::normalize_rect(raw_rect);
        draft.control_rect = mapped_rect;
        draft.has_match = has_match;
        draft.matched = matched;
        draft.overlapping_ids = std::move(overlapping_ids);
        draft.timer_status = ctrl_json.get_string("timer_status");
        draft.clock = ctrl_json.get_string("clock");
        draft.theme = ctrl_json.get_string("theme");
        draft.primary_align = ctrl_json.get_string("primary_align");
        draft.created_at = epoch_ms();

        if (has_proj && has_match && !matched.source_file.empty()) {
            draft.source_snippet = SelectionHandoff::extract_safe_source_snippet(
                repo_host_dir_for(proj_info), matched.source_file, matched.source_line, 10);
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            draft.target_task_id = find_task_for_project_locked(project);
            if (draft.target_task_id.empty()) draft.target_task_id = project + "（发送时自动绑定任务）";
            std::ostringstream sum;
            sum << (draft.orientation == "landscape" ? "横屏" : "竖屏")
                << " (" << draft.controls_vw << "×" << draft.controls_vh << ") · ";
            if (draft.has_match) {
                sum << "命中控件 " << draft.matched.id << "「" << draft.matched.label << "」("
                    << draft.matched.source_file << ":" << draft.matched.source_line << ")";
            } else {
                sum << "局部选区 (" << draft.control_rect.x << "," << draft.control_rect.y
                    << " " << draft.control_rect.w << "×" << draft.control_rect.h << ")";
            }
            sum << " · 版本 " << draft.base_release;
            draft.evidence_summary_zh = sum.str();

            // Keep bounded recent drafts in memory (local only, never sent to model until confirmed).
            if (drafts_.size() > 32) drafts_.erase(drafts_.begin());
            drafts_[draft.draft_id] = draft;
        }

        Json r = Json::object();
        r["ok"] = true;
        r["model_invoked"] = false;
        r["draft"] = draft.to_json();
        return r;
    }

    Json op_cancel_selection(const Json& req) {
        std::string draft_id = req.get_string("draft_id");
        std::lock_guard<std::mutex> lk(mu_);
        bool removed = false;
        if (!draft_id.empty()) {
            removed = drafts_.erase(draft_id) > 0;
        } else {
            removed = !drafts_.empty();
            drafts_.clear();
        }
        cancelled_selections_ += 1;
        Json r = Json::object();
        r["ok"] = true;
        r["removed"] = removed;
        r["model_invoked"] = false;
        r["cancelled_selections"] = cancelled_selections_;
        return r;
    }

    Json op_submit_selection_fix(const Json& req) {
        if (!handoff_enabled()) {
            return error_resp("handoff_disabled", "选区交接已停用，未向模型发送任何请求。");
        }
        std::string draft_id = req.get_string("draft_id");
        std::string instruction = trim(req.get_string("instruction"));
        std::string turn_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        if (draft_id.empty()) return error_resp("missing_draft", "缺少已确认的选区草稿");
        if (instruction.empty()) return error_resp("empty_instruction", "请输入中文修改指令");

        SelectionDraft draft;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = drafts_.find(draft_id);
            if (it == drafts_.end()) {
                return error_resp("draft_not_found", "选区草稿已取消或不存在，请重新圈选");
            }
            draft = it->second;
        }

        // Verify live app version freshness BEFORE invoking the model or touching workspace!
        Json live_scene;
        std::string stale_reason;
        if (!load_app_scene(draft.project, live_scene) ||
            !SelectionHandoff::check_version_freshness(draft, live_scene, stale_reason)) {
            std::lock_guard<std::mutex> lk(mu_);
            drafts_.erase(draft_id);
            std::string tid = find_task_for_project_locked(draft.project);
            if (!tid.empty()) {
                TaskState& t = tasks_[tid];
                t.active_handoff.trial_status = "stale_version";
                t.active_handoff.error_message = stale_reason.empty() ? "版本已过期，未替换稳定版。" : stale_reason;
                t.active_handoff.updated_at = epoch_ms();
                t.add_message("error", "版本已过期，已拒绝修改", t.active_handoff.error_message);
                store_.save(t);
            }
            return error_resp("stale_version", stale_reason.empty() ? "应用版本已过期，未替换稳定版，请重新圈选。" : stale_reason);
        }

        ProjectInfo proj;
        if (!find_project_info(draft.project, proj)) {
            return error_resp("project_not_found", "未找到对应项目工作区: " + draft.project);
        }

        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        auto net = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec);
        std::string tid;
        std::string resume_tid;
        std::string test_cmd;
        std::string repo_subdir;
        std::string turn_id = "sel-" + std::to_string(epoch_ms());
        std::string snap_dir;
        std::string repo_host_dir = repo_host_dir_for(proj);
        std::string grounded_prompt = SelectionHandoff::build_selection_prompt(draft, instruction);

        {
            std::lock_guard<std::mutex> lk(mu_);
            TaskState& task = ensure_task_for_project_locked(proj, auth);
            tid = task.task_id;
            if (is_task_running(tid)) {
                return error_resp("busy", "当前任务正在执行中，请等待完成或先点击停止");
            }

            // Idempotency guard: never replay a completed side-effect turn!
            if (!turn_key.empty() && task.has_completed_side_effect(turn_key)) {
                drafts_.erase(draft_id);
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                return r;
            }

            if (!auth.configured) {
                task.status = "auth_required";
                task.last_error = auth.summary;
                task.active_handoff.trial_status = "failed";
                task.active_handoff.error_message = auth.summary;
                task.active_handoff.updated_at = epoch_ms();
                task.add_message("error", "需要配置 Codex 授权", auth.summary,
                                 "Not logged in. Run `codex login` or configure API key.", 1);
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "auth_required";
                r["error"] = auth.summary;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["network"] = net.to_json();
                return r;
            }

            if (!net.online) {
                task.status = "offline";
                task.last_error = "当前无网络（离线模式），无法发起圈选模型修复；稳定版未被替换，本地编译与测试仍可用。";
                task.active_handoff.trial_status = "offline";
                task.active_handoff.error_message = task.last_error;
                task.active_handoff.updated_at = epoch_ms();
                task.add_message("error", "模型请求离线不可用", task.last_error,
                                 "Network is unreachable (device offline)", 101);
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "offline";
                r["error"] = task.last_error;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["network"] = net.to_json();
                return r;
            }

            drafts_.erase(draft_id);
            snap_dir = store_.snapshot_dir(tid, turn_id);
            WorkspaceSnapshot::capture_pre_turn(repo_host_dir, snap_dir);

            SelectionHandoffRecord rec;
            rec.turn_id = turn_id;
            rec.draft_id = draft.draft_id;
            rec.instruction = instruction;
            rec.control_id = draft.has_match ? draft.matched.id : "";
            rec.control_label = draft.has_match ? draft.matched.label : "";
            rec.source_file = draft.has_match ? draft.matched.source_file : "";
            rec.source_line = draft.has_match ? draft.matched.source_line : 0;
            rec.orientation = draft.orientation;
            rec.viewport_w = draft.controls_vw;
            rec.viewport_h = draft.controls_vh;
            rec.sel_x = draft.control_rect.x;
            rec.sel_y = draft.control_rect.y;
            rec.sel_w = draft.control_rect.w;
            rec.sel_h = draft.control_rect.h;
            rec.base_release = draft.base_release;
            rec.base_stable = draft.base_stable;
            rec.trial_status = "running";
            rec.snapshot_dir = snap_dir;
            rec.updated_at = epoch_ms();
            task.active_handoff = rec;

            task.last_prompt = instruction;
            task.status = "running";
            task.last_error.clear();
            task.evidence.engine_version = auth.version;
            task.add_message("user",
                             "圈选修复指令 · " + (rec.control_id.empty() ? "局部区域" : rec.control_id),
                             instruction + "\n[" + draft.evidence_summary_zh + "]");
            // Fresh thread per selection handoff avoids stale layout assumptions from prior turns.
            resume_tid.clear();
            test_cmd = task.evidence.test_command;
            repo_subdir = task.repo_name;
            active_task_id_ = tid;
            store_.save(task);
        }

        auto worker = get_or_create_worker(tid);
        wait_idle(tid);
        worker->cancel_flag.store(false);
        worker->running.store(true);

        std::string step_key = turn_key.empty()
                                   ? ("selturn:" + tid + ":" + fnv1a_hex(draft.draft_id + "|" + instruction))
                                   : turn_key;

        SelectionTurnCtx sel_ctx;
        sel_ctx.enabled = true;
        sel_ctx.draft = draft;
        sel_ctx.turn_id = turn_id;
        sel_ctx.snap_dir = snap_dir;
        sel_ctx.repo_host_dir = repo_host_dir;

        {
            std::lock_guard<std::mutex> wlk(worker->mu);
            worker->thread = std::thread([this, worker, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                          resume_tid, step_key, model, sel_ctx]() {
                execute_turn_bg(worker, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                resume_tid, step_key, model, sel_ctx);
            });
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["running"] = true;
        r["step_key"] = step_key;
        r["turn_id"] = turn_id;
        r["task"] = tasks_[tid].to_json();
        r["auth"] = auth.to_json();
        return r;
    }

    Json op_keep_candidate(const Json& req) {
        std::string project = resolve_preview_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_active_preview", "未找到预览项目");
        std::string expected = req.get_string("expected_candidate");

        Json cur_json;
        if (!load_app_current(project, cur_json)) {
            return error_resp("state_missing", "无法读取应用版本状态");
        }
        std::string live_active = cur_json.get_string("active");
        std::string live_cand = cur_json.get_string("candidate");
        if (live_active != "candidate" || live_cand.empty()) {
            return error_resp("no_candidate", "当前没有正在试用的候选版本");
        }
        if (!expected.empty() && live_cand != expected) {
            return error_resp("stale_version", "候选版本已过期（预期 " + expected + "，当前 " + live_cand + "），请刷新后确认。");
        }

        std::string out;
        int64_t ms = 0;
        int rc = run_ohapp({"keep", project}, out, ms);
        if (rc != 0) {
            return error_resp("keep_failed", "保留候选版本失败: " + out);
        }

        Json next_cur, next_scene;
        (void)load_app_current(project, next_cur);
        (void)load_app_scene(project, next_scene);
        ProjectInfo proj;
        bool has_proj = find_project_info(project, proj);

        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", find_task_for_project_locked(project));
        Json r = Json::object();
        r["ok"] = true;
        r["kept_release"] = next_cur.get_string("stable", live_cand);
        r["elapsed_ms"] = ms;
        r["current"] = next_cur;
        r["scene"] = next_scene;
        if (!tid.empty() && tasks_.count(tid)) {
            TaskState& task = tasks_[tid];
            task.active_handoff.trial_status = "kept";
            task.active_handoff.kept_release = next_cur.get_string("stable", live_cand);
            task.active_handoff.updated_at = epoch_ms();
            task.handoff_history.push_back(task.active_handoff);
            task.add_message("progress", "已保留候选版本为稳定版: " + task.active_handoff.kept_release,
                             "计时状态与工作区编辑已保留。");
            if (has_proj) refresh_git_evidence(task, proj);
            store_.save(task);
            r["task"] = task.to_json();
        }
        return r;
    }

    Json op_rollback_candidate(const Json& req) {
        std::string project = resolve_preview_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_active_preview", "未找到预览项目");
        std::string expected = req.get_string("expected_candidate");

        Json cur_json;
        if (!load_app_current(project, cur_json)) {
            return error_resp("state_missing", "无法读取应用版本状态");
        }
        std::string live_cand = cur_json.get_string("candidate");
        if (!expected.empty() && !live_cand.empty() && live_cand != expected) {
            return error_resp("stale_version", "候选版本已变化（预期 " + expected + "，当前 " + live_cand + "），请刷新后再撤回。");
        }

        std::string out;
        int64_t ms = 0;
        int rc = run_ohapp({"rollback", project}, out, ms);
        if (rc != 0) {
            return error_resp("rollback_failed", "撤回候选版本失败: " + out);
        }

        ProjectInfo proj;
        bool has_proj = find_project_info(project, proj);
        std::vector<std::string> restored_files;
        std::vector<std::string> preserved_manual_files;

        Json next_cur, next_scene;
        (void)load_app_current(project, next_cur);
        (void)load_app_scene(project, next_scene);

        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", find_task_for_project_locked(project));
        if (!tid.empty() && tasks_.count(tid)) {
            TaskState& task = tasks_[tid];
            if (has_proj && !task.active_handoff.snapshot_dir.empty()) {
                WorkspaceSnapshot::rollback_turn_safely(repo_host_dir_for(proj),
                                                        task.active_handoff.snapshot_dir,
                                                        restored_files,
                                                        preserved_manual_files);
            }
            task.active_handoff.trial_status = "rolled_back";
            task.active_handoff.updated_at = epoch_ms();
            task.handoff_history.push_back(task.active_handoff);
            std::string msg = "已撤回候选版本并恢复稳定版 " + next_cur.get_string("stable") +
                              "，原有未提交编辑与计时状态未丢。";
            if (!restored_files.empty()) {
                msg += " 本轮 AI 修改已还原 (" + std::to_string(restored_files.size()) + " 个文件)。";
            }
            if (!preserved_manual_files.empty()) {
                msg += " 检测到人工新编辑已保留 (" + std::to_string(preserved_manual_files.size()) + " 个文件)。";
            }
            task.add_message("progress", "已撤回本次候选修改", msg);
            if (has_proj) refresh_git_evidence(task, proj);
            store_.save(task);
        }

        Json r = Json::object();
        r["ok"] = true;
        r["stable_release"] = next_cur.get_string("stable");
        r["elapsed_ms"] = ms;
        r["current"] = next_cur;
        r["scene"] = next_scene;
        Json rf = Json::array();
        for (const auto& f : restored_files) rf.push_back(f);
        r["restored_files"] = std::move(rf);
        Json pm = Json::array();
        for (const auto& f : preserved_manual_files) pm.push_back(f);
        r["preserved_manual_files"] = std::move(pm);
        if (!tid.empty() && tasks_.count(tid)) r["task"] = tasks_[tid].to_json();
        return r;
    }

    Json op_recover_preview(const Json& req) {
        std::string project = resolve_preview_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_active_preview", "未找到预览项目");
        bool abort_trial = req.get_bool("abort_trial", true);

        std::string rec_out;
        int64_t ms1 = 0;
        int rc = run_ohapp({"recover", project}, rec_out, ms1);
        if (rc != 0) {
            return error_resp("recover_failed", "恢复预览状态失败: " + rec_out);
        }

        Json cur_json;
        (void)load_app_current(project, cur_json);
        bool rolled_back_trial = false;
        if (abort_trial && cur_json.get_string("active") == "candidate") {
            std::string rb_out;
            int64_t ms2 = 0;
            if (run_ohapp({"rollback", project}, rb_out, ms2) == 0) {
                rolled_back_trial = true;
                (void)load_app_current(project, cur_json);
            }
        }

        Json scene_json;
        (void)load_app_scene(project, scene_json);

        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", find_task_for_project_locked(project));
        if (!tid.empty() && tasks_.count(tid)) {
            TaskState& task = tasks_[tid];
            if (task.active_handoff.trial_status == "running" ||
                task.active_handoff.trial_status == "building_candidate" ||
                (rolled_back_trial && task.active_handoff.trial_status == "candidate_ready")) {
                task.active_handoff.trial_status = "interrupted";
                task.active_handoff.error_message =
                    "试用中断已恢复至稳定版 " + cur_json.get_string("stable") + "，不会自动重放修改。";
                task.active_handoff.updated_at = epoch_ms();
                task.add_message("progress", "试用中断已恢复稳定版", task.active_handoff.error_message);
                store_.save(task);
            }
        }

        Json r = Json::object();
        r["ok"] = true;
        r["recovery"] = trim(rec_out);
        r["aborted_uncommitted_trial"] = rolled_back_trial;
        r["replayed_modifications"] = false;
        r["current"] = cur_json;
        r["scene"] = scene_json;
        if (!tid.empty() && tasks_.count(tid)) r["task"] = tasks_[tid].to_json();
        return r;
    }

    Json op_select_project(const Json& req) {
        std::string project = req.get_string("project");
        if (project.empty()) return error_resp("missing_project", "请提供项目名称");
        ProjectInfo proj;
        if (!find_project(project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + project);
        }
        std::string rt_dir = cfg_.dev_root + "/runtime";
        ensure_dir_recursive(rt_dir, 0755);
        atomic_write_file(rt_dir + "/active-project", project + "\n", 0644);

        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        auto net = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec);
        std::lock_guard<std::mutex> lk(mu_);
        TaskState& task = ensure_task_for_project_locked(proj, auth);
        refresh_git_evidence(task, proj);
        active_task_id_ = task.task_id;
        store_.save(task);

        Json r = Json::object();
        r["ok"] = true;
        r["active_project"] = project;
        r["task"] = task.to_json();
        r["auth"] = auth.to_json();
        r["network"] = net.to_json();
        return r;
    }

    Json op_refresh_git(const Json& req) {
        std::string tid;
        ProjectInfo proj;
        {
            std::lock_guard<std::mutex> lk(mu_);
            tid = req.get_string("task_id", active_task_id_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            if (!find_project(it->second.project, proj)) {
                return error_resp("project_not_found", "未找到项目: " + it->second.project);
            }
            refresh_git_evidence(it->second, proj);
            store_.save(it->second);
            Json r = Json::object();
            r["ok"] = true;
            r["task"] = it->second.to_json();
            r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
            return r;
        }
    }

    Json op_run_local_test(const Json& req) {
        if (any_task_running()) {
            return error_resp("busy", "当前任务正在执行中，请等待完成或先点击停止");
        }
        std::string tid;
        std::string cmd;
        ProjectInfo proj;
        std::string repo_subdir;
        std::string policy_dir;
        std::string audit_path;
        {
            std::lock_guard<std::mutex> lk(mu_);
            tid = req.get_string("task_id", active_task_id_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            if (!find_project(it->second.project, proj)) {
                return error_resp("project_not_found", "未找到项目: " + it->second.project);
            }
            cmd = trim(req.get_string("command", it->second.evidence.test_command));
            if (cmd.empty()) cmd = proj.default_test_cmd;
            if (cmd.empty()) return error_resp("empty_command", "未配置可执行的本地编译或测试命令");
            auto dec = SharedPolicyEvaluator::evaluate_command(it->second.policy, cmd);
            if (dec.effect != PolicyEffect::Allow) {
                return error_resp("policy_blocked", dec.reason);
            }
            repo_subdir = it->second.repo_name;
            policy_dir = store_.policy_dir(tid);
            audit_path = store_.audit_path(tid);
        }

        std::string out;
        int64_t ms = 0;
        int rc = run_in_project(proj.name, proj.workspace_host_path, repo_subdir,
                                policy_dir, audit_path, tid,
                                {"/bin/sh", "-c", cmd}, out, ms, true);

        std::lock_guard<std::mutex> lk(mu_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        task.evidence.final_exit_code = rc;
        task.evidence.final_output = out;
        task.evidence.commands_run += 1;
        task.evidence.elapsed_ms += ms;
        refresh_git_evidence(task, proj);
        ingest_audit_file(task);
        task.add_message("command",
                         "本机离线执行: " + cmd + " (退出码 " + std::to_string(rc) + ")",
                         out.empty() ? "(执行成功，无输出)" : out,
                         rc == 0 ? "" : out,
                         rc);
        store_.save(task);

        Json r = Json::object();
        r["ok"] = (rc == 0);
        r["exit_code"] = rc;
        r["elapsed_ms"] = ms;
        r["output"] = Redactor::redact(out);
        r["task"] = task.to_json();
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
        return r;
    }

    Json op_app_action(const Json& req) {
        if (any_task_running()) {
            return error_resp("busy", "当前任务正在执行中，请等待完成或先点击停止");
        }
        std::string action = req.get_string("action");
        if (action != "build" && action != "try" && action != "keep" &&
            action != "rollback" && action != "start" && action != "recover") {
            return error_resp("invalid_action", "不支持的应用操作: " + action);
        }
        std::string project = req.get_string("project");
        if (project.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            if (!active_task_id_.empty() && tasks_.count(active_task_id_)) {
                project = tasks_[active_task_id_].project;
            }
        }
        if (project.empty()) project = resolve_preview_project("");
        if (project.empty()) return error_resp("missing_project", "未找到可用项目");

        std::string out;
        int64_t ms = 0;
        int rc = run_ohapp({action, project}, out, ms);
        Json cur_json, scene_json;
        (void)load_app_current(project, cur_json);
        (void)load_app_scene(project, scene_json);

        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", find_task_for_project_locked(project));
        if (!tid.empty() && tasks_.count(tid)) {
            TaskState& task = tasks_[tid];
            ProjectInfo proj;
            if (find_project(project, proj)) refresh_git_evidence(task, proj);
            task.add_message(rc == 0 ? "progress" : "error",
                             "应用操作 ohapp " + action + " (退出码 " + std::to_string(rc) + ")",
                             trim(out),
                             rc == 0 ? "" : trim(out),
                             rc);
            store_.save(task);
        }

        Json r = Json::object();
        r["ok"] = (rc == 0);
        r["action"] = action;
        r["project"] = project;
        r["exit_code"] = rc;
        r["elapsed_ms"] = ms;
        r["output"] = Redactor::redact(trim(out));
        r["current"] = cur_json;
        r["scene"] = scene_json;
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
        if (!tid.empty() && tasks_.count(tid)) r["task"] = tasks_[tid].to_json();
        return r;
    }

    Json op_get_device_health() {
        Json r = Json::object();
        r["ok"] = true;
        r["network"] = NetworkProbe::probe(cfg_.dev_root, cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["autonomous_mode"] = is_file(cfg_.dev_root + "/runtime/autonomous.mode");
        std::string bs_path = cfg_.state_dir + "/boot-state.json";
        std::ifstream in(bs_path);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            Json bs;
            if (Json::parse(ss.str(), bs)) r["boot_state"] = bs;
        }
        return r;
    }

    // ---- Cross-App System Capture & Voice Entry ----

    bool system_entry_enabled() const {
        return !is_file(cfg_.state_dir + "/system-entry.disabled");
    }

    bool voice_enabled() const {
        return !is_file(cfg_.state_dir + "/voice.disabled");
    }

    std::string resolve_whisper_model() const {
        if (!cfg_.whisper_model.empty() && ::access(cfg_.whisper_model.c_str(), R_OK) == 0) {
            return cfg_.whisper_model;
        }
        std::string tiny = cfg_.dev_root + "/runtime/speech/models/ggml-tiny.bin";
        if (::access(tiny.c_str(), R_OK) == 0) return tiny;
        std::string base = cfg_.dev_root + "/runtime/speech/models/ggml-base.bin";
        if (::access(base.c_str(), R_OK) == 0) return base;
        return cfg_.whisper_model;
    }

    int run_host_cmd_capture(const std::vector<std::string>& cmd_argv, std::string& out) const {
        int pipefd[2];
        if (::pipe(pipefd) != 0) return -1;
        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            return -1;
        }
        if (pid == 0) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            std::vector<char*> cargv;
            for (const auto& s : cmd_argv) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            _exit(127);
        }
        ::close(pipefd[1]);
        out.clear();
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            if (out.size() < 262144) out.append(buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }

    void append_system_capture_audit(const std::string& event,
                                     const WindowContext& ctx,
                                     const std::string& status,
                                     const std::string& detail) const {
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["event"] = event;
        a["bundle_name"] = ctx.bundle_name;
        a["ability_name"] = ctx.ability_name;
        a["window_id"] = ctx.window_id;
        a["trigger_source"] = ctx.trigger_source;
        a["status"] = status;
        a["detail"] = Redactor::redact(detail);
        std::string path = cfg_.state_dir + "/system_capture_audit.jsonl";
        int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) {
            std::string line = a.dump() + "\n";
            (void)::write(fd, line.data(), line.size());
            ::close(fd);
        }
    }

    WindowContext probe_live_foreground_window(const std::string& trigger_source) const {
        WindowContext ctx;
        ctx.trigger_source = trigger_source;
        if (cfg_.direct_exec) return ctx;

        std::string wms_out;
        if (run_host_cmd_capture({"hidumper", "-s", "WindowManagerService", "-a", "-a"}, wms_out) == 0) {
            SystemCaptureEngine::parse_wms_dump(wms_out, ctx);
        }
        std::string aa_out;
        if (run_host_cmd_capture({"aa", "dump", "-a"}, aa_out) == 0) {
            SystemCaptureEngine::parse_aa_dump(aa_out, ctx);
        }
        if (!ctx.window_id.empty()) {
            std::string wdetail;
            if (run_host_cmd_capture({"hidumper", "-s", "WindowManagerService", "-a", "-w " + ctx.window_id}, wdetail) == 0) {
                SystemCaptureEngine::parse_wms_dump(wdetail, ctx);
            }
        }
        // On OpenHarmony, /proc/<pid>/cmdline of the focused window process is the authoritative bundleName.
        if (ctx.window_pid > 0 && ctx.bundle_name.empty()) {
            std::ifstream proc_in("/proc/" + std::to_string(ctx.window_pid) + "/cmdline", std::ios::binary);
            if (proc_in) {
                std::string cmd;
                std::getline(proc_in, cmd, '\0');
                if (cmd.find('.') != std::string::npos &&
                    cmd != "com.sunfmin.capture" && cmd != "com.ohos.sceneboard") {
                    ctx.bundle_name = cmd;
                }
            }
        }
        if (!ctx.bundle_name.empty()) {
            std::string bm_out;
            if (run_host_cmd_capture({"bm", "dump", "-n", ctx.bundle_name}, bm_out) == 0) {
                ctx.app_version = SystemCaptureEngine::parse_bm_version(bm_out);
            }
        }
        if (ctx.app_name.empty()) {
            if (ctx.bundle_name == "com.sunfmin.preview") ctx.app_name = "Focus Timer (样例预览)";
            else if (ctx.bundle_name == "com.sunfmin.memo") ctx.app_name = "随手记 (MemoBoard)";
            else if (ctx.bundle_name == "com.sunfmin.ghostty") ctx.app_name = "Ghostty 终端";
            else if (ctx.bundle_name == "com.sunfmin.agent") ctx.app_name = "项目代理对话";
            else if (ctx.bundle_name == "com.ohos.calculator") ctx.app_name = "计算器";
            else if (ctx.bundle_name == "com.ohos.settings") ctx.app_name = "设置";
            else ctx.app_name = ctx.bundle_name;
        }
        ctx.is_terminal = ctx.is_terminal || SystemCaptureEngine::is_terminal_bundle(ctx.bundle_name);
        return ctx;
    }

    ProjectRoutingResult compute_routing(const WindowContext& ctx) const {
        auto projects = scan_projects();
        std::vector<ProjectBindingCandidate> all_cands;
        std::map<std::string, std::vector<std::string>> proj_bundles;

        for (const auto& p : projects) {
            if (p.name == "ask-only") continue;
            ProjectBindingCandidate c;
            c.project = p.name;
            c.project_identity = p.identity.identity_id;
            c.repo_path = "/workspace/" + (p.repo_subdir == "." ? p.name : p.repo_subdir);
            c.branch = p.branch;
            all_cands.push_back(c);

            std::vector<std::string> bundles;
            Json scene_j;
            if (load_app_scene(p.name, scene_j)) {
                std::string sb = scene_j.get_string("bundle", "com.sunfmin.preview");
                if (!sb.empty()) bundles.push_back(sb);
            }
            std::string repo_dir = repo_host_dir_for(p);
            std::string app_j5 = SystemCaptureEngine::extract_bundle_from_app_json5(repo_dir + "/AppScope/app.json5");
            if (!app_j5.empty()) bundles.push_back(app_j5);
            for (const auto& b : SystemCaptureEngine::extract_bundles_from_ohdev_app(repo_dir + "/.ohdev/app.json")) {
                bundles.push_back(b);
            }
            if (!bundles.empty()) {
                proj_bundles[p.name] = std::move(bundles);
            }
        }
        std::string active_preview = resolve_preview_project("");
        return SystemCaptureEngine::route_project(ctx, all_cands, proj_bundles, active_preview);
    }

    bool ensure_ask_only_project(ProjectInfo& out) const {
        std::string base = cfg_.dev_root + "/projects/ask-only";
        std::string ws = base + "/workspace";
        std::string home = base + "/home";
        if (!ensure_dir_recursive(base, 0755)) return false;
        if (!ensure_dir_recursive(ws, 0700) || !ensure_dir_recursive(home, 0700)) return false;
        ::chmod(ws.c_str(), 0700);
        ::chmod(home.c_str(), 0700);
        const int uid = 59990;
        const int gid = 59990;
        if (::geteuid() == 0) {
            (void)::chown(ws.c_str(), static_cast<uid_t>(uid), static_cast<gid_t>(gid));
            (void)::chown(home.c_str(), static_cast<uid_t>(uid), static_cast<gid_t>(gid));
        }
        std::ostringstream meta;
        meta << "name=ask-only\nuid=" << uid << "\ngid=" << gid << "\n";
        if (!atomic_write_file(base + "/meta", meta.str(), 0644)) return false;
        return find_project_info("ask-only", out);
    }

    std::string resolve_capture_app_path(const std::string& p) const {
        static const std::string kSandboxPrefix = "/data/storage/el2/base/haps/entry/files";
        if (!cfg_.capture_files_dir.empty() && p.rfind(kSandboxPrefix, 0) == 0) {
            return cfg_.capture_files_dir + p.substr(kSandboxPrefix.size());
        }
        return p;
    }

    void cleanup_capture_session_files(SystemCaptureSession& sess, bool delete_crop) const {
        if (!sess.snapshot_path.empty()) {
            ::unlink(sess.snapshot_path.c_str());
            sess.full_snapshot_deleted = true;
            sess.snapshot_path.clear();
        }
        if (delete_crop && !sess.cropped_image_path.empty()) {
            ::unlink(sess.cropped_image_path.c_str());
            sess.cropped_image_path.clear();
        }
    }

    Json op_get_system_capture_status(const Json&) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string model = resolve_whisper_model();
        bool speech_ready = !cfg_.whisper_bin.empty() && ::access(cfg_.whisper_bin.c_str(), X_OK) == 0 &&
                            !model.empty() && ::access(model.c_str(), R_OK) == 0;
        Json r = Json::object();
        r["ok"] = true;
        r["system_entry_enabled"] = system_entry_enabled();
        r["voice_enabled"] = voice_enabled();
        r["handoff_enabled"] = handoff_enabled();
        r["speech_ready"] = speech_ready;
        r["speech_engine"] = speech_ready ? "whisper.cpp" : "none";
        r["speech_model"] = model;
        r["cancelled_system_captures"] = cancelled_system_captures_;
        r["running"] = any_task_running();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        if (!latest_capture_session_id_.empty() && capture_sessions_.count(latest_capture_session_id_)) {
            r["active_session"] = capture_sessions_[latest_capture_session_id_].to_json();
        }
        return r;
    }

    Json op_set_system_entry_enabled(const Json& req) {
        bool enabled = req.get_bool("enabled", true);
        bool also_voice = req.get_bool("set_voice", false);
        bool voice_val = req.get_bool("voice_enabled", enabled);
        std::string flag = cfg_.state_dir + "/system-entry.disabled";
        if (enabled) {
            ::unlink(flag.c_str());
        } else {
            ensure_dir_recursive(cfg_.state_dir, 0755);
            atomic_write_file(flag, "disabled\n", 0644);
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& kv : capture_sessions_) {
                cleanup_capture_session_files(kv.second, true);
                if (kv.second.state == "selecting" || kv.second.state == "ready") {
                    kv.second.state = "cancelled";
                }
            }
        }
        if (also_voice) {
            std::string vflag = cfg_.state_dir + "/voice.disabled";
            if (voice_val) ::unlink(vflag.c_str());
            else atomic_write_file(vflag, "disabled\n", 0644);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["system_entry_enabled"] = system_entry_enabled();
        r["voice_enabled"] = voice_enabled();
        r["handoff_enabled"] = handoff_enabled();
        r["message"] = enabled
                           ? "已启用全局系统圈选与语音入口。"
                           : "已关闭全局系统圈选入口；应用内圈选与独立文本项目对话仍保持可用。";
        return r;
    }

    Json op_set_voice_enabled(const Json& req) {
        bool enabled = req.get_bool("enabled", true);
        std::string vflag = cfg_.state_dir + "/voice.disabled";
        if (enabled) {
            ::unlink(vflag.c_str());
        } else {
            ensure_dir_recursive(cfg_.state_dir, 0755);
            atomic_write_file(vflag, "disabled\n", 0644);
            voice_cancel_flag_.store(true);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["voice_enabled"] = voice_enabled();
        r["message"] = enabled ? "已启用设备端中文语音转写。" : "已关闭语音录音与转写授权，仍可直接输入文字。";
        return r;
    }

    Json op_record_recent_action(const Json& req) {
        std::string bundle = req.get_string("bundle_name");
        std::string desc = trim(req.get_string("description"));
        if (bundle.empty() || desc.empty()) {
            return error_resp("invalid_action", "缺少应用包名或操作描述");
        }
        if (SystemCaptureEngine::is_terminal_bundle(bundle) ||
            SystemCaptureEngine::is_sensitive_bundle_or_window(bundle, desc)) {
            Json r = Json::object();
            r["ok"] = true;
            r["recorded"] = false;
            r["reason"] = "终端与敏感窗口操作不记入最近操作缓冲";
            return r;
        }
        std::lock_guard<std::mutex> lk(mu_);
        auto& vec = recent_actions_[bundle];
        RecentActionEntry e;
        e.id = "act-" + std::to_string(epoch_ms() % 10000000);
        e.bundle_name = bundle;
        e.description = Redactor::redact(desc);
        e.timestamp_ms = epoch_ms();
        vec.push_back(std::move(e));
        if (vec.size() > 6) vec.erase(vec.begin());
        Json r = Json::object();
        r["ok"] = true;
        r["recorded"] = true;
        r["count"] = static_cast<int64_t>(vec.size());
        return r;
    }

    Json op_start_system_capture(const Json& req) {
        std::string trigger = req.get_string("source", "shortcut");
        WindowContext ctx;
        if (const Json* wj = req.get("window"); wj && wj->is_object()) {
            ctx = WindowContext::from_json(*wj);
            if (ctx.trigger_source.empty()) ctx.trigger_source = trigger;
        } else {
            ctx = probe_live_foreground_window(trigger);
        }
        if (ctx.display_w > 0 && ctx.display_h > 0 && ctx.orientation.empty()) {
            ctx.orientation = (ctx.display_w > ctx.display_h) ? "landscape" : "portrait";
        }
        ctx.is_terminal = ctx.is_terminal || SystemCaptureEngine::is_terminal_bundle(ctx.bundle_name);

        PrivacyDecision pd = SystemCaptureEngine::evaluate_privacy(ctx, system_entry_enabled());
        std::string sid = "cap-" + fnv1a_hex(ctx.bundle_name + "|" + std::to_string(epoch_ms())).substr(0, 12);

        SystemCaptureSession sess;
        sess.session_id = sid;
        sess.source = ctx;
        sess.privacy = pd;
        sess.input_modality = trigger;
        sess.terminal_history_excluded = ctx.is_terminal;
        sess.created_at = epoch_ms();

        if (!pd.allowed) {
            sess.state = "blocked";
            sess.full_snapshot_deleted = true;
            append_system_capture_audit("start_capture", ctx, pd.error_code, pd.reason_zh);
            std::lock_guard<std::mutex> lk(mu_);
            capture_sessions_[sid] = sess;
            latest_capture_session_id_ = sid;
            Json r = Json::object();
            r["ok"] = false;
            r["model_invoked"] = false;
            r["error_code"] = pd.error_code;
            r["error"] = pd.reason_zh;
            r["session"] = sess.to_json();
            return r;
        }

        // Capture a local-only temporary frame (never uploaded; deleted immediately after crop/cancel).
        std::string snap_path = req.get_string("snapshot_path");
        Json layout_tree;
        if (const Json* lj = req.get("layout_tree"); lj && lj->is_object() && !ctx.is_terminal) {
            layout_tree = *lj;
        }

        if (snap_path.empty() && !cfg_.direct_exec) {
            // Write snapshot into Capture app's private staging subdir if available (readable by Capture UI),
            // otherwise state_dir/capture-tmp.
            std::string stage_dir = cfg_.state_dir + "/capture-tmp";
            struct stat cap_st {};
            if (!cfg_.capture_files_dir.empty() && ::stat(cfg_.capture_files_dir.c_str(), &cap_st) == 0 &&
                S_ISDIR(cap_st.st_mode)) {
                stage_dir = cfg_.capture_files_dir + "/capture-tmp";
            }
            ensure_dir_recursive(stage_dir, 0700);
            if (!cfg_.capture_files_dir.empty() && ::stat(cfg_.capture_files_dir.c_str(), &cap_st) == 0) {
                (void)::chown(stage_dir.c_str(), cap_st.st_uid, cap_st.st_gid);
            }
            std::string tmp_snap = "/data/local/tmp/" + sid + "-full.jpeg";
            std::string raw_snap = stage_dir + "/" + sid + "-full.jpeg";
            std::string snap_out;
            int rc = run_host_cmd_capture({"snapshot_display", "-f", tmp_snap}, snap_out);
            bool copied = (rc == 0 && is_file(tmp_snap) &&
                           WorkspaceSnapshot::copy_file_raw(tmp_snap, raw_snap, 0600));
            ::unlink(tmp_snap.c_str());
            if (!copied || !is_file(raw_snap)) {
                sess.state = "blocked";
                sess.privacy.allowed = false;
                sess.privacy.error_code = "capture_permission_denied";
                sess.privacy.reason_zh = "系统截屏服务拒绝或不可用，未捕获画面，不绕过系统限制。";
                sess.full_snapshot_deleted = true;
                append_system_capture_audit("start_capture", ctx, "capture_permission_denied", snap_out);
                std::lock_guard<std::mutex> lk(mu_);
                capture_sessions_[sid] = sess;
                latest_capture_session_id_ = sid;
                Json r = Json::object();
                r["ok"] = false;
                r["model_invoked"] = false;
                r["error_code"] = sess.privacy.error_code;
                r["error"] = sess.privacy.reason_zh;
                r["session"] = sess.to_json();
                return r;
            }
            if (!cfg_.capture_files_dir.empty() && ::stat(cfg_.capture_files_dir.c_str(), &cap_st) == 0) {
                (void)::chown(raw_snap.c_str(), cap_st.st_uid, cap_st.st_gid);
                (void)::chmod(raw_snap.c_str(), 0600);
            }
            snap_path = raw_snap;

            // Dump layout tree ONLY for non-terminal allowed windows (strictly filtered to crop rect later!).
            if (!ctx.is_terminal) {
                std::string lpath = stage_dir + "/" + sid + "-layout.json";
                std::string lout;
                if (run_host_cmd_capture({"uitest", "dumpLayout", "-p", lpath}, lout) == 0) {
                    (void)read_json_file(lpath, layout_tree);
                }
                ::unlink(lpath.c_str());
                // Infer display size from root layout bounds if WMS did not report it.
                if ((ctx.display_w <= 0 || ctx.display_h <= 0) && layout_tree.is_object()) {
                    if (const Json* attrs = layout_tree.get("attributes")) {
                        RectI rb;
                        if (SystemCaptureEngine::parse_bounds_str(attrs->get_string("bounds"), rb)) {
                            ctx.display_w = rb.w;
                            ctx.display_h = rb.h;
                            ctx.orientation = (ctx.display_w > ctx.display_h) ? "landscape" : "portrait";
                            sess.source = ctx;
                        }
                    }
                }
            }
        }

        sess.snapshot_path = snap_path;
        sess.routing = compute_routing(ctx);

        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!ctx.is_terminal && recent_actions_.count(ctx.bundle_name)) {
                sess.available_recent_actions = recent_actions_[ctx.bundle_name];
            }
            if (capture_sessions_.size() > 16) {
                auto oldest = capture_sessions_.begin();
                cleanup_capture_session_files(oldest->second, true);
                capture_layouts_.erase(oldest->first);
                capture_sessions_.erase(oldest);
            }
            capture_sessions_[sid] = sess;
            if (layout_tree.is_object()) capture_layouts_[sid] = std::move(layout_tree);
            latest_capture_session_id_ = sid;
        }
        append_system_capture_audit("start_capture", ctx, "selecting", "local temporary capture prepared");

        Json r = Json::object();
        r["ok"] = true;
        r["model_invoked"] = false;
        r["session"] = sess.to_json();
        return r;
    }

    Json op_get_system_capture_session(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string sid = req.get_string("session_id", latest_capture_session_id_);
        Json r = Json::object();
        r["ok"] = true;
        r["system_entry_enabled"] = system_entry_enabled();
        r["voice_enabled"] = voice_enabled();
        std::string model = resolve_whisper_model();
        r["speech_ready"] = !cfg_.whisper_bin.empty() && ::access(cfg_.whisper_bin.c_str(), X_OK) == 0 &&
                            !model.empty() && ::access(model.c_str(), R_OK) == 0;
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        std::string stid_chk = (!sid.empty() && capture_sessions_.count(sid))
                                   ? capture_sessions_[sid].submitted_task_id
                                   : "";
        r["running"] = !stid_chk.empty() ? is_task_running(stid_chk) : any_task_running();
        if (!sid.empty() && capture_sessions_.count(sid)) {
            r["session"] = capture_sessions_[sid].to_json();
            const std::string& stid = capture_sessions_[sid].submitted_task_id;
            if (!stid.empty() && tasks_.count(stid)) {
                r["task"] = tasks_[stid].to_json();
            }
        }
        return r;
    }

    Json op_prepare_system_capture_crop(const Json& req) {
        if (!system_entry_enabled()) {
            return error_resp("system_entry_disabled", "全局系统圈选入口已停用");
        }
        std::string sid = req.get_string("session_id", latest_capture_session_id_);
        SystemCaptureSession sess;
        Json layout_tree;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = capture_sessions_.find(sid);
            if (it == capture_sessions_.end()) {
                return error_resp("session_not_found", "未找到系统圈选会话，请重新触发圈选");
            }
            sess = it->second;
            if (sess.state == "blocked") {
                return error_resp(sess.privacy.error_code, sess.privacy.reason_zh);
            }
            if (capture_layouts_.count(sid)) layout_tree = capture_layouts_[sid];
        }
        if (const Json* lj = req.get("layout_tree"); lj && lj->is_object() && !sess.source.is_terminal) {
            layout_tree = *lj;
        }

        int vp_w = static_cast<int>(req.get_int("viewport_w", sess.source.display_w));
        int vp_h = static_cast<int>(req.get_int("viewport_h", sess.source.display_h));
        int screen_w = static_cast<int>(req.get_int("screen_w", sess.source.display_w > 0 ? sess.source.display_w : vp_w));
        int screen_h = static_cast<int>(req.get_int("screen_h", sess.source.display_h > 0 ? sess.source.display_h : vp_h));
        RectI raw_rect{
            static_cast<int>(req.get_int("x", 0)),
            static_cast<int>(req.get_int("y", 0)),
            static_cast<int>(req.get_int("w", 0)),
            static_cast<int>(req.get_int("h", 0)),
        };

        RectI screen_crop;
        std::string err_code, err_msg;
        if (!SystemCaptureEngine::map_and_validate_crop(raw_rect, vp_w, vp_h, screen_w, screen_h,
                                                        screen_crop, err_code, err_msg)) {
            return error_resp(err_code, err_msg);
        }

        sess.source.display_w = screen_w;
        sess.source.display_h = screen_h;
        sess.source.orientation = (screen_w > screen_h) ? "landscape" : "portrait";
        sess.viewport_w = vp_w;
        sess.viewport_h = vp_h;
        sess.viewport_rect = SelectionHandoff::normalize_rect(raw_rect);
        sess.screen_crop_rect = screen_crop;
        sess.input_modality = req.get_string("input_modality", sess.input_modality);

        // Record cropped image path (generated by ArkUI ImageKit or provided by offline test).
        std::string crop_path = resolve_capture_app_path(req.get_string("cropped_image_path"));
        int cw = static_cast<int>(req.get_int("crop_width", screen_crop.w));
        int ch = static_cast<int>(req.get_int("crop_height", screen_crop.h));
        if (!crop_path.empty() && is_file(crop_path)) {
            int pw = 0, ph = 0;
            if (SystemCaptureEngine::read_png_dimensions(crop_path, pw, ph)) {
                cw = pw;
                ch = ph;
            }
            sess.cropped_image_path = crop_path;
        }
        sess.crop_width = cw;
        sess.crop_height = ch;

        // Immediately delete the temporary full-screen snapshot now that crop is bounded!
        if (!sess.snapshot_path.empty()) {
            ::unlink(sess.snapshot_path.c_str());
            sess.snapshot_path.clear();
        }
        sess.full_snapshot_deleted = true;

        // Strictly filter layout nodes to ONLY inside `screen_crop` (and NEVER for terminal windows!).
        sess.region_nodes.clear();
        if (!sess.source.is_terminal && layout_tree.is_object()) {
            SystemCaptureEngine::extract_region_nodes(layout_tree, screen_crop, false, sess.region_nodes);
        }

        // Refresh project routing & preview control matching (if preview app).
        sess.routing = compute_routing(sess.source);
        sess.has_control_match = false;
        sess.source_snippet.clear();
        if (sess.source.bundle_name == "com.sunfmin.preview" &&
            sess.routing.status == "matched" && !sess.routing.recommended_project.empty()) {
            std::string p = sess.routing.recommended_project;
            Json scene_j, ctrl_j;
            if (load_app_scene(p, scene_j)) {
                sess.base_release = scene_j.get_string("active_release");
                sess.base_stable = scene_j.get_string("stable_release");
                if (sess.source.app_version.empty()) sess.source.app_version = sess.base_release;
            }
            if (load_app_controls(p, ctrl_j)) {
                RectI mapped;
                ControlMatch cm;
                std::vector<std::string> ov;
                if (SelectionHandoff::resolve_selection_against_controls(
                        screen_crop, screen_w, screen_h, ctrl_j, mapped, cm, ov)) {
                    sess.has_control_match = true;
                    sess.matched_control = cm;
                    ProjectInfo pi;
                    if (find_project_info(p, pi) && !cm.source_file.empty()) {
                        sess.source_snippet = SelectionHandoff::extract_safe_source_snippet(
                            repo_host_dir_for(pi), cm.source_file, cm.source_line, 8);
                    }
                }
            }
        }

        if (sess.routing.status == "matched") {
            sess.selected_mode = "project";
            sess.selected_project = sess.routing.recommended_project;
        } else if (sess.routing.status == "unmapped") {
            sess.selected_mode = "ask_only";
            sess.selected_project.clear();
        } else {
            // Ambiguous: require explicit disambiguation before sending!
            sess.selected_mode.clear();
            sess.selected_project.clear();
        }

        std::ostringstream sum;
        sum << (sess.source.orientation == "landscape" ? "横屏" : "竖屏")
            << " (" << screen_w << "×" << screen_h << ") · 裁剪 "
            << screen_crop.w << "×" << screen_crop.h << " @(" << screen_crop.x << "," << screen_crop.y << ")";
        if (sess.has_control_match) {
            sum << " · 控件 " << sess.matched_control.id << "「" << sess.matched_control.label << "」";
        } else if (!sess.region_nodes.empty()) {
            sum << " · 选区内文本 " << sess.region_nodes.size() << " 项";
        }
        if (sess.terminal_history_excluded) {
            sum << " · 已排除终端历史";
        }
        sess.evidence_summary_zh = sum.str();
        sess.state = "ready";

        {
            std::lock_guard<std::mutex> lk(mu_);
            capture_sessions_[sid] = sess;
            capture_layouts_.erase(sid);  // Never retain full-screen layout after region extraction!
            latest_capture_session_id_ = sid;
        }

        Json r = Json::object();
        r["ok"] = true;
        r["model_invoked"] = false;
        r["session"] = sess.to_json();
        return r;
    }

    Json op_transcribe_voice(const Json& req) {
        std::string wav_path = resolve_capture_app_path(req.get_string("wav_path"));
        bool permission_granted = req.get_bool("permission_granted", true);
        std::string sid = req.get_string("session_id", latest_capture_session_id_);

        auto remove_wav = [&]() {
            if (!wav_path.empty()) ::unlink(wav_path.c_str());
        };

        if (!voice_enabled()) {
            remove_wav();
            VoiceTranscriptionResult vr;
            vr.error_code = "voice_disabled";
            vr.error = "语音录音与转写已关闭，请直接输入中文文字替代。";
            vr.audio_deleted = !wav_path.empty();
            return vr.to_json();
        }
        if (!permission_granted) {
            remove_wav();
            VoiceTranscriptionResult vr;
            vr.error_code = "permission_denied";
            vr.error = "录音权限未授予或已被撤销（需同时满足宿主启用麦克风与应用录音权限），可直接输入中文文字。";
            vr.audio_deleted = !wav_path.empty();
            return vr.to_json();
        }
        if (wav_path.empty()) {
            VoiceTranscriptionResult vr;
            vr.error_code = "asr_failed";
            vr.error = "缺少录音数据，请按住重试或直接输入文字。";
            return vr.to_json();
        }

        voice_cancel_flag_.store(false);
        std::string model = resolve_whisper_model();
        auto vr = VoiceAsr::transcribe_wav_file(
            wav_path, cfg_.whisper_bin, model, /*delete_after=*/true, &voice_cancel_flag_, 30000);
        if (vr.ok && !sid.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            if (capture_sessions_.count(sid)) {
                capture_sessions_[sid].voice_transcript = vr.transcript;
                if (capture_sessions_[sid].instruction.empty()) {
                    capture_sessions_[sid].instruction = vr.transcript;
                }
            }
        }
        Json resp = vr.to_json();
        resp["model_invoked"] = false;
        return resp;
    }

    Json op_cancel_voice(const Json& req) {
        voice_cancel_flag_.store(true);
        std::string wav_path = resolve_capture_app_path(req.get_string("wav_path"));
        bool deleted = false;
        if (!wav_path.empty()) {
            deleted = (::unlink(wav_path.c_str()) == 0);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["cancelled"] = true;
        r["audio_deleted"] = deleted;
        r["model_invoked"] = false;
        return r;
    }

    Json op_cancel_system_capture(const Json& req) {
        std::string sid = req.get_string("session_id", latest_capture_session_id_);
        voice_cancel_flag_.store(true);
        WindowContext ret_ctx;
        bool removed = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = capture_sessions_.find(sid);
            if (it != capture_sessions_.end()) {
                ret_ctx = it->second.source;
                cleanup_capture_session_files(it->second, true);
                it->second.state = "cancelled";
                removed = true;
            }
            capture_layouts_.erase(sid);
            cancelled_system_captures_ += 1;
        }
        Json r = Json::object();
        r["ok"] = true;
        r["removed"] = removed;
        r["model_invoked"] = false;
        r["cancelled_system_captures"] = cancelled_system_captures_;
        r["return_context"] = ret_ctx.to_json();
        return r;
    }

    Json op_submit_system_capture(const Json& req) {
        if (!system_entry_enabled()) {
            return error_resp("system_entry_disabled", "全局系统圈选入口已停用，未外发任何内容。");
        }
        std::string sid = req.get_string("session_id", latest_capture_session_id_);
        std::string instruction = trim(req.get_string("instruction"));
        std::string target_mode = req.get_string("mode");            // project | ask_only
        std::string target_project = req.get_string("target_project");
        std::string turn_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        bool include_recent = req.get_bool("include_recent_actions", false);

        if (instruction.empty()) {
            return error_resp("empty_instruction", "请先说话转写或输入中文问题描述");
        }

        SystemCaptureSession sess;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = capture_sessions_.find(sid);
            if (it == capture_sessions_.end()) {
                return error_resp("session_not_found", "选区会话已取消或不存在，请重新圈选");
            }
            sess = it->second;
        }
        if (sess.state == "blocked") {
            return error_resp(sess.privacy.error_code, sess.privacy.reason_zh);
        }
        if (sess.state == "submitted" && !turn_key.empty() && !sess.submitted_task_id.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            auto tit = tasks_.find(sess.submitted_task_id);
            if (tit != tasks_.end() && tit->second.has_completed_side_effect(turn_key)) {
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["task_id"] = tit->first;
                r["task"] = tit->second.to_json();
                r["session"] = sess.to_json();
                r["return_context"] = sess.source.to_json();
                return r;
            }
        }
        if (sess.state != "ready" && sess.state != "submitted") {
            return error_resp("selection_not_ready", "请先完成局部区域裁剪与确认后再发送");
        }

        // Enforce explicit disambiguation when routing is ambiguous!
        if (target_mode.empty()) {
            if (sess.routing.status == "ambiguous") {
                return error_resp("ambiguous_project",
                                  "检测到多个候选项目，请先明确选择收件项目或选择「只提问」后再发送。");
            }
            target_mode = sess.selected_mode;
            if (target_project.empty()) target_project = sess.selected_project;
        }
        if (target_mode == "project" && target_project.empty()) {
            return error_resp("ambiguous_project", "请明确指定要交接的本地项目，或改用「只提问」。");
        }
        if (target_mode != "project" && target_mode != "ask_only") {
            return error_resp("invalid_mode", "无效的交接模式: " + target_mode);
        }

        // Attach recent actions ONLY if explicitly confirmed by the user (and NEVER for terminal windows!).
        sess.confirmed_recent_actions.clear();
        if (include_recent && !sess.source.is_terminal) {
            if (const Json* arr = req.get("confirmed_recent_actions"); arr && arr->is_array()) {
                for (const auto& item : arr->as_array()) {
                    std::string s = trim(item.as_string());
                    if (!s.empty()) sess.confirmed_recent_actions.push_back(Redactor::redact(s));
                }
            } else {
                for (const auto& a : sess.available_recent_actions) {
                    sess.confirmed_recent_actions.push_back(a.description);
                }
            }
        }

        ProjectInfo proj;
        if (target_mode == "ask_only") {
            if (!ensure_ask_only_project(proj)) {
                return error_resp("ask_only_init_failed", "无法初始化只提问隔离工作区");
            }
        } else {
            if (!find_project_info(target_project, proj)) {
                return error_resp("project_not_found", "未找到目标项目工作区: " + target_project);
            }
        }

        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        std::string grounded_prompt = SystemCaptureEngine::build_system_capture_prompt(
            sess, target_mode, target_mode == "ask_only" ? "ask-only" : proj.name, instruction);

        std::string tid;
        std::string test_cmd;
        std::string repo_subdir;
        std::string evidence_img = sess.cropped_image_path;

        {
            std::lock_guard<std::mutex> lk(mu_);
            TaskState& task = ensure_task_for_project_locked(proj, auth);
            tid = task.task_id;
            if (target_mode == "ask_only") {
                task.title = "系统圈选只提问 · " + (sess.source.app_name.empty() ? sess.source.bundle_name : sess.source.app_name);
                // Strictly lock ask-only task to read-only (deny local_edit_exec, git_commit, external_write, system_modify).
                task.policy.rules["local_edit_exec"] = PolicyEffect::Deny;
                task.policy.rules["git_commit"] = PolicyEffect::Deny;
                task.policy.rules["external_write"] = PolicyEffect::Deny;
                task.policy.rules["sensitive_resource"] = PolicyEffect::Deny;
                task.policy.rules["system_modify"] = PolicyEffect::Deny;
                store_.save(task);
            }

            if (!turn_key.empty() && task.has_completed_side_effect(turn_key)) {
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["task_id"] = tid;
                r["task"] = task.to_json();
                r["session"] = sess.to_json();
                r["return_context"] = sess.source.to_json();
                return r;
            }

            if (!auth.configured) {
                task.status = "auth_required";
                task.last_error = auth.summary;
                task.add_message("error", "需要配置 Codex 授权", auth.summary,
                                 "Not logged in. Run `codex login` or configure API key.", 1);
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "auth_required";
                r["error"] = auth.summary;
                r["task_id"] = tid;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                r["return_context"] = sess.source.to_json();
                return r;
            }

            sess.instruction = instruction;
            sess.selected_mode = target_mode;
            sess.selected_project = (target_mode == "ask_only") ? "" : proj.name;
            sess.submitted_task_id = tid;
            sess.state = "submitted";
            capture_sessions_[sid] = sess;

            task.last_prompt = instruction;
            task.status = "running";
            task.last_error.clear();
            task.evidence.engine_version = auth.version;
            task.add_message("user",
                             (target_mode == "ask_only" ? "系统圈选只提问 · " : "系统圈选交接 · ") +
                                 (sess.source.app_name.empty() ? sess.source.bundle_name : sess.source.app_name),
                             instruction + "\n[" + sess.evidence_summary_zh + "]");
            test_cmd = (target_mode == "ask_only") ? "" : task.evidence.test_command;
            repo_subdir = task.repo_name;
            active_task_id_ = tid;
            store_.save(task);
        }

        append_system_capture_audit("submit_capture", sess.source, "submitted",
                                    "mode=" + target_mode + " target=" + (target_mode == "ask_only" ? "ask-only" : proj.name));

        auto worker = get_or_create_worker(tid);
        wait_idle(tid);
        worker->cancel_flag.store(false);
        worker->running.store(true);

        std::string step_key = turn_key.empty()
                                   ? ("syscap:" + tid + ":" + fnv1a_hex(sid + "|" + instruction))
                                   : turn_key;

        SelectionTurnCtx sel_ctx;
        sel_ctx.enabled = false;  // Do not auto-run ohapp try unless explicitly preview circle-to-fix.
        sel_ctx.evidence_image_path = evidence_img;

        {
            std::lock_guard<std::mutex> wlk(worker->mu);
            worker->thread = std::thread([this, worker, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                          step_key, model, sel_ctx]() {
                execute_turn_bg(worker, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                /*resume_tid=*/"", step_key, model, sel_ctx);
            });
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["running"] = true;
        r["step_key"] = step_key;
        r["task_id"] = tid;
        r["task"] = tasks_[tid].to_json();
        r["session"] = capture_sessions_[sid].to_json();
        r["return_context"] = sess.source.to_json();
        r["auth"] = auth.to_json();
        return r;
    }

    Json op_return_to_source_app(const Json& req) {
        std::string sid = req.get_string("session_id", latest_capture_session_id_);
        std::string bundle = req.get_string("bundle_name");
        std::string ability = req.get_string("ability_name");
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = capture_sessions_.find(sid);
            if (it != capture_sessions_.end()) {
                if (bundle.empty()) bundle = it->second.source.bundle_name;
                if (ability.empty()) ability = it->second.source.ability_name;
            }
        }
        if (ability.empty()) ability = "EntryAbility";
        if (bundle.empty() || bundle == "com.sunfmin.capture") {
            bundle = "com.sunfmin.desktop";
            ability = "EntryAbility";
        }
        bool launched = true;
        std::string out;
        if (!cfg_.direct_exec) {
            int rc = run_host_cmd_capture({"aa", "start", "-b", bundle, "-a", ability, "-u", "100"}, out);
            launched = (rc == 0);
        }
        Json r = Json::object();
        r["ok"] = launched;
        r["bundle_name"] = bundle;
        r["ability_name"] = ability;
        if (!launched) {
            r["error_code"] = "return_failed";
            r["error"] = "返回原应用失败: " + Redactor::redact(out);
        }
        return r;
    }

    // ---- Parallel Coordinator, Isolated Task Copies, Conflict Resolution & Evidence Handoff ----

    bool create_isolated_task_copy(const ProjectInfo& proj,
                                   const std::string& copy_id,
                                   const std::string& repo_subdir,
                                   std::string& copy_ws_out,
                                   std::string& err_out) const {
        std::string proj_root = cfg_.dev_root + "/projects/" + proj.name;
        std::string tasks_root = proj_root + "/tasks";
        std::string task_root = tasks_root + "/" + copy_id;
        std::string copy_ws = task_root + "/workspace";
        if (!ensure_dir_recursive(tasks_root, 0755) ||
            !ensure_dir_recursive(task_root, 0755) ||
            !ensure_dir_recursive(copy_ws, 0700)) {
            err_out = "无法创建独立工作副本目录: " + copy_ws;
            return false;
        }
        ::chmod(copy_ws.c_str(), 0700);
        if (!cfg_.direct_exec && proj.uid > 0) {
            (void)::chown(copy_ws.c_str(), static_cast<uid_t>(proj.uid), static_cast<gid_t>(proj.uid));
        }

        std::string target_repo_host =
            (repo_subdir.empty() || repo_subdir == ".") ? copy_ws : (copy_ws + "/" + repo_subdir);
        if (is_dir(target_repo_host + "/.git") || is_file(target_repo_host + "/.git")) {
            copy_ws_out = copy_ws;
            return true;
        }

        std::string out;
        int64_t ms = 0;
        int rc = 0;
        if (!cfg_.direct_exec) {
            std::string src_in = (repo_subdir.empty() || repo_subdir == ".")
                                     ? "/primary"
                                     : ("/primary/" + repo_subdir);
            std::string dst_in = (repo_subdir.empty() || repo_subdir == ".")
                                     ? "/workspace"
                                     : ("/workspace/" + repo_subdir);
            rc = run_in_project(proj.name, copy_ws, ".", "", "", copy_id,
                                {"git", "clone", "--no-hardlinks", "--quiet", src_in, dst_in},
                                out, ms, false, copy_id, true);
            if (rc != 0) {
                err_out = "克隆独立代码副本失败 (exit " + std::to_string(rc) + "): " + out;
                return false;
            }
            rc = run_in_project(proj.name, copy_ws, repo_subdir, "", "", copy_id,
                                {"git", "checkout", "-b", "agent/" + copy_id},
                                out, ms, false, copy_id, false);
            if (rc != 0) {
                err_out = "创建任务分支失败 (exit " + std::to_string(rc) + "): " + out;
                return false;
            }
        } else {
            std::string src_host = (repo_subdir.empty() || repo_subdir == ".")
                                       ? proj.workspace_host_path
                                       : (proj.workspace_host_path + "/" + repo_subdir);
            rc = run_in_project(proj.name, copy_ws, ".", "", "", copy_id,
                                {"git", "clone", "--no-hardlinks", "--quiet", src_host, target_repo_host},
                                out, ms, false, copy_id, false);
            if (rc != 0) {
                err_out = "克隆独立代码副本失败 (exit " + std::to_string(rc) + "): " + out;
                return false;
            }
            rc = run_in_project(proj.name, copy_ws, repo_subdir, "", "", copy_id,
                                {"git", "checkout", "-b", "agent/" + copy_id},
                                out, ms, false, copy_id, false);
            if (rc != 0) {
                err_out = "创建任务分支失败 (exit " + std::to_string(rc) + "): " + out;
                return false;
            }
        }

        copy_ws_out = copy_ws;
        return true;
    }

    static bool write_file_preserving_owner(const std::string& path,
                                            const std::string& content,
                                            int uid,
                                            bool set_owner) {
        size_t slash = path.rfind('/');
        if (slash != std::string::npos) {
            ensure_dir_recursive(path.substr(0, slash), 0755);
        }
        if (!atomic_write_file(path, content, 0644)) return false;
        if (set_owner && uid > 0) {
            (void)::chown(path.c_str(), static_cast<uid_t>(uid), static_cast<gid_t>(uid));
        }
        return true;
    }

    std::vector<std::string> primary_dirty_files(const ProjectInfo& proj,
                                                 const std::string& repo_subdir) const {
        std::string out;
        int64_t ms = 0;
        if (run_in_project(proj.name, proj.workspace_host_path, repo_subdir,
                           "", "", "", {"git", "status", "--short"}, out, ms, false) != 0) {
            return {};
        }
        return parse_git_status_files(out);
    }

    std::string git_file_diff(const ProjectInfo& proj,
                              const std::string& ws_host,
                              const std::string& repo_subdir,
                              const std::string& task_copy_id,
                              const std::string& rel_file) const {
        std::string out;
        int64_t ms = 0;
        if (run_in_project(proj.name, ws_host, repo_subdir, "", "", "",
                           {"git", "diff", "--", rel_file}, out, ms, false, task_copy_id) == 0 &&
            !trim(out).empty()) {
            return out;
        }
        std::string repo_dir = (repo_subdir.empty() || repo_subdir == ".")
                                   ? ws_host
                                   : (ws_host + "/" + repo_subdir);
        std::string content;
        if (read_file_content(repo_dir + "/" + rel_file, content)) {
            return UnifiedDiff::compute("/dev/null", "", "b/" + rel_file, content);
        }
        return "";
    }

    int detect_conflicts_locked(const std::string& project_filter = "") {
        auto projects = scan_projects();
        std::map<std::string, ProjectInfo> proj_map;
        for (const auto& p : projects) proj_map[p.name] = p;

        // Collect isolated tasks grouped by (project, repo_name).
        std::map<std::pair<std::string, std::string>, std::vector<std::string>> groups;
        for (auto& kv : tasks_) {
            TaskState& t = kv.second;
            if (!t.isolated_workspace) continue;
            if (!project_filter.empty() && t.project != project_filter) continue;
            auto pit = proj_map.find(t.project);
            if (pit == proj_map.end()) continue;
            refresh_git_evidence(t, pit->second);
            groups[{t.project, t.repo_name}].push_back(t.task_id);
        }

        int new_conflicts = 0;
        auto upsert_conflict = [&](const ProjectInfo& proj,
                                   const std::string& repo_name,
                                   const std::string& rel_file,
                                   const TaskState& ta,
                                   const std::string& b_id,
                                   const std::string& b_title,
                                   const std::string& b_branch,
                                   const std::string& diff_a,
                                   const std::string& diff_b,
                                   const std::string& compare_diff) {
            std::string cid = "cfl-" + fnv1a_hex(proj.identity.identity_id + "|" + repo_name + "|" +
                                                 rel_file + "|" + ta.task_id + "|" + b_id)
                                           .substr(0, 12);
            for (auto& existing : coordinator_.conflicts) {
                if (existing.conflict_id == cid) {
                    if (existing.compare_diff == compare_diff) {
                        return;  // Already tracked (whether unresolved or resolved for exact same content).
                    }
                    // Content changed after prior resolution -> re-open as unresolved!
                    existing.diff_a = diff_a;
                    existing.diff_b = diff_b;
                    existing.compare_diff = compare_diff;
                    existing.status = "unresolved";
                    existing.resolution_note.clear();
                    existing.created_at = epoch_ms();
                    ++new_conflicts;
                    return;
                }
            }
            FileConflictRecord rec;
            rec.conflict_id = cid;
            rec.project = proj.name;
            rec.project_identity = proj.identity.identity_id;
            rec.repo_name = repo_name;
            rec.file_path = rel_file;
            rec.task_a_id = ta.task_id;
            rec.task_a_title = ta.title;
            rec.task_a_branch = ta.task_branch.empty() ? ta.branch : ta.task_branch;
            rec.task_b_id = b_id;
            rec.task_b_title = b_title;
            rec.task_b_branch = b_branch;
            rec.diff_a = diff_a;
            rec.diff_b = diff_b;
            rec.compare_diff = compare_diff;
            rec.status = "unresolved";
            rec.created_at = epoch_ms();
            coordinator_.conflicts.push_back(std::move(rec));
            coordinator_.add_message(
                "conflict",
                "检测到同文件冲突 · " + rel_file,
                "项目 " + proj.name + " 的文件 " + rel_file + " 在「" + ta.title + "」与「" + b_title +
                    "」之间存在冲突改动，已阻止静默覆盖，请查看差异并选择保留方案。",
                ta.task_id);
            ++new_conflicts;
        };

        for (const auto& grp : groups) {
            const std::string& pname = grp.first.first;
            const std::string& rname = grp.first.second;
            const ProjectInfo& proj = proj_map[pname];
            const auto& tids = grp.second;

            // 1. Pairwise sibling-task same-file conflict detection.
            for (size_t i = 0; i < tids.size(); ++i) {
                for (size_t j = i + 1; j < tids.size(); ++j) {
                    const TaskState& ta = tasks_[tids[i]];
                    const TaskState& tb = tasks_[tids[j]];
                    std::set<std::string> set_a(ta.modified_files.begin(), ta.modified_files.end());
                    for (const auto& f : tb.modified_files) {
                        if (!set_a.count(f)) continue;
                        std::string ca, cb;
                        read_file_content(task_repo_host_dir(ta, proj) + "/" + f, ca);
                        read_file_content(task_repo_host_dir(tb, proj) + "/" + f, cb);
                        if (ca == cb) continue;
                        std::string cmp = UnifiedDiff::compute(
                            ta.task_id + ":" + f, ca, tb.task_id + ":" + f, cb);
                        std::string da = git_file_diff(proj, task_workspace_host_path(ta, proj),
                                                       rname, ta.task_copy_id, f);
                        std::string db = git_file_diff(proj, task_workspace_host_path(tb, proj),
                                                       rname, tb.task_copy_id, f);
                        upsert_conflict(proj, rname, f, ta, tb.task_id, tb.title,
                                        tb.task_branch.empty() ? tb.branch : tb.task_branch,
                                        da, db, cmp);
                    }
                }
            }

            // 2. Task vs Primary workspace uncommitted edits conflict detection.
            auto dirty_primary = primary_dirty_files(proj, rname);
            std::set<std::string> primary_set(dirty_primary.begin(), dirty_primary.end());
            std::string primary_repo = (rname.empty() || rname == ".")
                                           ? proj.workspace_host_path
                                           : (proj.workspace_host_path + "/" + rname);
            for (const auto& tid : tids) {
                const TaskState& ta = tasks_[tid];
                for (const auto& f : ta.modified_files) {
                    if (!primary_set.count(f)) continue;
                    std::string ca, cp;
                    read_file_content(task_repo_host_dir(ta, proj) + "/" + f, ca);
                    read_file_content(primary_repo + "/" + f, cp);
                    if (ca == cp) continue;
                    std::string cmp = UnifiedDiff::compute(
                        "primary:" + f, cp, ta.task_id + ":" + f, ca);
                    std::string da = git_file_diff(proj, task_workspace_host_path(ta, proj),
                                                   rname, ta.task_copy_id, f);
                    std::string dp = git_file_diff(proj, proj.workspace_host_path, rname, "", f);
                    upsert_conflict(proj, rname, f, ta, "primary_workspace",
                                    "原始工作区未提交改动", proj.branch, da, dp, cmp);
                }
            }
        }

        // Reflect unresolved conflicts onto affected tasks' waiting_reason / status.
        for (const auto& c : coordinator_.conflicts) {
            if (c.status != "unresolved") continue;
            auto mark_task = [&](const std::string& tid, const std::string& other_label) {
                auto it = tasks_.find(tid);
                if (it == tasks_.end()) return;
                TaskState& t = it->second;
                if (!is_task_running(tid) && t.status != "waiting_confirm" &&
                    t.status != "paused_power" && t.status != "paused_suspend" &&
                    t.status != "paused_manual") {
                    t.status = "waiting_conflict";
                    t.waiting_reason = "同文件冲突：" + c.file_path + " 与「" + other_label +
                                       "」存在差异，等待人工选择保留方案";
                }
                store_.save(t);
            };
            mark_task(c.task_a_id, c.task_b_title);
            if (c.task_b_id != "primary_workspace") mark_task(c.task_b_id, c.task_a_title);
        }
        coord_store_.save(coordinator_);
        return new_conflicts;
    }

    Json build_coordinator_task_card_locked(const TaskState& t,
                                            const std::map<std::string, int>& repo_task_counts) const {
        Json tj = Json::object();
        tj["task_id"] = t.task_id;
        tj["title"] = Redactor::redact(t.title);
        tj["goal"] = Redactor::redact(t.goal.empty() ? t.title : t.goal);
        tj["project"] = t.project;
        tj["project_identity"] = t.policy.project_identity;
        tj["repo_name"] = t.repo_name;
        tj["branch"] = t.branch;
        tj["task_branch"] = t.task_branch.empty() ? t.branch : t.task_branch;
        tj["isolated_workspace"] = t.isolated_workspace;
        tj["workspace_copy_dir"] = t.workspace_copy_dir;
        tj["workspace_path"] = t.evidence.workspace_path;
        tj["workspace_reconnected"] = t.workspace_reconnected;
        tj["terminal_id"] = t.terminal_id.empty() ? ("term-" + t.task_id) : t.terminal_id;
        tj["terminal_cwd"] = t.terminal_cwd.empty() ? t.evidence.workspace_path : t.terminal_cwd;
        tj["terminal_commands_count"] = static_cast<int>(t.terminal_history.size());
        tj["status"] = t.status;
        tj["running"] = is_task_running(t.task_id);
        tj["needs_human"] = t.needs_human_attention();
        tj["waiting_reason"] = Redactor::redact(t.compute_waiting_reason());
        tj["run_to_completion"] = t.run_to_completion;
        tj["draining_to_pause"] = t.draining_to_pause;
        tj["schedule_state"] = t.schedule_state;
        tj["active_phase"] = t.active_phase;
        tj["pause_reason_code"] = t.pause_reason_code;
        tj["pause_reason"] = Redactor::redact(t.pause_reason);
        tj["resume_hint"] = Redactor::redact(t.resume_hint);
        tj["queued_rounds_count"] = static_cast<int>(t.queued_rounds.size());
        tj["resumed_count"] = t.resumed_count;
        tj["resumed_by"] = t.resumed_by;
        tj["elapsed_ms"] = t.evidence.elapsed_ms;
        tj["baseline_exit_code"] = t.evidence.baseline_exit_code;
        tj["final_exit_code"] = t.evidence.final_exit_code;
        tj["commands_run"] = t.evidence.commands_run;
        tj["completed_steps_count"] = t.count_completed_steps();
        tj["pending_confirmations_count"] = t.count_pending_confirmations();
        tj["attached_evidence_count"] = static_cast<int>(t.attached_evidence.size());
        tj["decisions_count"] = static_cast<int>(t.decisions.size());
        tj["updated_at"] = t.updated_at;

        int peers = 0;
        auto rit = repo_task_counts.find(t.project + "|" + t.repo_name);
        if (rit != repo_task_counts.end()) peers = rit->second;
        tj["same_repo_peers"] = peers;
        tj["dispatch_kind"] = (peers >= 2) ? "same_repo" : "cross_repo";

        int cfl_count = 0;
        for (const auto& c : coordinator_.conflicts) {
            if (c.status == "unresolved" &&
                (c.task_a_id == t.task_id || c.task_b_id == t.task_id)) {
                ++cfl_count;
            }
        }
        int hf_pending = 0;
        for (const auto& h : coordinator_.handoffs) {
            if (h.status == "pending_approval" && h.target_task_id == t.task_id) ++hf_pending;
        }
        tj["unresolved_conflicts_count"] = cfl_count;
        tj["pending_handoffs_count"] = hf_pending;

        Json mf = Json::array();
        for (const auto& f : t.modified_files) mf.push_back(f);
        tj["modified_files"] = std::move(mf);

        // Real progress summary computed strictly from persisted/live task facts.
        std::ostringstream prog;
        if (is_task_running(t.task_id)) {
            if (t.draining_to_pause) {
                prog << "收尾当前编译与测试中（随后暂停下一轮） · 已完成 " << t.count_completed_steps() << " 步";
            } else {
                prog << "正在执行中 · 已完成 " << t.count_completed_steps() << " 步 · 命令 "
                     << t.evidence.commands_run << " 次";
            }
        } else if (t.status == "paused_power" || t.status == "paused_suspend" || t.status == "paused_manual") {
            prog << "已暂停（检查点保留） · 已完成 " << t.count_completed_steps() << " 步 · 待续 "
                 << t.queued_rounds.size() << " 轮";
        } else {
            prog << "已完成 " << t.count_completed_steps() << " 步";
            if (t.evidence.baseline_exit_code >= 0 || t.evidence.final_exit_code >= 0) {
                prog << " · 测试 " << t.evidence.baseline_exit_code << "->" << t.evidence.final_exit_code;
            }
            prog << " · 改动 " << t.modified_files.size() << " 文件";
        }
        if (!t.messages.empty()) {
            const auto& last_m = t.messages.back();
            std::string snippet = last_m.title;
            if (snippet.size() > 48) {
                size_t cut = 48;
                while (cut > 0 && (static_cast<unsigned char>(snippet[cut]) & 0xC0) == 0x80) --cut;
                snippet = snippet.substr(0, cut) + "…";
            }
            prog << " · 最新：" << snippet;
        }
        tj["real_progress_summary"] = Redactor::redact(prog.str());
        tj["recovery_brief"] = t.build_recovery_brief();
        return tj;
    }

    Json op_get_coordinator() {
        std::lock_guard<std::mutex> lk(mu_);
        expire_system_and_audit_locked();

        std::map<std::string, int> repo_task_counts;
        for (auto& kv : tasks_) {
            expire_and_audit_locked(kv.second);
            repo_task_counts[kv.second.project + "|" + kv.second.repo_name] += 1;
        }

        Json r = Json::object();
        r["ok"] = true;
        r["coordinator_enabled"] = coord_store_.is_enabled();
        r["active_task_id"] = active_task_id_;
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();

        int running_cnt = 0;
        int waiting_cnt = 0;
        int completed_cnt = 0;
        int failed_cnt = 0;
        int cancelled_cnt = 0;

        std::vector<const TaskState*> ordered;
        for (const auto& tid : coordinator_.dispatched_task_ids) {
            auto it = tasks_.find(tid);
            if (it != tasks_.end()) ordered.push_back(&it->second);
        }
        for (const auto& kv : tasks_) {
            bool seen = false;
            for (const auto* ptr : ordered) {
                if (ptr->task_id == kv.first) {
                    seen = true;
                    break;
                }
            }
            if (!seen) ordered.push_back(&kv.second);
        }

        Json task_cards = Json::array();
        Json waiting_cards = Json::array();
        for (const TaskState* tp : ordered) {
            const TaskState& t = *tp;
            if (is_task_running(t.task_id)) ++running_cnt;
            if (t.needs_human_attention()) ++waiting_cnt;
            if (t.status == "completed") ++completed_cnt;
            if (t.status == "failed") ++failed_cnt;
            if (t.status == "cancelled") ++cancelled_cnt;

            Json card = build_coordinator_task_card_locked(t, repo_task_counts);
            if (t.needs_human_attention()) waiting_cards.push_back(card);
            task_cards.push_back(std::move(card));
        }

        Json counts = Json::object();
        counts["total"] = static_cast<int>(ordered.size());
        counts["running"] = running_cnt;
        counts["waiting_human"] = waiting_cnt;
        counts["completed"] = completed_cnt;
        counts["failed"] = failed_cnt;
        counts["cancelled"] = cancelled_cnt;
        counts["unresolved_conflicts"] = coordinator_.count_unresolved_conflicts();
        counts["pending_handoffs"] = coordinator_.count_pending_handoffs();
        r["counts"] = std::move(counts);

        r["needs_human_tasks"] = std::move(waiting_cards);
        r["tasks"] = std::move(task_cards);

        Json msgs = Json::array();
        for (const auto& m : coordinator_.messages) msgs.push_back(m.to_json());
        r["messages"] = std::move(msgs);

        Json hfs = Json::array();
        for (const auto& h : coordinator_.handoffs) hfs.push_back(h.to_json());
        r["handoffs"] = std::move(hfs);

        Json cfs = Json::array();
        for (const auto& c : coordinator_.conflicts) cfs.push_back(c.to_json());
        r["conflicts"] = std::move(cfs);

        Json projs = Json::array();
        for (const auto& p : scan_projects()) {
            Json pj = Json::object();
            pj["name"] = p.name;
            pj["uid"] = p.uid;
            pj["repo_subdir"] = p.repo_subdir;
            pj["repo_name"] = p.identity.repo_name;
            pj["project_identity"] = p.identity.identity_id;
            pj["branch"] = p.branch;
            pj["head_commit"] = p.head_commit;
            pj["default_test_cmd"] = p.default_test_cmd;
            projs.push_back(std::move(pj));
        }
        r["projects"] = std::move(projs);
        r["system_changes"] = system_mgr_.to_json_array();
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_set_coordinator_enabled(const Json& req) {
        bool enabled = req.get_bool("enabled", true);
        coord_store_.set_enabled(enabled);
        std::lock_guard<std::mutex> lk(mu_);
        coordinator_.add_message(
            "system",
            enabled ? "总管分派已重新开启" : "已关闭总管分派（Undo）",
            enabled ? "总管工作台已恢复分派并行任务。"
                    : "已关闭总管分派；各任务独立工作副本与可恢复的单会话入口完整保留。");
        coord_store_.save(coordinator_);

        Json r = Json::object();
        r["ok"] = true;
        r["coordinator_enabled"] = coord_store_.is_enabled();
        r["preserved_tasks_count"] = static_cast<int>(tasks_.size());
        r["message"] = enabled ? "总管分派已开启。"
                               : "已关闭总管分派，保留各任务独立工作区与可恢复的单会话入口。";
        return r;
    }

    Json op_coordinator_dispatch(const Json& req) {
        if (!coord_store_.is_enabled()) {
            return error_resp("coordinator_disabled",
                              "总管分派已关闭；现有各任务工作区与单会话入口仍可直接进入和恢复。");
        }
        const Json* specs = req.get("tasks");
        if (!specs || !specs->is_array() || specs->as_array().empty()) {
            return error_resp("missing_tasks", "请提供至少一项要分派的任务");
        }

        std::string coord_prompt = trim(req.get_string("prompt"));
        auto projects = scan_projects();
        std::map<std::string, ProjectInfo> proj_map;
        for (const auto& p : projects) proj_map[p.name] = p;

        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        struct utsname u {};
        std::string arch = (::uname(&u) == 0) ? u.machine : "aarch64";

        struct LaunchItem {
            std::string task_id;
            std::string prompt;
            std::string model;
            std::string turn_key;
            bool auto_start = false;
            std::vector<QueuedRound> extra_rounds;
        };
        std::vector<LaunchItem> to_launch;
        std::vector<std::string> created_ids;
        std::map<std::string, int> proj_dispatch_counts;

        for (size_t idx = 0; idx < specs->as_array().size(); ++idx) {
            const Json& sp = specs->as_array()[idx];
            if (!sp.is_object()) continue;
            std::string project = sp.get_string("project");
            auto pit = proj_map.find(project);
            if (pit == proj_map.end()) {
                return error_resp("project_not_found", "未找到分派目标项目: " + project);
            }
            const ProjectInfo& found = pit->second;
            std::string repo_subdir = sp.get_string("repo_subdir", found.repo_subdir);
            if (repo_subdir.empty()) repo_subdir = ".";
            std::string test_cmd = sp.get_string("test_command", found.default_test_cmd);

            std::string raw_tid = sp.get_string("task_id");
            if (raw_tid.empty()) {
                raw_tid = project + "-" + std::to_string(idx + 1) + "-" +
                          std::to_string((epoch_ms() + static_cast<int64_t>(idx)) % 100000);
            }
            std::string tid = sanitize_task_copy_id(raw_tid);

            std::string copy_ws;
            std::string copy_err;
            if (!create_isolated_task_copy(found, tid, repo_subdir, copy_ws, copy_err)) {
                return error_resp("isolated_copy_failed", copy_err);
            }

            TaskState task;
            task.task_id = tid;
            task.title = sp.get_string("title", project + " 并行任务 #" + std::to_string(idx + 1));
            task.goal = sp.get_string("goal", sp.get_string("prompt", task.title));
            task.project = found.name;
            task.repo_name = repo_subdir;
            task.base_commit = found.head_commit;
            task.status = auth.configured ? "idle" : "auth_required";
            if (!auth.configured) {
                task.last_error = auth.summary;
                task.waiting_reason = auth.summary;
            }
            task.created_at = epoch_ms();
            task.updated_at = task.created_at;
            task.coordinator_managed = true;
            task.isolated_workspace = true;
            task.task_copy_id = tid;
            task.workspace_copy_dir = copy_ws;
            task.task_branch = "agent/" + tid;
            task.branch = task.task_branch;
            task.workspace_reconnected = true;
            task.terminal_id = "term-" + tid;
            task.run_to_completion = sp.get_bool("run_to_completion", false);

            std::string ws_root = cfg_.direct_exec ? copy_ws : "/workspace";
            task.evidence.test_command = test_cmd;
            task.evidence.device_uid = found.uid;
            task.evidence.device_arch = arch;
            task.evidence.workspace_path = (repo_subdir == ".") ? ws_root : (ws_root + "/" + repo_subdir);
            task.terminal_cwd = task.evidence.workspace_path;
            task.evidence.engine_name = engine_->engine_name();
            task.evidence.engine_version = auth.version;
            task.add_decision("由总管分派至独立代码副本 " + task.task_branch + "（保留原始未提交修改）");

            {
                std::lock_guard<std::mutex> lk(mu_);
                refresh_task_policy_locked(task, found);
                refresh_git_evidence(task, found);
                task.add_message("progress", "已创建独立工作副本与终端",
                                 "项目 " + found.name + " · 分支 " + task.task_branch +
                                     " · 终端 " + task.terminal_id + " · uid=" + std::to_string(found.uid) +
                                     "（原始工作区未提交修改不受影响）");
                store_.save(task);
                tasks_[tid] = task;
                coordinator_.track_task(tid);
                if (active_task_id_.empty()) active_task_id_ = tid;
            }

            created_ids.push_back(tid);
            proj_dispatch_counts[found.name] += 1;

            LaunchItem li;
            li.task_id = tid;
            li.prompt = sp.get_string("prompt");
            li.model = sp.get_string("model");
            li.turn_key = sp.get_string("idempotency_key");
            li.auto_start = sp.get_bool("auto_start", !li.prompt.empty());
            li.extra_rounds = parse_rounds_array(sp, tid);
            to_launch.push_back(std::move(li));
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!coord_prompt.empty()) {
                coordinator_.add_message("user", "总管分派指令", coord_prompt);
            }
            int same_repo_tasks = 0;
            int cross_repo_tasks = 0;
            for (const auto& kv : proj_dispatch_counts) {
                if (kv.second >= 2) same_repo_tasks += kv.second;
                else cross_repo_tasks += kv.second;
            }
            std::ostringstream sum;
            sum << "已派发 " << created_ids.size() << " 项独立 Agent 任务（同仓 " << same_repo_tasks
                << " 项、跨仓 " << cross_repo_tasks << " 项），每项均拥有独立代码副本、独立终端与会话，原工作区未提交修改已保护。";
            coordinator_.add_message("coordinator", "并行任务已分派", sum.str());
            coord_store_.save(coordinator_);
        }

        // Launch all auto_start tasks in parallel!
        Json launched = Json::array();
        for (const auto& li : to_launch) {
            if (li.auto_start && !li.prompt.empty()) {
                Json lr = start_turn_common(li.task_id, li.prompt, li.turn_key, false, li.model,
                                            false, false, false, li.extra_rounds);
                launched.push_back(std::move(lr));
            }
        }

        Json r = op_get_coordinator();
        Json ids = Json::array();
        for (const auto& id : created_ids) ids.push_back(id);
        r["dispatched_task_ids"] = std::move(ids);
        r["launch_results"] = std::move(launched);
        return r;
    }

    Json op_task_terminal_exec(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string cmd = trim(req.get_string("command"));
        if (cmd.empty()) return error_resp("empty_command", "请输入终端命令");

        ProjectInfo proj;
        std::string repo_subdir;
        std::string policy_dir_path;
        std::string audit_file_path;
        std::string task_ws_host;
        std::string task_copy_id;
        std::string term_cwd;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            if (!find_project(it->second.project, proj)) {
                return error_resp("project_not_found", "未找到项目: " + it->second.project);
            }
            expire_and_audit_locked(it->second);
            refresh_task_policy_locked(it->second, proj);
            repo_subdir = it->second.repo_name;
            policy_dir_path = store_.policy_dir(tid);
            audit_file_path = store_.audit_path(tid);
            task_ws_host = task_workspace_host_path(it->second, proj);
            task_copy_id = it->second.task_copy_id;
            term_cwd = it->second.terminal_cwd.empty() ? it->second.evidence.workspace_path : it->second.terminal_cwd;
        }

        std::string out;
        int64_t ms = 0;
        int rc = run_in_project(proj.name, task_ws_host, repo_subdir,
                                policy_dir_path, audit_file_path, tid,
                                {"/bin/sh", "-c", cmd}, out, ms, true, task_copy_id);

        std::lock_guard<std::mutex> lk(mu_);
        TaskState& task = tasks_[tid];
        bool blocked = (rc == 125 || rc == 126);
        task.add_terminal_entry(cmd, term_cwd, rc, out, ms, blocked);
        task.evidence.commands_run += 1;
        ingest_audit_file(task);
        refresh_git_evidence(task, proj);
        refresh_task_policy_locked(task, proj);
        if (rc == 125 && task.count_pending_confirmations() > 0) {
            task.status = "waiting_confirm";
            task.waiting_reason = task.compute_waiting_reason();
        }
        if (task.isolated_workspace) {
            detect_conflicts_locked(proj.name);
        }
        store_.save(task);

        Json r = Json::object();
        r["ok"] = true;
        r["terminal_id"] = task.terminal_id;
        r["exit_code"] = rc;
        r["blocked"] = (rc == 126);
        r["needs_confirmation"] = (rc == 125);
        r["output"] = Redactor::redact(out);
        r["elapsed_ms"] = ms;
        if (!task.terminal_history.empty()) {
            r["entry"] = task.terminal_history.back().to_json();
        }
        r["task"] = task.to_json();
        return r;
    }

    Json op_update_task_brief(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        std::string goal = trim(req.get_string("goal"));
        if (!goal.empty()) task.goal = goal;
        std::string dec = trim(req.get_string("add_decision"));
        if (!dec.empty()) task.add_decision(dec);
        if (const Json* rem = req.get("remaining_items")) {
            if (rem->is_array()) {
                task.remaining_items.clear();
                for (const auto& item : rem->as_array()) {
                    if (item.is_string() && !trim(item.as_string()).empty()) {
                        task.remaining_items.push_back(Redactor::redact(item.as_string()));
                    }
                }
            }
        }
        task.updated_at = epoch_ms();
        store_.save(task);
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = task.to_json();
        r["recovery_brief"] = task.build_recovery_brief();
        return r;
    }

    Json op_handoff_evidence(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string target_tid = req.get_string("target_task_id", active_task_id_);
        std::string source_tid = req.get_string("source_task_id");
        std::string source_project = req.get_string("source_project");

        auto tit = tasks_.find(target_tid);
        bool target_exists = (tit != tasks_.end());

        if (source_project.empty() && !source_tid.empty() && tasks_.count(source_tid)) {
            source_project = tasks_[source_tid].project;
        }
        ProjectInfo src_proj;
        bool src_exists = !source_project.empty() && find_project(source_project, src_proj);

        ProjectInfo dst_proj;
        bool dst_exists = target_exists && find_project(tit->second.project, dst_proj);
        if (target_exists && dst_exists) {
            refresh_task_policy_locked(tit->second, dst_proj);
        }

        EvidenceHandoffRecord rec;
        rec.handoff_id = "hf-" + fnv1a_hex(source_project + "|" + target_tid + "|" +
                                           std::to_string(epoch_ms()))
                                     .substr(0, 12);
        rec.source_project = source_project;
        rec.source_project_identity = src_exists ? src_proj.identity.identity_id : "";
        rec.source_task_id = source_tid;
        rec.target_project = target_exists ? tit->second.project : "";
        rec.target_project_identity = target_exists ? tit->second.policy.project_identity : "";
        rec.target_task_id = target_tid;
        rec.summary = Redactor::redact(req.get_string("summary"));
        rec.created_at = epoch_ms();

        // Only keep explicitly selected screenshots!
        if (const Json* arr = req.get("screenshots")) {
            for (const auto& item : arr->as_array()) {
                ScreenshotRef sr = ScreenshotRef::from_json(item);
                if (sr.selected && !sr.path.empty()) rec.screenshots.push_back(std::move(sr));
            }
        }
        if (const Json* arr = req.get("repro_steps")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !trim(item.as_string()).empty()) {
                    rec.repro_steps.push_back(Redactor::redact(item.as_string()));
                }
            }
        }
        if (const Json* ver = req.get("version")) {
            if (ver->is_object()) {
                rec.version_branch = ver->get_string("branch");
                rec.version_commit = ver->get_string("commit");
                rec.version_release = ver->get_string("release");
                rec.version_artifact_sha256 = ver->get_string("artifact_sha256");
            }
        }
        if (rec.version_branch.empty() && src_exists) rec.version_branch = src_proj.branch;
        if (rec.version_commit.empty() && src_exists) rec.version_commit = src_proj.head_commit;

        std::string src_proj_dir = src_exists ? (cfg_.dev_root + "/projects/" + src_proj.name) : "";
        PolicyConfig fallback_pol = PolicyConfig::default_for("unknown", "", "/workspace", "main");
        const PolicyConfig& target_pol = target_exists ? tit->second.policy : fallback_pol;

        bool valid = EvidenceHandoffValidator::validate(
            rec, src_proj_dir, target_pol, src_exists, target_exists);

        if (target_exists) {
            Json aud = Json::object();
            aud["timestamp_ms"] = epoch_ms();
            aud["project"] = tit->second.project;
            aud["project_identity"] = tit->second.policy.project_identity;
            aud["task_id"] = target_tid;
            aud["action_type"] = rec.cross_project ? "cross_project_handoff" : "task_handoff";
            aud["category"] = "read_only";
            aud["category_zh"] = "证据交接校验";
            aud["effect"] = (rec.status == "approved") ? "allow"
                          : (rec.status == "pending_approval" ? "ask" : "deny");
            aud["rule_source"] = rec.cross_project ? "cross_project_check" : "same_project_check";
            aud["scope"] = rec.scope_note;
            aud["reason"] = rec.reason;
            aud["command"] = "handoff:" + rec.source_project + "->" + rec.target_project + ":" + rec.handoff_id;
            record_audit_locked(&tit->second, tit->second.policy.project_identity, aud);
        }

        coordinator_.handoffs.push_back(rec);
        if (!valid) {
            coordinator_.add_message("handoff", "证据交接被拦截",
                                     rec.source_project + " -> " + target_tid + "：" + rec.reason,
                                     target_tid);
            coord_store_.save(coordinator_);
            if (target_exists) store_.save(tit->second);
            Json r = error_resp("handoff_denied", rec.reason);
            r["handoff"] = rec.to_json();
            return r;
        }

        if (rec.status == "pending_approval") {
            if (target_exists) {
                if (!is_task_running(target_tid) && tit->second.status != "waiting_confirm") {
                    tit->second.status = "waiting_handoff";
                }
                tit->second.waiting_reason =
                    "跨项目证据转交待审批：来源 " + rec.source_project + " -> " + rec.target_project +
                    "（来源与范围已校验，等待人工批准权限）";
                tit->second.add_message("policy", "跨项目证据转交待批准",
                                        rec.source_note + "\n" + rec.scope_note + "\n" + rec.permission_note);
                store_.save(tit->second);
            }
            coordinator_.add_message("handoff", "跨项目转交待人工批准",
                                     rec.source_project + " -> " + rec.target_project + " (" + target_tid +
                                         ")：已校验来源与范围，等待批准权限。",
                                     target_tid);
            coord_store_.save(coordinator_);
            Json r = Json::object();
            r["ok"] = true;
            r["requires_approval"] = true;
            r["handoff"] = rec.to_json();
            if (target_exists) r["task"] = tit->second.to_json();
            return r;
        }

        // Same-project validated handoff attaches immediately.
        if (target_exists) {
            tit->second.attached_evidence.push_back(rec);
            tit->second.add_decision("接收同项目证据交接 " + rec.handoff_id + "（" +
                                     std::to_string(rec.screenshots.size()) + " 张选中截图）");
            tit->second.add_message("progress", "已接收按任务交接证据",
                                    rec.scope_note + (rec.summary.empty() ? "" : ("\n" + rec.summary)));
            store_.save(tit->second);
        }
        coordinator_.add_message("handoff", "证据已投递至任务 · " + target_tid, rec.scope_note, target_tid);
        coord_store_.save(coordinator_);

        Json r = Json::object();
        r["ok"] = true;
        r["requires_approval"] = false;
        r["handoff"] = rec.to_json();
        if (target_exists) r["task"] = tit->second.to_json();
        return r;
    }

    Json op_resolve_handoff(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string hid = req.get_string("handoff_id");
        std::string action = req.get_string("action", "reject");  // approve | reject
        EvidenceHandoffRecord* target = nullptr;
        for (auto& h : coordinator_.handoffs) {
            if (h.handoff_id == hid) {
                target = &h;
                break;
            }
        }
        if (!target) return error_resp("handoff_not_found", "未找到证据转交记录: " + hid);
        if (target->status != "pending_approval") {
            return error_resp("handoff_closed", "该转交请求已处理（当前状态: " + target->status + "）");
        }
        auto tit = tasks_.find(target->target_task_id);
        if (tit == tasks_.end()) {
            target->status = "denied";
            target->reason = "目标任务已不存在";
            coord_store_.save(coordinator_);
            return error_resp("task_not_found", "目标任务不存在: " + target->target_task_id);
        }
        TaskState& task = tit->second;
        target->resolved_at = epoch_ms();
        if (action == "approve") {
            if (!target->source_ok || !target->scope_ok) {
                target->status = "denied";
                target->reason = "来源或范围校验未通过，禁止批准";
                coord_store_.save(coordinator_);
                return error_resp("handoff_denied", target->reason);
            }
            target->permission_ok = true;
            target->permission_note = "人工已批准跨项目转交权限";
            target->status = "approved";
            target->reason = "权限、来源与范围校验全部通过，已投递至目标任务";
            task.attached_evidence.push_back(*target);
            task.add_decision("批准跨项目证据转交 " + target->handoff_id + " (" +
                              target->source_project + " -> " + target->target_project + ")");
            task.add_message("progress", "已批准跨项目证据转交",
                             target->source_note + "\n" + target->scope_note);
            if (task.status == "waiting_handoff") {
                task.status = "idle";
                task.waiting_reason.clear();
            }
            coordinator_.add_message("handoff", "已批准跨项目转交 · " + target->handoff_id,
                                     target->source_project + " -> " + target->target_project +
                                         "，已将选中的截图、复现步骤与版本注入任务 " + task.task_id,
                                     task.task_id);
        } else {
            target->status = "rejected";
            target->reason = "人工已拒绝跨项目证据转交，未写入目标任务";
            task.add_decision("拒绝跨项目证据转交 " + target->handoff_id);
            task.add_message("policy", "已拒绝跨项目证据转交", target->reason);
            if (task.status == "waiting_handoff") {
                task.status = "idle";
                task.waiting_reason.clear();
            }
            coordinator_.add_message("handoff", "已拒绝跨项目转交 · " + target->handoff_id,
                                     target->reason, task.task_id);
        }

        Json aud = Json::object();
        aud["timestamp_ms"] = epoch_ms();
        aud["project"] = task.project;
        aud["project_identity"] = task.policy.project_identity;
        aud["task_id"] = task.task_id;
        aud["action_type"] = (action == "approve") ? "handoff_approve" : "handoff_reject";
        aud["category"] = "read_only";
        aud["category_zh"] = "跨项目证据转交";
        aud["effect"] = (action == "approve") ? "allow" : "deny";
        aud["rule_source"] = "cross_project_decision";
        aud["scope"] = target->scope_note;
        aud["reason"] = target->reason;
        aud["command"] = "resolve_handoff:" + target->handoff_id + ":" + action;
        record_audit_locked(&task, task.policy.project_identity, aud);

        store_.save(task);
        coord_store_.save(coordinator_);

        Json r = Json::object();
        r["ok"] = true;
        r["handoff"] = target->to_json();
        r["task"] = task.to_json();
        return r;
    }

    Json op_check_conflicts(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string proj_filter = req.get_string("project");
        int newly_found = detect_conflicts_locked(proj_filter);
        Json r = Json::object();
        r["ok"] = true;
        r["newly_found"] = newly_found;
        r["unresolved_count"] = coordinator_.count_unresolved_conflicts();
        Json arr = Json::array();
        for (const auto& c : coordinator_.conflicts) {
            if (proj_filter.empty() || c.project == proj_filter) arr.push_back(c.to_json());
        }
        r["conflicts"] = std::move(arr);
        return r;
    }

    Json op_integrate_task(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        if (!task.isolated_workspace) {
            return error_resp("not_isolated", "该任务直接使用主工作区，无需合并独立副本");
        }
        ProjectInfo proj;
        if (!find_project(task.project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + task.project);
        }
        refresh_git_evidence(task, proj);
        detect_conflicts_locked(proj.name);

        // Refuse to overwrite silently if ANY modified file has an unresolved conflict!
        Json blocking = Json::array();
        for (const auto& c : coordinator_.conflicts) {
            if (c.status == "unresolved" &&
                (c.task_a_id == tid || c.task_b_id == tid)) {
                blocking.push_back(c.to_json());
            }
        }
        if (!blocking.as_array().empty()) {
            task.status = "waiting_conflict";
            task.waiting_reason = "合并已阻止：存在 " + std::to_string(blocking.as_array().size()) +
                                  " 处同文件冲突，请先查看差异并选择保留方案";
            store_.save(task);
            Json r = error_resp("file_conflict",
                                "检测到同文件改动冲突，已拒绝静默覆盖，请查看差异并选择保留方案");
            r["conflicts"] = std::move(blocking);
            r["task"] = task.to_json();
            return r;
        }

        // Apply only non-conflicting modified files (skipping files resolved as keep_primary / kept_separate / other task).
        std::set<std::string> skip_files;
        for (const auto& c : coordinator_.conflicts) {
            if (c.project != proj.name) continue;
            if (c.status == "kept_separate" && (c.task_a_id == tid || c.task_b_id == tid)) {
                skip_files.insert(c.file_path);
            } else if (c.status == "resolved_b" && c.task_a_id == tid) {
                skip_files.insert(c.file_path);
            } else if (c.status == "resolved_a" && c.task_b_id == tid) {
                skip_files.insert(c.file_path);
            }
        }

        std::string src_repo = task_repo_host_dir(task, proj);
        std::string dst_repo = (task.repo_name.empty() || task.repo_name == ".")
                                   ? proj.workspace_host_path
                                   : (proj.workspace_host_path + "/" + task.repo_name);
        Json applied = Json::array();
        for (const auto& rel : task.modified_files) {
            if (skip_files.count(rel)) continue;
            std::string content;
            if (read_file_content(src_repo + "/" + rel, content)) {
                if (write_file_preserving_owner(dst_repo + "/" + rel, content, proj.uid, !cfg_.direct_exec)) {
                    applied.push_back(rel);
                }
            }
        }
        task.add_decision("已安全合并 " + std::to_string(applied.as_array().size()) +
                          " 个无冲突文件到主工作区（原始未提交修改完整保留）");
        task.add_message("progress", "已合并无冲突改动至主工作区",
                         "应用文件数：" + std::to_string(applied.as_array().size()) +
                             "，未覆盖任何其他未提交修改。");
        store_.save(task);
        coordinator_.add_message("coordinator", "已安全合并任务 · " + task.title,
                                 "将 " + std::to_string(applied.as_array().size()) +
                                     " 个文件应用至项目 " + proj.name + "，原始未提交修改保留。",
                                 tid);
        coord_store_.save(coordinator_);

        Json r = Json::object();
        r["ok"] = true;
        r["applied_files"] = std::move(applied);
        r["task"] = task.to_json();
        return r;
    }

    Json op_resolve_conflict(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string cid = req.get_string("conflict_id");
        std::string choice = req.get_string("choice");  // choose_task_a | choose_task_b | keep_primary | keep_separate

        FileConflictRecord* cfl = nullptr;
        for (auto& c : coordinator_.conflicts) {
            if (c.conflict_id == cid) {
                cfl = &c;
                break;
            }
        }
        if (!cfl) return error_resp("conflict_not_found", "未找到冲突记录: " + cid);

        ProjectInfo proj;
        if (!find_project(cfl->project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + cfl->project);
        }
        std::string primary_repo = (cfl->repo_name.empty() || cfl->repo_name == ".")
                                       ? proj.workspace_host_path
                                       : (proj.workspace_host_path + "/" + cfl->repo_name);
        std::string primary_file = primary_repo + "/" + cfl->file_path;

        auto backup_primary = [&]() -> std::string {
            std::string existing;
            if (!read_file_content(primary_file, existing)) return "";
            std::string bdir = coord_store_.backups_dir() + "/" + cfl->conflict_id;
            ensure_dir_recursive(bdir, 0755);
            std::string bpath = bdir + "/" + SharedPolicyEvaluator::basename_of(cfl->file_path) + ".bak";
            atomic_write_file(bpath, existing, 0644);
            return bpath;
        };

        if (choice == "choose_task_a") {
            auto ita = tasks_.find(cfl->task_a_id);
            if (ita == tasks_.end()) return error_resp("task_not_found", "未找到任务 A");
            std::string content_a;
            if (!read_file_content(task_repo_host_dir(ita->second, proj) + "/" + cfl->file_path, content_a)) {
                return error_resp("file_missing", "无法读取任务 A 的冲突文件");
            }
            cfl->backup_path = backup_primary();
            if (!write_file_preserving_owner(primary_file, content_a, proj.uid, !cfg_.direct_exec)) {
                return error_resp("write_failed", "写入主工作区冲突文件失败");
            }
            cfl->status = "resolved_a";
            cfl->resolution_note = "人工选择采用任务 A (" + cfl->task_a_id + ") 的改动，原文件已备份";
        } else if (choice == "choose_task_b" || choice == "keep_primary") {
            if (cfl->task_b_id == "primary_workspace" || choice == "keep_primary") {
                cfl->status = "resolved_b";
                cfl->resolution_note = "人工选择保留原始工作区未提交修改，未覆盖 " + cfl->file_path;
            } else {
                auto itb = tasks_.find(cfl->task_b_id);
                if (itb == tasks_.end()) return error_resp("task_not_found", "未找到任务 B");
                std::string content_b;
                if (!read_file_content(task_repo_host_dir(itb->second, proj) + "/" + cfl->file_path, content_b)) {
                    return error_resp("file_missing", "无法读取任务 B 的冲突文件");
                }
                cfl->backup_path = backup_primary();
                if (!write_file_preserving_owner(primary_file, content_b, proj.uid, !cfg_.direct_exec)) {
                    return error_resp("write_failed", "写入主工作区冲突文件失败");
                }
                cfl->status = "resolved_b";
                cfl->resolution_note = "人工选择采用任务 B (" + cfl->task_b_id + ") 的改动，原文件已备份";
            }
        } else if (choice == "keep_separate") {
            cfl->status = "kept_separate";
            cfl->resolution_note = "人工选择各自保留在独立任务副本分支中，不改动主工作区";
        } else {
            return error_resp("invalid_choice", "未知冲突选择: " + choice);
        }

        cfl->resolved_at = epoch_ms();

        auto clear_task_conflict_if_none = [&](const std::string& tid) {
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return;
            TaskState& t = it->second;
            t.add_decision("冲突裁决 (" + cfl->file_path + ")：" + cfl->resolution_note);
            t.add_message("progress", "同文件冲突已裁决 · " + cfl->file_path, cfl->resolution_note);
            bool still_conflicted = false;
            for (const auto& other : coordinator_.conflicts) {
                if (other.status == "unresolved" &&
                    (other.task_a_id == tid || other.task_b_id == tid)) {
                    still_conflicted = true;
                    break;
                }
            }
            if (!still_conflicted && t.status == "waiting_conflict") {
                t.status = (t.evidence.final_exit_code == 0) ? "completed" : "idle";
                t.waiting_reason = t.compute_waiting_reason();
            }
            store_.save(t);
        };
        clear_task_conflict_if_none(cfl->task_a_id);
        if (cfl->task_b_id != "primary_workspace") clear_task_conflict_if_none(cfl->task_b_id);

        coordinator_.add_message("conflict", "冲突已解决 · " + cfl->file_path, cfl->resolution_note,
                                 cfl->task_a_id);
        coord_store_.save(coordinator_);

        Json r = Json::object();
        r["ok"] = true;
        r["conflict"] = cfl->to_json();
        r["unresolved_count"] = coordinator_.count_unresolved_conflicts();
        return r;
    }

    Json op_recover_task(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        ProjectInfo proj;
        bool has_proj = find_project(task.project, proj);
        bool reconnected = false;
        if (has_proj) {
            std::string repo_dir = task_repo_host_dir(task, proj);
            reconnected = is_dir(repo_dir) && (is_dir(repo_dir + "/.git") || is_file(repo_dir + "/.git"));
            task.workspace_reconnected = reconnected;
            refresh_task_policy_locked(task, proj);
            if (reconnected) refresh_git_evidence(task, proj);
        }
        task.replayed_commands_on_recovery = 0;
        if (task.status == "disconnected" && reconnected) {
            task.add_decision("恢复并重连原工作区 " +
                              (task.workspace_copy_dir.empty() ? task.evidence.workspace_path : task.workspace_copy_dir) +
                              "（旧命令未重发）");
        }
        store_.save(task);

        Json r = Json::object();
        r["ok"] = true;
        r["workspace_reconnected"] = task.workspace_reconnected;
        r["replayed_commands"] = 0;
        r["auth_state_preserved"] = true;
        r["recovery_brief"] = task.build_recovery_brief();
        r["task"] = task.to_json();
        r["power"] = build_power_status_locked();
        return r;
    }

    // ---- On-device Dev Desktop (conversation-first, explicit tiling, real editor, persistent PTY, preview) ----

    static std::string read_file_text(const std::string& path) {
        std::string out;
        read_file_content(path, out);
        return out;
    }

    bool dev_desktop_enabled_locked() {
        if (desktop_store_.is_disabled_flag_present()) {
            desktop_.dev_desktop_enabled = false;
        } else {
            std::string flag = trim(read_file_text(desktop_store_.mode_flag_path()));
            if (flag == "dev") desktop_.dev_desktop_enabled = true;
            else if (flag == "classic") desktop_.dev_desktop_enabled = false;
        }
        return desktop_.dev_desktop_enabled;
    }

    Json build_preview_info_locked(const std::string& project) {
        Json j = Json::object();
        j["project"] = project;
        j["supported"] = false;
        j["running"] = false;
        j["pid"] = -1;
        j["socket_ready"] = false;
        j["active_role"] = "";
        j["active_release"] = "";
        j["stable_release"] = "";
        j["candidate_release"] = "";
        j["clock"] = "";
        j["timer_status"] = "";
        if (project.empty()) return j;

        std::string app_dir = cfg_.dev_root + "/projects/" + project + "/app";
        std::string state_text = read_file_text(app_dir + "/current.state");
        std::string pid_text = trim(read_file_text(app_dir + "/preview/app.pid"));
        std::string sock_path = app_dir + "/preview/rfb.sock";
        std::string timer_json = read_file_text(app_dir + "/state/state.json");

        std::string active_role, active_rel, stable_rel, cand_rel;
        std::istringstream iss(state_text);
        std::string line;
        while (std::getline(iss, line)) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = trim(line.substr(0, eq));
            std::string v = trim(line.substr(eq + 1));
            if (k == "active") active_role = v;
            else if (k == "active_release") active_rel = v;
            else if (k == "stable") stable_rel = v;
            else if (k == "candidate") cand_rel = v;
        }

        int pid = -1;
        bool running = false;
        if (!pid_text.empty()) {
            try {
                pid = std::stoi(pid_text);
            } catch (...) {
                pid = -1;
            }
            if (pid > 0 && ::kill(static_cast<pid_t>(pid), 0) == 0) {
                running = true;
            } else {
                pid = -1;
            }
        }
        struct stat st {};
        bool sock_ready = (::stat(sock_path.c_str(), &st) == 0);
        bool has_app_state = !state_text.empty() || !active_rel.empty() || !stable_rel.empty() || running;

        if (!timer_json.empty()) {
            Json tj;
            if (Json::parse(timer_json, tj) && tj.is_object()) {
                int64_t rem = tj.get_int("remaining_sec", -1);
                if (rem >= 0) {
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "%02lld:%02lld",
                                  static_cast<long long>(rem / 60),
                                  static_cast<long long>(rem % 60));
                    j["clock"] = std::string(buf);
                }
                j["timer_status"] = tj.get_bool("running", false) ? "running" : "paused";
            }
        }

        j["supported"] = has_app_state || (project == "focus-timer");
        j["running"] = running;
        j["pid"] = pid;
        j["socket_ready"] = sock_ready;
        j["active_role"] = active_role;
        j["active_release"] = active_rel;
        j["stable_release"] = stable_rel;
        j["candidate_release"] = cand_rel;
        return j;
    }

    Json build_desktop_response_locked(const std::string& focus_tid = "") {
        dev_desktop_enabled_locked();
        std::string kbd_source;
        bool kbd_connected = DesktopEnvironment::resolve_keyboard(desktop_, kbd_source);
        std::string tid = !focus_tid.empty() ? focus_tid
                        : (!desktop_.active_task_id.empty() ? desktop_.active_task_id : active_task_id_);
        std::string proj_name;
        if (!tid.empty()) {
            auto it = tasks_.find(tid);
            if (it != tasks_.end()) proj_name = it->second.project;
        }
        if (proj_name.empty()) proj_name = desktop_.preview_project;

        Json r = Json::object();
        r["ok"] = true;
        r["desktop"] = desktop_.to_json(boot_id_, cold_boot_pending_, kbd_connected, kbd_source);
        r["dev_desktop_enabled"] = desktop_.dev_desktop_enabled;
        r["cold_boot"] = cold_boot_pending_;
        r["entry_view_mode"] = cold_boot_pending_ ? "coordinator" : desktop_.last_view_mode;
        r["keyboard_connected"] = kbd_connected;
        r["keyboard_source"] = kbd_source;
        r["network_offline"] = desktop_.network_offline_override;

        auto sess = tid.empty() ? nullptr : pty_mgr_.get_session(tid);
        Json pty = Json::object();
        pty["task_id"] = tid;
        pty["alive"] = sess && sess->alive.load();
        pty["pid"] = (sess && sess->alive.load()) ? static_cast<int64_t>(sess->pid.load()) : -1;
        pty["last_exit_code"] = sess ? sess->last_exit_code : -1;
        r["active_pty"] = std::move(pty);
        r["preview"] = build_preview_info_locked(proj_name);
        desktop_update_mgr_.sync_flags_from_disk();
        r["desktop_self_update"] = desktop_update_mgr_.state().to_json();
        r["desktop_controls"] = DesktopSelfUpdateManager::controls_json();
        return r;
    }

    Json op_get_desktop_state(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        bool ack = req.get_bool("ack_cold_boot", false);
        std::string tid = req.get_string("task_id");
        Json r = build_desktop_response_locked(tid);
        if (ack && cold_boot_pending_) {
            desktop_.last_boot_id = boot_id_;
            desktop_.last_view_mode = "coordinator";
            desktop_.tiled_mode = false;
            desktop_.open_panes.clear();
            desktop_.focused_pane = "chat";
            cold_boot_pending_ = false;
            desktop_.updated_at = epoch_ms();
            desktop_store_.save(desktop_);
        }
        return r;
    }

    Json op_save_desktop_state(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        if (const Json* vm = req.get("last_view_mode")) {
            std::string s = vm->string_or("");
            if (s == "coordinator" || s == "task") desktop_.last_view_mode = s;
        }
        if (const Json* at = req.get("active_task_id")) {
            std::string s = at->string_or("");
            desktop_.active_task_id = s;
            if (!s.empty() && tasks_.count(s)) {
                active_task_id_ = s;
                desktop_.preview_project = tasks_[s].project;
            }
        }
        if (const Json* tm = req.get("tiled_mode")) {
            if (tm->is_bool()) desktop_.tiled_mode = tm->as_bool();
        }
        if (const Json* op = req.get("open_panes")) {
            if (op->is_array()) {
                std::vector<std::string> raw;
                for (const auto& item : op->as_array()) {
                    if (item.is_string()) raw.push_back(item.as_string());
                }
                desktop_.open_panes = DesktopState::sanitize_panes(raw);
                if (!desktop_.open_panes.empty()) desktop_.saved_panes = desktop_.open_panes;
            }
        }
        if (const Json* fp = req.get("focused_pane")) {
            std::string s = fp->string_or("chat");
            if (s == "chat" || DesktopState::is_valid_pane(s)) desktop_.focused_pane = s;
        }
        if (const Json* pp = req.get("preview_project")) {
            std::string s = pp->string_or("");
            if (!s.empty()) desktop_.preview_project = s;
        }
        if (const Json* ts = req.get("task_session")) {
            if (ts->is_object()) {
                TaskUiSession sess = TaskUiSession::from_json(*ts);
                if (!sess.task_id.empty()) {
                    sess.updated_at = epoch_ms();
                    desktop_.task_sessions[sess.task_id] = std::move(sess);
                }
            }
        }
        desktop_.last_boot_id = boot_id_;
        cold_boot_pending_ = false;
        desktop_.updated_at = epoch_ms();
        desktop_store_.save(desktop_);
        return build_desktop_response_locked(desktop_.active_task_id);
    }

    Json op_set_dev_desktop_mode(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        bool enabled = req.get_bool("enabled", true);
        desktop_.dev_desktop_enabled = enabled;
        desktop_.updated_at = epoch_ms();
        desktop_store_.save(desktop_);
        Json r = build_desktop_response_locked();
        r["message"] = enabled
            ? "已启用开发桌面模式（上滑与 Home 进入同一总管对话入口）"
            : "已退出开发桌面（Undo）：回到原有自适应 Home，所有任务与项目副本均完整保留";
        return r;
    }

    Json op_set_keyboard_state(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string st = req.get_string("state", "auto");
        if (st != "connected" && st != "disconnected" && st != "auto") {
            return error_resp("invalid_keyboard_state", "键盘状态仅支持 connected/disconnected/auto");
        }
        std::string prev_src;
        bool was_connected = DesktopEnvironment::resolve_keyboard(desktop_, prev_src);
        desktop_.keyboard_override = st;
        std::string next_src;
        bool now_connected = DesktopEnvironment::resolve_keyboard(desktop_, next_src);

        // Policy invariant:
        // - Plugging in keyboard NEVER auto-jumps or auto-tiles.
        // - Unplugging collapses visual tiling back to conversation-only home while saving saved_panes.
        if (was_connected && !now_connected) {
            desktop_.on_keyboard_detached();
        }
        desktop_.updated_at = epoch_ms();
        desktop_store_.save(desktop_);
        return build_desktop_response_locked();
    }

    Json op_set_network_offline(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        desktop_.network_offline_override = req.get_bool("offline", false);
        desktop_.updated_at = epoch_ms();
        desktop_store_.save(desktop_);
        return build_desktop_response_locked();
    }

    Json op_toggle_tiling(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string pane = req.get_string("pane");
        if (!pane.empty()) {
            if (!DesktopState::is_valid_pane(pane)) {
                return error_resp("invalid_pane", "未知平铺面板: " + pane);
            }
            bool focus_only = req.get_bool("focus_only", false);
            if (focus_only && desktop_.tiled_mode &&
                std::find(desktop_.open_panes.begin(), desktop_.open_panes.end(), pane) != desktop_.open_panes.end()) {
                desktop_.focused_pane = pane;
            } else {
                desktop_.toggle_pane(pane);
            }
        } else {
            std::vector<std::string> panes;
            if (const Json* arr = req.get("panes")) {
                for (const auto& item : arr->as_array()) {
                    if (item.is_string()) panes.push_back(item.as_string());
                }
            }
            bool next_enabled = req.get("enabled") ? req.get_bool("enabled", !desktop_.tiled_mode)
                                                   : !desktop_.tiled_mode;
            desktop_.set_tiling(next_enabled, panes);
        }
        desktop_.last_boot_id = boot_id_;
        cold_boot_pending_ = false;
        desktop_store_.save(desktop_);
        return build_desktop_response_locked();
    }

    Json op_task_list_files(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        ProjectInfo proj;
        if (!find_project(it->second.project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + it->second.project);
        }
        std::string repo_dir = task_repo_host_dir(it->second, proj);
        if (!is_dir(repo_dir)) {
            return error_resp("workspace_missing", "任务工作区不存在: " + repo_dir);
        }
        std::set<std::string> dirty;
        for (const auto& mf : it->second.modified_files) dirty.insert(mf);
        std::vector<WorkspaceFileEditor::FileItem> files;
        WorkspaceFileEditor::list_files_recursive(repo_dir, "", dirty, files);

        Json arr = Json::array();
        for (const auto& f : files) {
            Json fj = Json::object();
            fj["path"] = f.path;
            fj["size"] = f.size;
            fj["modified"] = f.modified;
            arr.push_back(std::move(fj));
        }
        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        r["project"] = it->second.project;
        r["files"] = std::move(arr);
        return r;
    }

    Json op_task_read_file(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string rel = trim(req.get_string("path"));
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        ProjectInfo proj;
        if (!find_project(it->second.project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + it->second.project);
        }
        refresh_task_policy_locked(it->second, proj);
        std::string repo_dir = task_repo_host_dir(it->second, proj);
        std::string full_path, err;
        if (!WorkspaceFileEditor::resolve_safe_target(repo_dir, rel, false, it->second.policy, full_path, err)) {
            return error_resp("policy_blocked", err);
        }
        std::string content;
        if (!WorkspaceFileEditor::read_file(full_path, content, err)) {
            return error_resp("read_failed", err);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        r["project"] = it->second.project;
        r["path"] = rel;
        r["content"] = content;
        r["size"] = static_cast<int64_t>(content.size());
        return r;
    }

    Json op_task_write_file(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string rel = trim(req.get_string("path"));
        const Json* content_j = req.get("content");
        if (!content_j || !content_j->is_string()) {
            return error_resp("missing_content", "缺少写入文件内容");
        }
        std::string content = content_j->as_string();

        std::lock_guard<std::mutex> lk(mu_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        ProjectInfo proj;
        if (!find_project(it->second.project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + it->second.project);
        }
        TaskState& task = it->second;
        refresh_task_policy_locked(task, proj);
        std::string repo_dir = task_repo_host_dir(task, proj);
        std::string full_path, err;
        if (!WorkspaceFileEditor::resolve_safe_target(repo_dir, rel, true, task.policy, full_path, err)) {
            PolicyDecision dec;
            dec.category = ActionCategory::SensitiveResource;
            dec.effect = PolicyEffect::Deny;
            dec.reason = err;
            dec.scope = rel;
            dec.rule_source = "editor_guard";
            dec.sanitized_command = "editor write " + rel;
            record_audit_locked(&task, task.policy.project_identity,
                                dec.to_audit_json(task.project, tid, epoch_ms(),
                                                  task.policy.project_identity, "editor_write_blocked"));
            store_.save(task);
            return error_resp("policy_blocked", err);
        }
        if (!WorkspaceFileEditor::write_file(full_path, content, proj.uid, err)) {
            return error_resp("write_failed", err);
        }
        refresh_git_evidence(task, proj);
        if (task.isolated_workspace) {
            detect_conflicts_locked(proj.name);
        }
        PolicyDecision dec;
        dec.category = ActionCategory::LocalEditExec;
        dec.effect = PolicyEffect::Allow;
        dec.reason = "已在任务工作区保存文件 " + rel;
        dec.scope = rel;
        dec.scope_branch = task.branch;
        dec.rule_source = "editor_write";
        dec.sanitized_command = "editor write " + rel;
        record_audit_locked(&task, task.policy.project_identity,
                            dec.to_audit_json(task.project, tid, epoch_ms(),
                                              task.policy.project_identity, "editor_write"));
        task.updated_at = epoch_ms();
        store_.save(task);

        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        r["path"] = rel;
        r["size"] = static_cast<int64_t>(content.size());
        r["git_diff"] = Redactor::redact(task.evidence.git_diff);
        r["git_status"] = Redactor::redact(task.evidence.git_status);
        r["task"] = task.to_json();
        return r;
    }

    std::vector<std::string> build_pty_spawn_argv(const ProjectInfo& proj,
                                                  const TaskState& task,
                                                  const std::string& policy_dir_path) const {
        std::vector<std::string> argv;
        std::string work_dir = (task.repo_name.empty() || task.repo_name == ".")
                                   ? (cfg_.direct_exec ? task_workspace_host_path(task, proj) : "/workspace")
                                   : (cfg_.direct_exec ? task_repo_host_dir(task, proj)
                                                       : ("/workspace/" + task.repo_name));
        if (!cfg_.direct_exec) {
            argv.push_back(cfg_.ohdev_enter_bin);
            argv.push_back("--project");
            argv.push_back(proj.name);
            if (!task.task_copy_id.empty()) {
                argv.push_back("--task-copy");
                argv.push_back(task.task_copy_id);
            }
            if (!policy_dir_path.empty()) {
                argv.push_back("--policy-dir");
                argv.push_back(policy_dir_path);
            }
            argv.push_back("--workdir");
            argv.push_back(work_dir);
            if (!task.task_id.empty()) {
                argv.push_back("--task-id");
                argv.push_back(task.task_id);
            }
            argv.push_back("--");
            argv.push_back("/bin/sh");
        } else {
            argv.push_back("/bin/sh");
        }
        return argv;
    }

    Json pty_session_json(const std::shared_ptr<TaskPtySession>& sess, const std::string& tid) const {
        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        if (!sess) {
            r["alive"] = false;
            r["pid"] = -1;
            r["output"] = "";
            r["output_seq"] = 0;
            r["last_exit_code"] = -1;
            return r;
        }
        int64_t seq = 0;
        std::string out = sess->snapshot_output(seq);
        r["alive"] = sess->check_alive();
        r["pid"] = sess->alive.load() ? static_cast<int64_t>(sess->pid.load()) : -1;
        r["output"] = Redactor::redact(out);
        r["output_seq"] = seq;
        r["last_exit_code"] = sess->last_exit_code;
        r["started_at"] = sess->started_at;
        return r;
    }

    Json op_task_pty_open(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        ProjectInfo proj;
        TaskState task_copy;
        std::string policy_dir_path;
        std::string repo_dir;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            if (!find_project(it->second.project, proj)) {
                return error_resp("project_not_found", "未找到项目: " + it->second.project);
            }
            refresh_task_policy_locked(it->second, proj);
            task_copy = it->second;
            policy_dir_path = store_.policy_dir(tid);
            repo_dir = task_repo_host_dir(it->second, proj);
        }
        auto argv = build_pty_spawn_argv(proj, task_copy, policy_dir_path);
        std::string err;
        auto sess = pty_mgr_.ensure_session(tid, proj.name, repo_dir, argv, cfg_.direct_exec, err);
        if (!sess) return error_resp("pty_open_failed", err);
        return pty_session_json(sess, tid);
    }

    Json op_task_pty_status(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        auto sess = pty_mgr_.get_session(tid);
        return pty_session_json(sess, tid);
    }

    Json op_task_pty_write(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string data = req.get_string("data");
        if (data.empty()) return error_resp("empty_data", "缺少终端输入数据");
        auto sess = pty_mgr_.get_session(tid);
        if (!sess || !sess->check_alive()) {
            return error_resp("pty_not_running", "任务终端进程未启动");
        }
        if (!PersistentTerminalManager::write_raw(sess, data)) {
            return error_resp("pty_write_failed", "向任务终端写入失败");
        }
        ::usleep(40000);
        return pty_session_json(sess, tid);
    }

    Json op_task_pty_exec(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string cmd = trim(req.get_string("command"));
        int timeout_ms = static_cast<int>(req.get_int("timeout_ms", 45000));
        if (timeout_ms < 500) timeout_ms = 500;
        if (timeout_ms > 180000) timeout_ms = 180000;
        if (cmd.empty()) return error_resp("empty_command", "请输入终端命令");

        ProjectInfo proj;
        TaskState task_copy;
        std::string policy_dir_path;
        std::string repo_dir;
        std::string term_cwd;
        PolicyDecision policy_dec;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            if (!find_project(it->second.project, proj)) {
                return error_resp("project_not_found", "未找到项目: " + it->second.project);
            }
            TaskState& task = it->second;
            expire_and_audit_locked(task);
            refresh_task_policy_locked(task, proj);
            std::string ws_root = cfg_.direct_exec ? task_workspace_host_path(task, proj) : "/workspace";
            std::string cwd_eval = cfg_.direct_exec ? task_repo_host_dir(task, proj)
                                                    : ((task.repo_name.empty() || task.repo_name == ".")
                                                           ? "/workspace"
                                                           : ("/workspace/" + task.repo_name));
            policy_dec = SharedPolicyEvaluator::evaluate_command(
                task.policy, cmd, cwd_eval, epoch_ms(), task_repo_host_dir(task, proj));
            if (policy_dec.effect == PolicyEffect::Deny) {
                task.add_terminal_entry(cmd, cwd_eval, 126, policy_dec.reason, 0, true);
                record_audit_locked(&task, task.policy.project_identity,
                                    policy_dec.to_audit_json(task.project, tid, epoch_ms(),
                                                             task.policy.project_identity, "pty_blocked"));
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "policy_blocked";
                r["error"] = Redactor::redact(policy_dec.reason);
                r["exit_code"] = 126;
                r["blocked"] = true;
                r["task"] = task.to_json();
                return r;
            }
            if (policy_dec.effect == PolicyEffect::Ask) {
                std::string idk = "pty-" + fnv1a_hex(tid + "|" + cmd + "|" + std::to_string(epoch_ms())).substr(0, 12);
                PendingConfirmation pc;
                pc.id = "cfm-" + fnv1a_hex(idk).substr(0, 10);
                pc.idempotency_key = idk;
                pc.project = task.project;
                pc.project_identity = task.policy.project_identity;
                pc.task_id = tid;
                pc.category = category_name(policy_dec.category);
                pc.category_zh = category_label_zh(policy_dec.category);
                pc.command = cmd;
                pc.scope = policy_dec.scope;
                pc.scope_branch = policy_dec.scope_branch;
                pc.scope_target = policy_dec.scope_target;
                pc.scope_workspace = ws_root;
                pc.reason = policy_dec.reason;
                pc.rememberable = is_project_configurable_category(policy_dec.category);
                pc.status = "pending";
                pc.created_at = epoch_ms();
                pc.expires_at = pc.created_at + 10 * 60 * 1000;
                task.pending_confirmations.push_back(pc);
                task.status = "waiting_confirm";
                task.waiting_reason = task.compute_waiting_reason();
                task.add_terminal_entry(cmd, cwd_eval, 125, "需要人工确认: " + policy_dec.reason, 0, true);
                record_audit_locked(&task, task.policy.project_identity,
                                    policy_dec.to_audit_json(task.project, tid, epoch_ms(),
                                                             task.policy.project_identity, "pty_needs_confirm"));
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "needs_confirmation";
                r["error"] = Redactor::redact(policy_dec.reason);
                r["exit_code"] = 125;
                r["needs_confirmation"] = true;
                r["confirmation"] = pc.to_json();
                r["task"] = task.to_json();
                return r;
            }
            task_copy = task;
            policy_dir_path = store_.policy_dir(tid);
            repo_dir = task_repo_host_dir(task, proj);
            term_cwd = task.terminal_cwd.empty() ? task.evidence.workspace_path : task.terminal_cwd;
        }

        auto argv = build_pty_spawn_argv(proj, task_copy, policy_dir_path);
        std::string err;
        auto sess = pty_mgr_.ensure_session(tid, proj.name, repo_dir, argv, cfg_.direct_exec, err);
        if (!sess) return error_resp("pty_open_failed", err);

        auto t0 = std::chrono::steady_clock::now();
        int rc = -1;
        std::string cmd_out;
        bool finished = PersistentTerminalManager::run_command(sess, cmd, timeout_ms, rc, cmd_out);
        int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - t0)
                         .count();

        std::lock_guard<std::mutex> lk(mu_);
        TaskState& task = tasks_[tid];
        task.add_terminal_entry(cmd, term_cwd, rc, cmd_out, ms, false);
        task.evidence.commands_run += 1;
        if (finished && (cmd.find("test") != std::string::npos || cmd == proj.default_test_cmd)) {
            if (task.evidence.baseline_exit_code < 0) task.evidence.baseline_exit_code = rc;
            task.evidence.final_exit_code = rc;
            task.evidence.final_output = cmd_out;
            task.evidence.test_command = cmd;
        }
        refresh_git_evidence(task, proj);
        refresh_task_policy_locked(task, proj);
        if (task.isolated_workspace) {
            detect_conflicts_locked(proj.name);
        }
        store_.save(task);

        Json r = pty_session_json(sess, tid);
        r["exit_code"] = rc;
        r["finished"] = finished;
        r["command_output"] = Redactor::redact(cmd_out);
        r["elapsed_ms"] = ms;
        r["task"] = task.to_json();
        return r;
    }

    Json op_task_preview_info(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string proj = req.get_string("project");
        if (proj.empty() && !tid.empty() && tasks_.count(tid)) {
            proj = tasks_[tid].project;
        }
        if (!proj.empty()) {
            desktop_.preview_project = proj;
            desktop_store_.save(desktop_);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        r["preview"] = build_preview_info_locked(proj);
        return r;
    }

    Json op_task_preview_start(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string proj;
        {
            std::lock_guard<std::mutex> lk(mu_);
            proj = req.get_string("project");
            if (proj.empty() && !tid.empty() && tasks_.count(tid)) {
                proj = tasks_[tid].project;
            }
            if (!proj.empty()) {
                desktop_.preview_project = proj;
                desktop_store_.save(desktop_);
            }
        }
        if (proj.empty()) return error_resp("missing_project", "未指定预览项目");

        if (!cfg_.direct_exec && !cfg_.ohapp_bin.empty() && ::access(cfg_.ohapp_bin.c_str(), X_OK) == 0) {
            std::string app_dir = cfg_.dev_root + "/projects/" + proj + "/app";
            std::string state_text = read_file_text(app_dir + "/current.state");
            std::string cmd_out;
            int64_t ms = 0;
            if (state_text.empty()) {
                (void)run_ohapp({"init", proj}, cmd_out, ms);
                state_text = read_file_text(app_dir + "/current.state");
            }
            if (state_text.find("active_release=") == std::string::npos ||
                state_text.find("active_release=\n") != std::string::npos) {
                (void)run_ohapp({"build", proj}, cmd_out, ms);
            }
            (void)run_ohapp({"start", proj}, cmd_out, ms);
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        r["preview"] = build_preview_info_locked(proj);
        return r;
    }

    Json op_open_native_desktop() {
        Json r = Json::object();
        if (!cfg_.direct_exec) {
            int rc = std::system("uitest uiInput keyEvent Home >/dev/null 2>&1");
            r["ok"] = (rc == 0);
            r["output"] = (rc == 0) ? "native_home_sent" : "native_home_failed";
            if (rc != 0) r["error"] = "切换系统原桌面失败";
        } else {
            r["ok"] = true;
            r["output"] = "direct_exec_noop";
        }
        return r;
    }

    // ---- Lock-Screen & Power-Aware Task Scheduling ----

    void sync_power_flags_locked() {
        power_.policy.background_continue_enabled = power_store_.is_background_continue_flag_enabled();
        power_.real_hardware = RealHardwarePower::probe(cfg_.sysfs_root);
    }

    Json build_lock_screen_summary_locked() const {
        EffectivePowerState eff = power_.compute_effective();
        bool hide_content = eff.screen_locked && power_.policy.lock_screen_hide_content;

        Json j = Json::object();
        j["privacy_hidden"] = hide_content;
        j["screen_locked"] = eff.screen_locked;
        j["lock_screen_hide_content"] = power_.policy.lock_screen_hide_content;
        j["header"] = hide_content ? "已锁屏 · 项目内容默认隐藏"
                                   : (eff.screen_locked ? "已锁屏" : "已解锁");
        j["power_summary"] = eff.summary_zh;
        j["telemetry_origin"] = eff.telemetry_origin;
        j["background_execution_guaranteed"] = eff.background_execution_guaranteed;
        j["guarantee_note"] = eff.guarantee_note;

        // Ordered slots with strictly NO project names, repo names, paths, code, diffs, or prompts when hidden!
        Json slots = Json::array();
        int idx = 0;
        for (const auto& kv : tasks_) {
            const TaskState& t = kv.second;
            ++idx;
            Json s = Json::object();
            s["slot_index"] = idx;
            s["slot_label"] = "任务 #" + std::to_string(idx);
            s["status"] = t.status;
            s["running"] = is_task_running(t.task_id);
            s["schedule_state"] = t.schedule_state;
            s["active_phase"] = t.active_phase;
            s["draining_to_pause"] = t.draining_to_pause;
            s["run_to_completion"] = t.run_to_completion;
            s["pause_reason_code"] = t.pause_reason_code;
            s["pause_reason"] = Redactor::redact(t.pause_reason);
            s["resume_hint"] = Redactor::redact(t.resume_hint);
            s["completed_steps_count"] = t.count_completed_steps();
            s["queued_rounds_count"] = static_cast<int>(t.queued_rounds.size());
            s["elapsed_ms"] = t.evidence.elapsed_ms;
            s["content_redacted"] = hide_content;
            if (!hide_content) {
                s["task_id"] = t.task_id;
                s["title"] = Redactor::redact(t.title);
                s["project"] = t.project;
            }
            slots.push_back(std::move(s));
        }
        j["slots"] = std::move(slots);
        return j;
    }

    Json build_power_status_locked() {
        sync_power_flags_locked();
        Json p = power_.to_json();
        p["lock_screen_summary"] = build_lock_screen_summary_locked();

        int running_cnt = 0;
        int draining_cnt = 0;
        int paused_power_cnt = 0;
        int paused_suspend_cnt = 0;
        int paused_manual_cnt = 0;
        int rtc_cnt = 0;
        int queued_total = 0;
        for (const auto& kv : tasks_) {
            const TaskState& t = kv.second;
            if (is_task_running(t.task_id)) ++running_cnt;
            if (t.draining_to_pause) ++draining_cnt;
            if (t.status == "paused_power") ++paused_power_cnt;
            if (t.status == "paused_suspend") ++paused_suspend_cnt;
            if (t.status == "paused_manual") ++paused_manual_cnt;
            if (t.run_to_completion) ++rtc_cnt;
            queued_total += static_cast<int>(t.queued_rounds.size());
        }
        Json tc = Json::object();
        tc["running"] = running_cnt;
        tc["draining_to_pause"] = draining_cnt;
        tc["paused_power"] = paused_power_cnt;
        tc["paused_suspend"] = paused_suspend_cnt;
        tc["paused_manual"] = paused_manual_cnt;
        tc["run_to_completion_count"] = rtc_cnt;
        tc["queued_rounds_total"] = queued_total;
        p["task_counts"] = std::move(tc);
        return p;
    }

    struct HardStopTarget {
        std::string task_id;
        StopKind kind;
        std::string pause_code;
        std::string pause_reason;
        std::string resume_hint;
    };

    struct ResumeCandidate {
        std::string task_id;
        std::string resumed_by;
    };

    void reconcile_tasks_after_power_change(const std::string& trigger_event,
                                            const std::string& origin,
                                            const std::string& event_summary,
                                            const std::string& single_task_scope,
                                            std::vector<std::string>& affected_out) {
        int64_t t0 = epoch_ms();
        std::vector<HardStopTarget> hard_stops;
        std::vector<ResumeCandidate> auto_resumes;

        {
            std::lock_guard<std::mutex> lk(mu_);
            sync_power_flags_locked();
            EffectivePowerState eff = power_.compute_effective();

            for (auto& kv : tasks_) {
                TaskState& task = kv.second;
                const std::string& tid = task.task_id;
                bool running_now = is_task_running(tid);

                // Cancelled or completed tasks are NEVER auto-resumed or modified by power transitions.
                if (task.status == "cancelled" || task.status == "completed") {
                    continue;
                }

                if (running_now) {
                    ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, /*currently_in_build_or_test=*/true);
                    if (dec.kind == ScheduleDecisionKind::SuspendImmediately) {
                        hard_stops.push_back({tid, StopKind::Suspend, dec.pause_reason_code, dec.pause_reason, dec.resume_hint});
                        affected_out.push_back(tid + ":paused_suspend");
                    } else if (dec.kind == ScheduleDecisionKind::PauseImmediately) {
                        hard_stops.push_back({tid, StopKind::HardPowerPause, dec.pause_reason_code, dec.pause_reason, dec.resume_hint});
                        affected_out.push_back(tid + ":paused_" + dec.pause_reason_code);
                    } else if (dec.kind == ScheduleDecisionKind::DrainCurrentThenPauseNext) {
                        if (!task.draining_to_pause) {
                            task.draining_to_pause = true;
                            task.schedule_state = "draining_to_pause";
                            task.pause_reason_code = dec.pause_reason_code;
                            task.pause_reason = dec.pause_reason;
                            task.resume_hint = dec.resume_hint;
                            task.waiting_reason = "正在收尾当前编译与测试，完成后将暂停下一轮：" + dec.pause_reason;
                            task.add_message("progress", "锁屏供电调度：收尾当前编译测试后暂停下一轮",
                                             dec.pause_reason + "\n恢复方式：" + dec.resume_hint);
                            store_.save(task);
                            affected_out.push_back(tid + ":draining_to_pause");
                        }
                    } else if (dec.kind == ScheduleDecisionKind::AllowContinue) {
                        if (task.draining_to_pause) {
                            task.draining_to_pause = false;
                            task.schedule_state = "active";
                            task.pause_reason_code.clear();
                            task.pause_reason.clear();
                            task.resume_hint.clear();
                            task.waiting_reason.clear();
                            task.add_message("progress", "取消收尾暂停，继续执行",
                                             "当前供电/解锁状态允许继续执行下一轮（" + eff.summary_zh + "）。");
                            store_.save(task);
                            affected_out.push_back(tid + ":drain_cancelled_continue");
                        }
                    }
                    continue;
                }

                // Non-running tasks: handle system_suspend / hard limits on paused or queued tasks,
                // or eligible auto-resume on plug_ac / single-task run_to_completion!
                if (eff.system_suspended && (task.status == "paused_power" || !task.queued_rounds.empty())) {
                    ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, false);
                    task.status = "paused_suspend";
                    task.schedule_state = "paused_suspend";
                    task.pause_reason_code = dec.pause_reason_code;
                    task.pause_reason = dec.pause_reason;
                    task.resume_hint = dec.resume_hint;
                    task.paused_at = epoch_ms();
                    task.waiting_reason = task.compute_waiting_reason();
                    store_.save(task);
                    affected_out.push_back(tid + ":paused_suspend");
                    continue;
                }

                if (trigger_event == "system_resume" && task.status == "paused_suspend" && !eff.system_suspended) {
                    task.resume_hint = "系统已唤醒，点击「恢复任务」从检查点继续（已完成步骤不重放）";
                    task.waiting_reason = task.compute_waiting_reason();
                    task.add_message("progress", "系统已从休眠唤醒（等待确认恢复）",
                                     "已完成步骤(" + std::to_string(task.count_completed_steps()) +
                                         ")与排队轮次(" + std::to_string(task.queued_rounds.size()) +
                                         ")完整保留，不会自动重放旧命令；点击「恢复任务」继续。");
                    store_.save(task);
                    affected_out.push_back(tid + ":wake_ready_to_resume");
                    continue;
                }

                if (task.status == "paused_power" && !task.queued_rounds.empty()) {
                    // Plugging in AC auto-resumes battery/low-battery paused tasks when background_continue is enabled.
                    if (trigger_event == "plug_ac" && power_.policy.background_continue_enabled &&
                        (task.pause_reason_code == "battery_screen_locked" ||
                         task.pause_reason_code == "low_battery")) {
                        ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, false);
                        if (dec.kind == ScheduleDecisionKind::AllowContinue) {
                            auto_resumes.push_back({tid, "ac_power"});
                        }
                    } else if (trigger_event == "task_run_to_completion_enabled" &&
                               !single_task_scope.empty() && tid == single_task_scope &&
                               task.run_to_completion &&
                               task.pause_reason_code == "battery_screen_locked") {
                        ScheduleDecision dec = power_.evaluate_task(true, false);
                        if (dec.kind == ScheduleDecisionKind::AllowContinue) {
                            auto_resumes.push_back({tid, "run_to_completion"});
                        }
                    }
                }
            }
        }

        // Execute hard stops OUTSIDE mu_ so workers can finish saving checkpoints cleanly without deadlocking.
        for (const auto& hs : hard_stops) {
            stop_worker_with_kind(hs.task_id, hs.kind, hs.pause_code, hs.pause_reason, hs.resume_hint);
            // If worker finished just before cancel took effect, make sure suspend/hard-pause state is reflected if rounds remain.
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(hs.task_id);
            if (it != tasks_.end() && it->second.status == "running") {
                it->second.status = (hs.kind == StopKind::Suspend) ? "paused_suspend" : "paused_power";
                it->second.schedule_state = it->second.status;
                it->second.draining_to_pause = false;
                it->second.active_phase = "none";
                it->second.pause_reason_code = hs.pause_code;
                it->second.pause_reason = hs.pause_reason;
                it->second.resume_hint = hs.resume_hint;
                it->second.paused_at = epoch_ms();
                it->second.waiting_reason = it->second.compute_waiting_reason();
                store_.save(it->second);
            }
        }

        // Execute eligible auto-resumes OUTSIDE mu_.
        for (const auto& rc : auto_resumes) {
            Json rr = resume_task_internal(rc.task_id, rc.resumed_by);
            if (rr.get_bool("ok", false)) {
                affected_out.push_back(rc.task_id + ":resumed_by_" + rc.resumed_by);
            }
        }

        int64_t elapsed = epoch_ms() - t0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            power_.append_event(origin, trigger_event, event_summary, affected_out, elapsed);
            power_store_.save(power_);
            if (!affected_out.empty()) {
                std::ostringstream msg;
                msg << event_summary << " · 影响任务 " << affected_out.size() << " 项";
                coordinator_.add_message("coordinator", "供电与锁屏调度事件", msg.str());
                coord_store_.save(coordinator_);
            }
        }
    }

    Json resume_task_internal(const std::string& tid, const std::string& resumed_by) {
        QueuedRound next_round;
        bool has_round = false;
        std::string fallback_prompt;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sync_power_flags_locked();
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;

            if (task.status == "cancelled") {
                return error_resp("task_cancelled", "任务已被人工取消，不会自动恢复；如需新执行请发起新指令。");
            }
            if (is_task_running(tid)) {
                Json r = Json::object();
                r["ok"] = true;
                r["running"] = true;
                r["task"] = task.to_json();
                r["power"] = build_power_status_locked();
                return r;
            }

            ScheduleDecision dec = power_.evaluate_task(task.run_to_completion, false);
            if (dec.kind != ScheduleDecisionKind::AllowContinue) {
                task.pause_reason_code = dec.pause_reason_code;
                task.pause_reason = dec.pause_reason;
                task.resume_hint = dec.resume_hint;
                task.waiting_reason = task.compute_waiting_reason();
                store_.save(task);
                Json r = error_resp("blocked_by_power_policy", dec.pause_reason + "（" + dec.resume_hint + "）");
                r["pause_reason_code"] = dec.pause_reason_code;
                r["pause_reason"] = dec.pause_reason;
                r["resume_hint"] = dec.resume_hint;
                r["task"] = task.to_json();
                r["power"] = build_power_status_locked();
                return r;
            }

            if (!task.queued_rounds.empty()) {
                next_round = task.queued_rounds.front();
                task.queued_rounds.erase(task.queued_rounds.begin());
                has_round = true;
            } else {
                fallback_prompt = task.last_prompt;
            }

            task.resumed_count += 1;
            task.resumed_by = resumed_by;
            task.replayed_commands_on_recovery = 0;
            task.draining_to_pause = false;
            task.pause_reason_code.clear();
            task.pause_reason.clear();
            task.resume_hint.clear();
            task.waiting_reason.clear();
            task.add_decision("从检查点恢复任务（方式=" + resumed_by + "，已完成步骤不重放）");
            if (!has_round && fallback_prompt.empty()) {
                task.status = "idle";
                task.schedule_state = "active";
                store_.save(task);
                Json r = Json::object();
                r["ok"] = true;
                r["running"] = false;
                r["replayed_commands"] = 0;
                r["task"] = task.to_json();
                r["power"] = build_power_status_locked();
                return r;
            }
            store_.save(task);
        }

        if (has_round) {
            Json r = start_turn_common(tid, next_round.prompt, next_round.round_key, true,
                                       next_round.model, false, /*from_resume_queue=*/true,
                                       next_round.skip_baseline);
            r["resumed_by"] = resumed_by;
            r["replayed_commands"] = 0;
            return r;
        }
        Json r = start_turn_common(tid, fallback_prompt, "", true, "", false, true, true);
        r["resumed_by"] = resumed_by;
        r["replayed_commands"] = 0;
        return r;
    }

    Json op_get_power_status() {
        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_report_power_event(const Json& req) {
        std::string event = req.get_string("event");
        if (event.empty()) return error_resp("missing_event", "请指定供电/锁屏事件类型");
        std::string origin = req.get_string("origin", "simulated");
        if (origin != "real_hardware" && origin != "simulated") origin = "simulated";
        std::string note = req.get_string("note");
        std::string summary;

        {
            std::lock_guard<std::mutex> lk(mu_);
            sync_power_flags_locked();
            if (origin == "simulated") {
                power_.simulated.active = true;
                power_.simulated.updated_at = power_epoch_ms();
                if (!note.empty()) power_.simulated.last_event_note = note;
            }

            if (event == "plug_ac") {
                if (origin == "simulated") {
                    power_.simulated.has_power_source = true;
                    power_.simulated.power_source = "ac";
                    power_.simulated.has_low_battery_override = true;
                    power_.simulated.low_battery_override = false;
                    if (req.get("battery_percent")) {
                        power_.simulated.has_battery_percent = true;
                        power_.simulated.battery_percent = static_cast<int>(req.get_int("battery_percent", 80));
                    }
                }
                summary = "接入外部电源（AC）：锁屏任务允许续跑";
            } else if (event == "unplug_battery") {
                if (origin == "simulated") {
                    power_.simulated.has_power_source = true;
                    power_.simulated.power_source = "battery";
                    if (req.get("battery_percent")) {
                        power_.simulated.has_battery_percent = true;
                        power_.simulated.battery_percent = static_cast<int>(req.get_int("battery_percent", 72));
                    } else if (!power_.simulated.has_battery_percent) {
                        power_.simulated.has_battery_percent = true;
                        power_.simulated.battery_percent = 72;
                    }
                    power_.simulated.has_low_battery_override = true;
                    power_.simulated.low_battery_override =
                        power_.simulated.battery_percent <= power_.policy.low_battery_threshold;
                }
                summary = "拔出电源切换至电池供电（电量 " +
                          std::to_string(power_.compute_effective().battery_percent) + "%）";
            } else if (event == "screen_lock") {
                if (origin == "simulated") power_.simulated.screen_locked = true;
                else power_.hw_screen_locked = true;
                summary = "设备已锁屏（项目内容默认隐藏，按供电状态与单项例外调度）";
            } else if (event == "screen_unlock") {
                if (origin == "simulated") power_.simulated.screen_locked = false;
                else power_.hw_screen_locked = false;
                summary = "设备已解锁（恢复显示项目详情）";
            } else if (event == "system_suspend") {
                if (origin == "simulated") {
                    power_.simulated.system_suspended = true;
                    power_.simulated.screen_locked = true;
                } else {
                    power_.hw_system_suspended = true;
                    power_.hw_screen_locked = true;
                }
                summary = "系统进入强制休眠（所有任务含『跑到完成』保存检查点并暂停）";
            } else if (event == "system_resume") {
                if (origin == "simulated") power_.simulated.system_suspended = false;
                else power_.hw_system_suspended = false;
                summary = "系统已从休眠唤醒（检查点完整保留，旧命令不重放）";
            } else if (event == "low_battery") {
                int pct = static_cast<int>(req.get_int("battery_percent", 10));
                if (origin == "simulated") {
                    power_.simulated.has_power_source = true;
                    power_.simulated.power_source = "battery";
                    power_.simulated.has_battery_percent = true;
                    power_.simulated.battery_percent = pct;
                    power_.simulated.has_low_battery_override = true;
                    power_.simulated.low_battery_override = true;
                }
                summary = "触发低电量保护（电池 " + std::to_string(pct) + "% ≤ 阈值 " +
                          std::to_string(power_.policy.low_battery_threshold) + "%）";
            } else if (event == "battery_level") {
                int pct = static_cast<int>(req.get_int("battery_percent", 50));
                if (origin == "simulated") {
                    power_.simulated.has_battery_percent = true;
                    power_.simulated.battery_percent = pct;
                    power_.simulated.has_low_battery_override = true;
                    power_.simulated.low_battery_override =
                        (power_.simulated.power_source != "ac") && (pct <= power_.policy.low_battery_threshold);
                }
                summary = "电池电量更新至 " + std::to_string(pct) + "%";
            } else if (event == "thermal") {
                std::string lvl = req.get_string("thermal_level", "hot");
                double cel = 47.5;
                if (const Json* c = req.get("thermal_celsius")) {
                    if (c->is_number()) cel = c->as_double();
                } else if (lvl == "normal") {
                    cel = 33.0;
                } else if (lvl == "warm") {
                    cel = 41.0;
                } else if (lvl == "critical") {
                    cel = 52.0;
                }
                if (origin == "simulated") {
                    power_.simulated.has_thermal = true;
                    power_.simulated.thermal_level = lvl;
                    power_.simulated.thermal_celsius = cel;
                }
                summary = "设备温度状态变更为 " + thermal_level_zh(lvl) + "（" +
                          std::to_string(static_cast<int>(std::llround(cel))) + "°C）";
            } else if (event == "reset_simulation") {
                power_.simulated = SimulatedPowerState{};
                summary = "已清除 VM 模拟覆盖状态，仅使用真实硬件探针数据";
            } else {
                return error_resp("unknown_power_event", "不支持的供电/锁屏事件: " + event);
            }
            if (!note.empty()) summary += " · " + note;
            power_store_.save(power_);
        }

        std::vector<std::string> affected;
        reconcile_tasks_after_power_change(event, origin, summary, "", affected);

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["event"] = event;
        r["origin"] = origin;
        Json aff = Json::array();
        for (const auto& a : affected) aff.push_back(a);
        r["affected_tasks"] = std::move(aff);
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_set_task_run_to_completion(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        bool enabled = req.get_bool("enabled", true);
        std::string summary;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;
            task.run_to_completion = enabled;
            task.add_decision(enabled
                                  ? "为本任务单独开启『跑到完成』（仅限当前任务，服从低电量/温控/系统休眠限制）"
                                  : "关闭本任务『跑到完成』例外，恢复按供电策略调度");
            task.add_message("progress",
                             enabled ? "已为本任务开启『跑到完成』例外" : "已关闭本任务『跑到完成』例外",
                             enabled
                                 ? "电池锁屏时仅本任务可继续跑完当前与排队轮次，其他任务不受放开；仍严格服从真实低电量、温度和系统休眠限制。"
                                 : "恢复默认电池锁屏收尾当前编译测试并暂停下一轮的策略。");
            store_.save(task);
            summary = "单任务 " + tid + (enabled ? " 开启『跑到完成』（不影响其他任务）" : " 关闭『跑到完成』");
        }

        std::vector<std::string> affected;
        reconcile_tasks_after_power_change(
            enabled ? "task_run_to_completion_enabled" : "task_run_to_completion_disabled",
            "policy", summary, tid, affected);

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["task_id"] = tid;
        r["run_to_completion"] = tasks_[tid].run_to_completion;
        r["task"] = tasks_[tid].to_json();
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_set_background_continue(const Json& req) {
        bool enabled = req.get_bool("enabled", true);
        power_store_.set_background_continue_flag(enabled);
        std::string summary = enabled
                                  ? "已重新开启按供电策略的后台续跑"
                                  : "已关闭后台续跑（Undo）：保留所有任务检查点与手动恢复，锁屏不自动续跑";
        {
            std::lock_guard<std::mutex> lk(mu_);
            power_.policy.background_continue_enabled = enabled;
            power_store_.save(power_);
        }

        std::vector<std::string> affected;
        reconcile_tasks_after_power_change("background_policy_changed", "policy", summary, "", affected);

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["background_continue_enabled"] = power_.policy.background_continue_enabled;
        r["message"] = summary;
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_set_lock_privacy(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        bool hide = req.get_bool("hide_content", true);
        power_.policy.lock_screen_hide_content = hide;
        power_.append_event("policy", "lock_privacy_changed",
                            hide ? "锁屏默认隐藏项目内容已开启" : "锁屏显示项目摘要已开启", {}, 0);
        power_store_.save(power_);
        Json r = Json::object();
        r["ok"] = true;
        r["lock_screen_hide_content"] = hide;
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_enqueue_round(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string prompt = req.get_string("prompt");
        std::string round_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        if (prompt.empty()) return error_resp("empty_prompt", "请输入下一轮指令");
        return start_turn_common(tid, prompt, round_key, false, model, /*queue_if_running=*/true);
    }

    Json op_pause_task(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string reason = req.get_string("reason", "用户手动暂停任务（已保留检查点）");
        std::string resume_hint = "点击「恢复任务」从检查点继续（不会随插电自动启动）";

        if (is_task_running(tid)) {
            stop_worker_with_kind(tid, StopKind::HardPowerPause, "manual_pause", reason, resume_hint);
        }

        std::lock_guard<std::mutex> lk(mu_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        task.status = "paused_manual";
        task.schedule_state = "paused_manual";
        task.draining_to_pause = false;
        task.active_phase = "none";
        task.pause_reason_code = "manual_pause";
        task.pause_reason = reason;
        task.resume_hint = resume_hint;
        task.paused_at = epoch_ms();
        task.waiting_reason = task.compute_waiting_reason();
        task.add_decision("手动暂停任务并保存检查点");
        store_.save(task);

        Json r = Json::object();
        r["ok"] = true;
        r["task"] = task.to_json();
        r["power"] = build_power_status_locked();
        return r;
    }

    Json op_resume_task(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        return resume_task_internal(tid, "manual");
    }

    // ---- Authorized Dev Desktop Self-Modification & Independent Recovery ----

    int run_ohdesktop(const std::vector<std::string>& args,
                      std::string& output_out,
                      int64_t& elapsed_ms_out) const {
        auto t0 = std::chrono::steady_clock::now();
        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            output_out = "pipe failed";
            elapsed_ms_out = 0;
            return -1;
        }
        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            output_out = "fork failed";
            elapsed_ms_out = 0;
            return -1;
        }
        if (pid == 0) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            ::setenv("OHDEV_ROOT", cfg_.dev_root.c_str(), 1);
            ::setenv("OHAGENT_STATE_DIR", cfg_.state_dir.c_str(), 1);
            ::setenv("OHAGENT_AUTH_DIR", cfg_.auth_dir.c_str(), 1);
            std::vector<std::string> full;
            full.push_back(cfg_.ohdesktop_bin);
            for (const auto& a : args) full.push_back(a);
            std::vector<char*> cargv;
            for (auto& s : full) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            std::fprintf(stderr, "exec %s failed: %s\n", cargv[0], std::strerror(errno));
            _exit(127);
        }
        ::close(pipefd[1]);
        output_out.clear();
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            if (output_out.size() < 65536) output_out.append(buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        auto t1 = std::chrono::steady_clock::now();
        elapsed_ms_out = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        if (WIFEXITED(st)) return WEXITSTATUS(st);
        if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
        return -1;
    }

    static std::string parse_kv_line(const std::string& text, const std::string& key) {
        std::istringstream iss(text);
        std::string line;
        std::string prefix = key + "=";
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind(prefix, 0) == 0) {
                return line.substr(prefix.size());
            }
        }
        return "";
    }

    bool candidate_process_is_alive() const {
        if (cfg_.direct_exec) return true;
        // Inspect /proc/<pid>/cmdline for com.sunfmin.agent.candidate (zero external shell overhead).
        DIR* dir = ::opendir("/proc");
        if (!dir) return true;
        bool alive = false;
        while (dirent* ent = ::readdir(dir)) {
            if (!ent->d_name[0] || !std::isdigit(static_cast<unsigned char>(ent->d_name[0]))) continue;
            std::string cmd_path = std::string("/proc/") + ent->d_name + "/cmdline";
            std::ifstream in(cmd_path, std::ios::binary);
            if (!in) continue;
            std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (raw.find("com.sunfmin.agent.candidate") != std::string::npos) {
                alive = true;
                break;
            }
        }
        ::closedir(dir);
        return alive;
    }

    DesktopRecoverabilityProof run_recoverability_proof_locked() {
        DesktopRecoverabilityProof proof;
        proof.checked_at = epoch_ms();
        std::string out;
        int64_t ms = 0;
        int rc = -1;
        if (::access(cfg_.ohdesktop_bin.c_str(), X_OK) == 0) {
            rc = run_ohdesktop({"prove-recovery"}, out, ms);
        }
        if (rc == 0 || !out.empty()) {
            proof.proved = (parse_kv_line(out, "proved") == "1");
            proof.stable_ok = (parse_kv_line(out, "stable_ok") == "1");
            std::string sb = parse_kv_line(out, "stable_bundle");
            if (!sb.empty()) proof.stable_bundle = sb;
            std::string sv = parse_kv_line(out, "stable_version");
            if (!sv.empty()) proof.stable_version = sv;
            proof.rescue_ok = (parse_kv_line(out, "rescue_ok") == "1");
            std::string re = parse_kv_line(out, "rescue_entry");
            if (!re.empty()) proof.rescue_entry = re;
            proof.cli_ok = (parse_kv_line(out, "cli_ok") == "1");
            proof.snapshot_ok = (parse_kv_line(out, "snapshot_ok") == "1");
            std::string cmd = parse_kv_line(out, "recovery_command");
            if (!cmd.empty()) proof.recovery_command = cmd;
        }
        if (proof.stable_ok && !proof.stable_version.empty() && proof.stable_version != "absent") {
            desktop_update_mgr_.mutable_state().stable_version = proof.stable_version;
        }
        desktop_update_mgr_.mutable_state().last_proof = proof;
        desktop_update_mgr_.save();
        return proof;
    }

    void record_desktop_system_audit_locked(const std::string& action_type,
                                            const std::string& effect,
                                            const std::string& scope,
                                            const std::string& reason,
                                            const std::string& command) {
        TaskState* task_ptr = (!active_task_id_.empty() && tasks_.count(active_task_id_))
                                  ? &tasks_[active_task_id_]
                                  : nullptr;
        Json a = Json::object();
        a["timestamp_ms"] = epoch_ms();
        a["project"] = "dev-desktop";
        a["project_identity"] = "desktop_candidate_channel";
        a["task_id"] = task_ptr ? task_ptr->task_id : "";
        a["action_type"] = action_type;
        a["category"] = "system_modify";
        a["category_zh"] = category_label_zh(ActionCategory::SystemModify);
        a["effect"] = effect;
        a["rule_source"] = "desktop_candidate_separate";
        a["scope"] = scope;
        a["reason"] = reason;
        a["command"] = Redactor::redact(command);
        if (task_ptr) {
            record_audit_locked(task_ptr, task_ptr->policy.project_identity, a);
            store_.save(*task_ptr);
        }
    }

    Json desktop_self_update_envelope_locked() {
        desktop_update_mgr_.sync_flags_from_disk();
        Json r = Json::object();
        r["ok"] = true;
        r["desktop_self_update"] = desktop_update_mgr_.state().to_json();
        r["controls"] = DesktopSelfUpdateManager::controls_json();
        r["projects_intact"] = is_dir(cfg_.dev_root + "/projects");
        r["auth_intact"] = is_dir(cfg_.auth_dir);
        return r;
    }

    Json op_desktop_self_update_status() {
        std::lock_guard<std::mutex> lk(mu_);
        return desktop_self_update_envelope_locked();
    }

    Json op_desktop_self_update_prove_recovery() {
        std::lock_guard<std::mutex> lk(mu_);
        DesktopRecoverabilityProof proof = run_recoverability_proof_locked();
        Json r = desktop_self_update_envelope_locked();
        r["proof"] = proof.to_json();
        return r;
    }

    Json op_desktop_self_update_prepare(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string prompt = trim(req.get_string("prompt"));
        bool has_sel = req.get_bool("has_selection", false);
        double x = static_cast<double>(req.get_int("x", 0));
        double y = static_cast<double>(req.get_int("y", 0));
        double w = static_cast<double>(req.get_int("w", 0));
        double h = static_cast<double>(req.get_int("h", 0));
        double vw = static_cast<double>(req.get_int("viewport_width", 1280));
        double vh = static_cast<double>(req.get_int("viewport_height", 800));
        std::string ctrl_id = req.get_string("control_id");
        if (w > 0.0 && h > 0.0) has_sel = true;

        DesktopRecoverabilityProof proof = run_recoverability_proof_locked();
        DesktopUpdateProposal prop = desktop_update_mgr_.prepare_proposal(
            prompt, has_sel, x, y, w, h, vw, vh, ctrl_id, proof);

        Json r = desktop_self_update_envelope_locked();
        r["proposal"] = prop.to_json();
        return r;
    }

    Json op_desktop_self_update_cancel(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string pid = req.get_string("proposal_id");
        desktop_update_mgr_.cancel_proposal(pid);
        return desktop_self_update_envelope_locked();
    }

    Json op_desktop_self_update_generate(const Json& req) {
        std::string proposal_id;
        std::string prompt;
        std::string control_label;
        std::string source_file;
        int source_line = 1;
        std::string model = req.get_string("model");
        bool skip_model = req.get_bool("skip_model", false);
        int64_t auth_timeout_ms = req.get_int("auth_timeout_ms", 120000);

        {
            std::lock_guard<std::mutex> lk(mu_);
            proposal_id = req.get_string("proposal_id", desktop_update_mgr_.state().proposal.proposal_id);
            if (proposal_id.empty()) {
                DesktopRecoverabilityProof pr = run_recoverability_proof_locked();
                auto created = desktop_update_mgr_.prepare_proposal(
                    req.get_string("prompt", "给我一个按需确认排序的任务入口"),
                    false, 0, 0, 0, 0, 1280, 800,
                    req.get_string("control_id", "coord_task_header"), pr);
                proposal_id = created.proposal_id;
            }
            const auto& cur = desktop_update_mgr_.state().proposal;
            prompt = trim(req.get_string("prompt", cur.prompt));
            if (prompt.empty()) prompt = "给我一个按需确认排序的任务入口";
            control_label = cur.control_label;
            source_file = cur.source_file;
            source_line = cur.source_line;
            desktop_update_mgr_.mutable_state().proposal.status = "generating";
            desktop_update_mgr_.mutable_state().proposal.prompt = prompt;
            desktop_update_mgr_.save();
        }

        // Ensure isolated dev-desktop project exists.
        std::string proj_name = "dev-desktop";
        std::string host_ws = cfg_.dev_root + "/projects/" + proj_name + "/workspace";
        std::string repo_subdir = "dev-desktop";
        std::string repo_host = host_ws + "/" + repo_subdir;
        if (!is_dir(repo_host) && ::access(cfg_.ohdesktop_bin.c_str(), X_OK) == 0) {
            std::string init_out;
            int64_t init_ms = 0;
            (void)run_ohdesktop({"init"}, init_out, init_ms);
        }
        if (!is_dir(repo_host)) {
            std::lock_guard<std::mutex> lk(mu_);
            desktop_update_mgr_.mutable_state().proposal.status = "test_failed";
            desktop_update_mgr_.mutable_state().last_error = "未找到隔离的自有桌面源码仓库 /workspace/dev-desktop";
            desktop_update_mgr_.save();
            return error_resp("desktop_repo_missing", "未找到隔离的自有桌面源码仓库 /workspace/dev-desktop");
        }

        // Prepare locked-down policy file for the sandboxed AI turn (system_modify strictly deny).
        std::string pol_dir = cfg_.state_dir + "/desktop-self-update-policy";
        ensure_dir_recursive(pol_dir, 0755);
        PolicyConfig dpol = PolicyConfig::default_for(proj_name, "dev-desktop-isolated", repo_host, "main");
        dpol.rules["system_modify"] = PolicyEffect::Deny;
        dpol.rules["sensitive_resource"] = PolicyEffect::Deny;
        dpol.rules["external_write"] = PolicyEffect::Deny;
        std::string pol_file = pol_dir + "/policy.json";
        atomic_write_file(pol_file, dpol.to_json().dump() + "\n", 0644);
        std::string audit_file = cfg_.state_dir + "/desktop-self-update-audit.jsonl";

        std::string model_summary;
        if (!skip_model) {
            std::ostringstream fp;
            fp << "你在隔离的 OpenHarmony 自有开发桌面候选源码仓库（/workspace/dev-desktop，包名 com.sunfmin.agent.candidate）中工作。\n"
               << "严禁修改 AppScope/app.json5 中的 bundleName，严禁触碰受保护系统组件或执行 bm/aa/ohdesktop。\n"
               << "用户选中控件：" << control_label << "（" << source_file << ":" << source_line << "）。\n"
               << "用户需求：" << prompt << "\n"
               << "请直接修改仓库内自有桌面源码（重点检查 entry/src/main/ets/DesktopTaskSort.ets、entry/src/main/ets/Home.ets 与 tests/desktop_model.test.mjs），"
               << "实现按需确认排序任务入口：开启时将待确认（waiting_human）任务置顶，关闭时保持默认顺序；并在修改后运行 `node --test tests/desktop_model.test.mjs` 确保全部回归测试通过。";

            EngineTurnRequest er;
            er.project = proj_name;
            er.task_id = proposal_id;
            er.workspace_host_path = host_ws;
            er.repo_subdir = repo_subdir;
            er.policy_file = pol_file;
            er.policy_dir = pol_dir;
            er.audit_file = audit_file;
            er.auth_dir = cfg_.auth_dir;
            er.prompt = fp.str();
            er.model = model;
            er.direct_exec = cfg_.direct_exec;

            std::atomic<pid_t> pgid{-1};
            std::atomic<bool> cancel{false};
            auto res = engine_->run_turn(er, pgid, cancel, [&](const EngineEvent& ev) {
                if (ev.type == "message" && !ev.text.empty()) {
                    model_summary = ev.text;
                }
            });
            if (model_summary.empty()) {
                model_summary = !res.assistant_text.empty() ? res.assistant_text : res.raw_error;
            }
        } else {
            model_summary = "已读取隔离桌面工作区源码变更并执行设备端回归验证";
        }

        // Run regression tests inside non-privileged ohdev sandbox.
        std::string test_out;
        int64_t test_ms = 0;
        int test_rc = run_in_project(
            proj_name, host_ws, repo_subdir, pol_dir, audit_file, proposal_id,
            {"node", "--test", "tests/desktop_model.test.mjs"},
            test_out, test_ms, /*guarded=*/false);

        // Collect real git diff and changed files from the isolated repo.
        std::string diff_out, status_out;
        int64_t git_ms = 0;
        (void)run_in_project(proj_name, host_ws, repo_subdir, pol_dir, "", proposal_id,
                             {"git", "diff", "--no-color"}, diff_out, git_ms, false);
        (void)run_in_project(proj_name, host_ws, repo_subdir, pol_dir, "", proposal_id,
                             {"git", "status", "--porcelain"}, status_out, git_ms, false);
        auto changed_files = parse_git_status_files(status_out);

        std::lock_guard<std::mutex> lk(mu_);
        DesktopRecoverabilityProof proof = run_recoverability_proof_locked();
        desktop_update_mgr_.record_generation_result(
            proposal_id,
            test_rc == 0,
            test_rc,
            Redactor::redact(test_out),
            Redactor::redact(diff_out),
            changed_files,
            Redactor::redact(model_summary),
            proof,
            auth_timeout_ms);
        record_desktop_system_audit_locked(
            "desktop_proposal_ready",
            test_rc == 0 ? "ask" : "deny",
            "com.sunfmin.agent.candidate (独立候选桌面通道)",
            desktop_update_mgr_.state().proposal.auth_reason,
            "node --test tests/desktop_model.test.mjs");

        Json r = desktop_self_update_envelope_locked();
        r["proposal"] = desktop_update_mgr_.state().proposal.to_json();
        r["test_exit_code"] = test_rc;
        r["test_elapsed_ms"] = test_ms;
        return r;
    }

    Json op_desktop_self_update_authorize(const Json& req) {
        std::string proposal_id = req.get_string("proposal_id");
        std::string auth_id = req.get_string("auth_request_id");
        std::string action = req.get_string("action", "reject");
        bool explicit_confirm = req.get_bool("explicit_system_confirm", false);
        bool via_project_policy = req.get_bool("via_project_policy", false);
        bool via_global_recommended = req.get_bool("via_global_recommended", false);
        std::string expected_diff_sha = req.get_string("diff_sha256");
        std::string fault_mode = req.get_string("fault_mode", "none");
        int64_t startup_timeout_ms = req.get_int("startup_timeout_ms", 15000);
        int64_t hang_timeout_ms = req.get_int("hang_timeout_ms", 15000);

        {
            std::lock_guard<std::mutex> lk(mu_);
            if (proposal_id.empty()) proposal_id = desktop_update_mgr_.state().proposal.proposal_id;
            std::string err;
            if (!desktop_update_mgr_.validate_separate_authorization(
                    proposal_id, auth_id, action, explicit_confirm,
                    via_project_policy, via_global_recommended,
                    expected_diff_sha, epoch_ms(), err)) {
                record_desktop_system_audit_locked(
                    "desktop_auth_blocked", "deny",
                    "com.sunfmin.agent.candidate (独立候选桌面通道)", err,
                    "authorize:" + action);
                Json r = error_resp("desktop_auth_denied", err);
                r["desktop_self_update"] = desktop_update_mgr_.state().to_json();
                return r;
            }
            if (action == "reject" || action == "cancel") {
                record_desktop_system_audit_locked(
                    action == "reject" ? "desktop_auth_reject" : "desktop_auth_cancel",
                    action == "reject" ? "deny" : "cancelled",
                    "com.sunfmin.agent.candidate (独立候选桌面通道)",
                    desktop_update_mgr_.state().proposal.auth_reason,
                    "authorize:" + action);
                return desktop_self_update_envelope_locked();
            }
            record_desktop_system_audit_locked(
                "desktop_auth_granted", "allow",
                "com.sunfmin.agent.candidate (独立候选桌面通道)",
                "用户已单独确认系统级桌面候选授权，开始设备端构建、签名校验与候选通道激活",
                "ohdesktop build-and-try " + proposal_id + " " + auth_id);
        }

        // Execute compliant candidate build, sign, manifest/signer check, install, and trial launch.
        // Hold desktop_update_in_progress_ so background watchdog never treats an active install tx as interrupted.
        desktop_update_in_progress_.store(true);
        std::string out;
        int64_t build_ms = 0;
        std::vector<std::string> args = {"build-and-try", proposal_id, auth_id};
        if (fault_mode == "crash" || fault_mode == "hang") args.push_back(fault_mode);
        int rc = run_ohdesktop(args, out, build_ms);
        desktop_update_in_progress_.store(false);

        std::lock_guard<std::mutex> lk(mu_);
        if (rc != 0) {
            desktop_update_mgr_.mark_build_failed(Redactor::redact(out));
            record_desktop_system_audit_locked(
                "desktop_candidate_build_failed", "deny",
                "com.sunfmin.agent.candidate",
                "候选桌面构建或校验失败，已拦截切换并保持稳定桌面运行",
                "ohdesktop build-and-try");
            Json r = error_resp("desktop_build_failed", "候选桌面构建或校验失败，已保持稳定桌面：" + Redactor::redact(out));
            r["build_elapsed_ms"] = build_ms;
            r["desktop_self_update"] = desktop_update_mgr_.state().to_json();
            return r;
        }

        std::string rel_id = parse_kv_line(out, "release_id");
        std::string ver_name = parse_kv_line(out, "version_name");
        std::string hap_sha = parse_kv_line(out, "hap_sha256");
        if (rel_id.empty()) rel_id = "rel-cand-0001";
        if (ver_name.empty()) ver_name = "1.0.1";
        desktop_update_mgr_.mark_trial_started(
            rel_id, ver_name, hap_sha, boot_id_, startup_timeout_ms, hang_timeout_ms);

        Json r = desktop_self_update_envelope_locked();
        r["build_elapsed_ms"] = build_ms;
        r["release_id"] = rel_id;
        r["version_name"] = ver_name;
        return r;
    }

    Json op_desktop_self_update_heartbeat(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string bundle = req.get_string("bundle", "com.sunfmin.agent.candidate");
        std::string rel = req.get_string("release_id");
        bool accepted = desktop_update_mgr_.record_heartbeat(bundle, rel, epoch_ms());
        Json r = desktop_self_update_envelope_locked();
        r["accepted"] = accepted;
        return r;
    }

    Json op_desktop_self_update_keep() {
        std::lock_guard<std::mutex> lk(mu_);
        std::string err;
        if (!desktop_update_mgr_.keep_candidate(err)) {
            Json r = error_resp("desktop_keep_failed", err);
            r["desktop_self_update"] = desktop_update_mgr_.state().to_json();
            return r;
        }
        record_desktop_system_audit_locked(
            "desktop_candidate_kept", "allow",
            "com.sunfmin.agent.candidate",
            "用户确认保留候选桌面版本；稳定版 com.sunfmin.agent 仍独立保留可回退",
            "desktop_self_update_keep");
        return desktop_self_update_envelope_locked();
    }

    Json op_desktop_self_update_rollback() {
        std::string out;
        int64_t ms = 0;
        if (::access(cfg_.ohdesktop_bin.c_str(), X_OK) == 0) {
            (void)run_ohdesktop({"rollback"}, out, ms);
        }
        std::lock_guard<std::mutex> lk(mu_);
        DesktopRecoveryEvent ev = desktop_update_mgr_.record_recovery(
            "manual_undo", "/data/tools/ohdesktop rollback", ms, false);
        record_desktop_system_audit_locked(
            "desktop_manual_undo", "revoked",
            "com.sunfmin.agent (稳定版)",
            "用户手动撤销候选桌面并恢复到稳定版，项目源码改动保留可查",
            ev.recovery_command);
        Json r = desktop_self_update_envelope_locked();
        r["recovery"] = ev.to_json();
        return r;
    }

    Json op_desktop_self_update_recover(const Json& req) {
        std::string reason = req.get_string("reason", "manual_rescue");
        bool no_launch = req.get_bool("no_launch", false);
        std::string out;
        int64_t ms = 0;
        if (::access(cfg_.ohdesktop_bin.c_str(), X_OK) == 0) {
            std::vector<std::string> args = {"recover", "--reason", reason};
            if (no_launch) args.push_back("--no-launch");
            (void)run_ohdesktop(args, out, ms);
        }
        std::lock_guard<std::mutex> lk(mu_);
        std::string to_bundle = parse_kv_line(out, "to_bundle");
        DesktopRecoveryEvent ev = desktop_update_mgr_.record_recovery(
            reason, "/data/tools/ohdesktop recover --reason " + reason, ms, false, to_bundle);
        record_desktop_system_audit_locked(
            "desktop_auto_recovery", "revoked",
            ev.to_bundle,
            "无需进入坏桌面即完成自动恢复（原因：" + reason + "）",
            ev.recovery_command);
        Json r = desktop_self_update_envelope_locked();
        r["recovery"] = ev.to_json();
        return r;
    }

    Json op_desktop_self_update_set_candidate_enabled(const Json& req) {
        bool enabled = req.get_bool("enabled", true);
        if (!enabled && ::access(cfg_.ohdesktop_bin.c_str(), X_OK) == 0) {
            std::string out;
            int64_t ms = 0;
            (void)run_ohdesktop({"disable-candidate"}, out, ms);
        } else if (enabled && ::access(cfg_.ohdesktop_bin.c_str(), X_OK) == 0) {
            std::string out;
            int64_t ms = 0;
            (void)run_ohdesktop({"enable-candidate"}, out, ms);
        }
        std::lock_guard<std::mutex> lk(mu_);
        desktop_update_mgr_.set_candidate_disabled(!enabled);
        return desktop_self_update_envelope_locked();
    }

    Json op_desktop_self_update_check_watchdog(const Json& req) {
        std::string trigger_reason;
        bool should_recover = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            int64_t now = req.get_int("now_ms", epoch_ms());
            std::string bid = req.get_string("boot_id", boot_id_);
            bool alive = req.get_bool("candidate_alive", candidate_process_is_alive());
            should_recover = desktop_update_mgr_.evaluate_watchdog(now, bid, alive, trigger_reason);
        }
        if (should_recover) {
            Json rec_req = Json::object();
            rec_req["reason"] = trigger_reason;
            rec_req["no_launch"] = req.get_bool("no_launch", false);
            Json r = op_desktop_self_update_recover(rec_req);
            r["triggered"] = true;
            r["trigger_reason"] = trigger_reason;
            return r;
        }
        std::lock_guard<std::mutex> lk(mu_);
        Json r = desktop_self_update_envelope_locked();
        r["triggered"] = false;
        return r;
    }

    // ---- Full-Stack Web Service Control, Logs & Browser Circle-to-Fix ----

    bool load_web_service_state(const std::string& project, Json& out) const {
        if (project.empty()) return false;
        std::string p = cfg_.dev_root + "/projects/" + project + "/app/service/state.json";
        if (!read_json_file(p, out)) return false;
        // Verify supervisor_pid is actually alive if state claims running.
        std::string st = out.get_string("status", "stopped");
        int64_t spid = out.get_int("supervisor_pid", 0);
        if ((st == "running" || st == "starting") && spid > 0 && ::kill(static_cast<pid_t>(spid), 0) != 0) {
            out["status"] = "stopped";
        }
        return true;
    }

    bool load_project_profile(const std::string& project, Json& out) const {
        if (project.empty()) return false;
        return read_json_file(cfg_.dev_root + "/projects/" + project + "/profile.json", out);
    }

    std::string resolve_web_project(const std::string& requested) const {
        if (!requested.empty()) return requested;
        std::ifstream in(cfg_.dev_root + "/runtime/active-web-preview");
        if (in) {
            std::string name;
            std::getline(in, name);
            name = trim(name);
            if (!name.empty()) return name;
        }
        for (const auto& p : scan_projects()) {
            if (p.has_web_service) return p.name;
        }
        return "";
    }

    int run_ohsvc(const std::vector<std::string>& args, std::string& output_out, int64_t& elapsed_ms_out) const {
        auto t0 = std::chrono::steady_clock::now();
        if (cfg_.ohsvc_bin.empty() || ::access(cfg_.ohsvc_bin.c_str(), X_OK) != 0) {
            output_out = "ohsvc not installed: " + cfg_.ohsvc_bin;
            elapsed_ms_out = 0;
            return 127;
        }
        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            output_out = "pipe failed";
            elapsed_ms_out = 0;
            return -1;
        }
        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            output_out = "fork failed";
            elapsed_ms_out = 0;
            return -1;
        }
        if (pid == 0) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            ::setenv("OHDEV_ROOT", cfg_.dev_root.c_str(), 1);
            std::vector<char*> cargv;
            cargv.push_back(const_cast<char*>(cfg_.ohsvc_bin.c_str()));
            for (const auto& a : args) cargv.push_back(const_cast<char*>(a.c_str()));
            cargv.push_back(nullptr);
            ::execv(cfg_.ohsvc_bin.c_str(), cargv.data());
            std::fprintf(stderr, "exec %s failed: %s\n", cfg_.ohsvc_bin.c_str(), std::strerror(errno));
            _exit(127);
        }
        ::close(pipefd[1]);
        output_out.clear();
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            if (output_out.size() < 65536) output_out.append(buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        auto t1 = std::chrono::steady_clock::now();
        elapsed_ms_out = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        output_out = Redactor::redact(output_out);
        if (WIFEXITED(st)) return WEXITSTATUS(st);
        if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
        return -1;
    }

    Json build_web_service_payload(const std::string& project, size_t tail_lines = 80) {
        Json r = Json::object();
        r["ok"] = true;
        r["project"] = project;
        r["handoff_enabled"] = handoff_enabled();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();

        Json svc = Json::object();
        if (!load_web_service_state(project, svc)) {
            svc["project"] = project;
            svc["status"] = "stopped";
            svc["url"] = "";
            svc["bind_host"] = "127.0.0.1";
            svc["exposed_externally"] = false;
            svc["preferred_port"] = 3000;
            svc["assigned_port"] = 0;
            svc["port_conflict_resolved"] = false;
            svc["last_error"] = "";
        }
        r["service"] = std::move(svc);

        Json prof;
        if (load_project_profile(project, prof)) {
            r["profile"] = std::move(prof);
        }

        std::string log_path = cfg_.dev_root + "/projects/" + project + "/app/service/service.log";
        r["logs_tail"] = WebServiceHelper::read_log_tail(log_path, tail_lines, 24576);

        std::string tid;
        {
            std::lock_guard<std::mutex> lk(mu_);
            tid = find_task_for_project_locked(project);
            r["task_id"] = tid;
            if (!tid.empty() && tasks_.count(tid)) {
                r["task"] = tasks_[tid].to_json();
            }
        }
        r["running_turn"] = is_task_running(tid);
        return r;
    }

    Json op_get_web_service(const Json& req) {
        std::string project = resolve_web_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_web_project", "未找到 Web 服务项目");
        size_t tail = static_cast<size_t>(std::max<int64_t>(10, std::min<int64_t>(200, req.get_int("tail", 80))));
        return build_web_service_payload(project, tail);
    }

    Json op_control_web_service(const Json& req, const std::string& action) {
        std::string project = resolve_web_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_web_project", "请指定要操作的 Web 服务项目");
        std::vector<std::string> args = {action, project};
        int64_t port = req.get_int("port", 0);
        if (port >= 1024 && port <= 65535 && (action == "start" || action == "restart")) {
            args.push_back("--port");
            args.push_back(std::to_string(port));
        }
        std::string out;
        int64_t ms = 0;
        int rc = run_ohsvc(args, out, ms);
        Json r = build_web_service_payload(project, 80);
        r["elapsed_ms"] = ms;
        r["command_output"] = out;
        if (rc != 0) {
            r["ok"] = false;
            r["error_code"] = "service_" + action + "_failed";
            r["error"] = "本地服务 " + action + " 失败（退出码 " + std::to_string(rc) + "）: " + out;
        }
        return r;
    }

    Json op_prepare_web_selection(const Json& req) {
        if (!handoff_enabled()) {
            return error_resp("handoff_disabled", "选区交接已停用；请先重新启用选区交接。");
        }
        std::string project = resolve_web_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_web_project", "未找到本地 Web 服务项目");
        ProjectInfo proj;
        if (!find_project_info(project, proj)) {
            return error_resp("project_not_found", "未找到项目工作区: " + project);
        }

        WebDomTarget dom;
        dom.url = req.get_string("url");
        dom.page_title = req.get_string("page_title");
        dom.tag = req.get_string("element_tag");
        dom.dom_id = req.get_string("element_id");
        dom.class_name = req.get_string("element_class");
        dom.text = req.get_string("element_text");
        dom.placeholder = req.get_string("element_placeholder");
        dom.selector = req.get_string("element_selector");
        dom.rect = RectI{
            static_cast<int>(req.get_int("x", 0)),
            static_cast<int>(req.get_int("y", 0)),
            static_cast<int>(req.get_int("w", 0)),
            static_cast<int>(req.get_int("h", 0)),
        };

        std::string repo_dir = repo_host_dir_for(proj);
        WebSourceMatch match = WebServiceHelper::locate_dom_source(repo_dir, dom);

        WebSelectionDraft draft;
        draft.draft_id = "wsel-" + fnv1a_hex(project + "|" + std::to_string(epoch_ms()) + "|" + dom.text);
        draft.project = project;
        draft.repo_path = (proj.repo_subdir == "." || proj.repo_subdir.empty())
                              ? "/workspace"
                              : ("/workspace/" + proj.repo_subdir);
        draft.target = dom;
        draft.match = match;
        draft.test_command = proj.default_test_cmd;
        draft.build_command = proj.build_cmd;
        draft.viewport_w = static_cast<int>(req.get_int("viewport_w", 1280));
        draft.viewport_h = static_cast<int>(req.get_int("viewport_h", 800));
        draft.orientation = (draft.viewport_w > draft.viewport_h) ? "landscape" : "portrait";
        draft.created_at = epoch_ms();

        {
            std::lock_guard<std::mutex> lk(mu_);
            draft.target_task_id = find_task_for_project_locked(project);
            if (draft.target_task_id.empty()) draft.target_task_id = project + "（发送时自动绑定任务）";
            std::ostringstream sum;
            sum << (draft.orientation == "landscape" ? "横屏" : "竖屏")
                << " (" << draft.viewport_w << "×" << draft.viewport_h << ") · Web 元素 <"
                << (dom.tag.empty() ? "el" : dom.tag) << ">";
            if (!dom.text.empty()) {
                std::string short_t = dom.text.substr(0, 32);
                sum << "「" << short_t << "」";
            }
            if (match.found) {
                sum << " (" << match.rel_file << ":" << match.line << ")";
            }
            draft.evidence_summary_zh = sum.str();

            if (web_drafts_.size() > 32) web_drafts_.erase(web_drafts_.begin());
            web_drafts_[draft.draft_id] = draft;
        }

        Json r = Json::object();
        r["ok"] = true;
        r["model_invoked"] = false;
        r["draft"] = draft.to_json();
        return r;
    }

    Json op_submit_web_selection_fix(const Json& req) {
        if (!handoff_enabled()) {
            return error_resp("handoff_disabled", "选区交接已停用，未向模型发送任何请求。");
        }
        std::string draft_id = req.get_string("draft_id");
        std::string instruction = trim(req.get_string("instruction"));
        std::string turn_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        if (draft_id.empty()) return error_resp("missing_draft", "缺少已确认的页面选区草稿");
        if (instruction.empty()) return error_resp("empty_instruction", "请输入修改指令");

        WebSelectionDraft draft;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = web_drafts_.find(draft_id);
            if (it == web_drafts_.end()) {
                return error_resp("draft_not_found", "页面选区草稿已取消或不存在，请重新圈选");
            }
            draft = it->second;
        }

        ProjectInfo proj;
        if (!find_project_info(draft.project, proj)) {
            return error_resp("project_not_found", "未找到项目工作区: " + draft.project);
        }

        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        std::string tid;
        std::string test_cmd = draft.test_command.empty() ? proj.default_test_cmd : draft.test_command;
        std::string build_cmd = draft.build_command.empty() ? proj.build_cmd : draft.build_command;
        std::string repo_subdir = proj.repo_subdir;
        std::string turn_id = "wsel-" + std::to_string(epoch_ms());
        std::string snap_dir;
        std::string repo_host_dir = repo_host_dir_for(proj);
        std::string grounded_prompt = WebServiceHelper::build_web_selection_prompt(
            draft.project, draft.repo_path, draft.target, draft.match, test_cmd, build_cmd, instruction);

        {
            std::lock_guard<std::mutex> lk(mu_);
            TaskState& task = ensure_task_for_project_locked(proj, auth);
            tid = task.task_id;
            if (is_task_running(tid)) {
                return error_resp("busy", "当前任务正在执行中，请等待完成或先点击停止");
            }
            if (!test_cmd.empty()) task.evidence.test_command = test_cmd;

            if (!turn_key.empty() && task.has_completed_side_effect(turn_key)) {
                web_drafts_.erase(draft_id);
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                return r;
            }

            if (!auth.configured) {
                task.status = "auth_required";
                task.last_error = auth.summary;
                task.active_handoff.trial_status = "failed";
                task.active_handoff.error_message = auth.summary;
                task.active_handoff.updated_at = epoch_ms();
                task.add_message("error", "需要配置 Codex 授权", auth.summary,
                                 "Not logged in. Run `codex login` or configure API key.", 1);
                store_.save(task);
                Json r = Json::object();
                r["ok"] = false;
                r["error_code"] = "auth_required";
                r["error"] = auth.summary;
                r["task"] = task.to_json();
                r["auth"] = auth.to_json();
                return r;
            }

            web_drafts_.erase(draft_id);
            snap_dir = store_.snapshot_dir(tid, turn_id);
            WorkspaceSnapshot::capture_pre_turn(repo_host_dir, snap_dir);

            SelectionHandoffRecord rec;
            rec.turn_id = turn_id;
            rec.draft_id = draft.draft_id;
            rec.instruction = instruction;
            rec.control_id = draft.target.dom_id.empty() ? draft.target.tag : draft.target.dom_id;
            rec.control_label = draft.target.text;
            rec.source_file = draft.match.found ? draft.match.rel_file : "";
            rec.source_line = draft.match.found ? draft.match.line : 0;
            rec.orientation = draft.orientation;
            rec.viewport_w = draft.viewport_w;
            rec.viewport_h = draft.viewport_h;
            rec.sel_x = draft.target.rect.x;
            rec.sel_y = draft.target.rect.y;
            rec.sel_w = draft.target.rect.w;
            rec.sel_h = draft.target.rect.h;
            rec.base_release = "web-live";
            rec.base_stable = "web-live";
            rec.trial_status = "running";
            rec.snapshot_dir = snap_dir;
            rec.updated_at = epoch_ms();
            task.active_handoff = rec;

            task.last_prompt = instruction;
            task.status = "running";
            task.last_error.clear();
            task.evidence.engine_version = auth.version;
            task.add_message("user", "浏览器圈选修复 · " + rec.control_id,
                             instruction + "\n[" + draft.evidence_summary_zh + "]");
            active_task_id_ = tid;
            store_.save(task);
        }

        auto worker = get_or_create_worker(tid);
        wait_idle(tid);
        worker->cancel_flag.store(false);
        worker->running.store(true);

        std::string step_key = turn_key.empty()
                                   ? ("wselturn:" + tid + ":" + fnv1a_hex(draft.draft_id + "|" + instruction))
                                   : turn_key;

        SelectionTurnCtx sel_ctx;
        sel_ctx.enabled = true;
        sel_ctx.is_web = true;
        sel_ctx.turn_id = turn_id;
        sel_ctx.snap_dir = snap_dir;
        sel_ctx.repo_host_dir = repo_host_dir;
        sel_ctx.web_build_cmd = build_cmd;

        {
            std::lock_guard<std::mutex> wlk(worker->mu);
            worker->thread = std::thread([this, worker, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                          step_key, model, sel_ctx]() {
                execute_turn_bg(worker, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                "", step_key, model, sel_ctx);
            });
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["running"] = true;
        r["step_key"] = step_key;
        r["turn_id"] = turn_id;
        r["task"] = tasks_[tid].to_json();
        r["auth"] = auth.to_json();
        return r;
    }

    Json op_keep_web_fix(const Json& req) {
        std::string project = resolve_web_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_web_project", "未找到 Web 服务项目");
        ProjectInfo proj;
        bool has_proj = find_project_info(project, proj);
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", find_task_for_project_locked(project));
        Json r = Json::object();
        r["ok"] = true;
        if (!tid.empty() && tasks_.count(tid)) {
            TaskState& task = tasks_[tid];
            task.active_handoff.trial_status = "kept";
            task.active_handoff.kept_release = task.active_handoff.candidate_release;
            task.active_handoff.updated_at = epoch_ms();
            task.handoff_history.push_back(task.active_handoff);
            task.add_message("progress", "已保留本次 Web 修改",
                             "工作区代码、锁文件与持久化数据均已保留。");
            if (has_proj) refresh_git_evidence(task, proj);
            store_.save(task);
            r["task"] = task.to_json();
        }
        return r;
    }

    Json op_rollback_web_fix(const Json& req) {
        std::string project = resolve_web_project(req.get_string("project"));
        if (project.empty()) return error_resp("no_web_project", "未找到 Web 服务项目");
        ProjectInfo proj;
        if (!find_project_info(project, proj)) {
            return error_resp("project_not_found", "未找到项目: " + project);
        }

        std::string snap_dir;
        std::string tid;
        {
            std::lock_guard<std::mutex> lk(mu_);
            tid = req.get_string("task_id", find_task_for_project_locked(project));
            if (!tid.empty() && tasks_.count(tid)) {
                snap_dir = tasks_[tid].active_handoff.snapshot_dir;
            }
        }

        std::vector<std::string> restored, manual;
        if (!snap_dir.empty()) {
            WorkspaceSnapshot::rollback_turn_safely(repo_host_dir_for(proj), snap_dir, restored, manual);
        }

        std::string build_out;
        int64_t build_ms = 0;
        int build_rc = 0;
        if (!proj.build_cmd.empty()) {
            build_rc = run_in_project(proj.name, proj.workspace_host_path, proj.repo_subdir,
                                      "", "", tid, {"/bin/sh", "-c", proj.build_cmd},
                                      build_out, build_ms, false);
        }
        std::string svc_out;
        int64_t svc_ms = 0;
        int svc_rc = run_ohsvc({"restart", proj.name}, svc_out, svc_ms);

        std::lock_guard<std::mutex> lk(mu_);
        if (!tid.empty() && tasks_.count(tid)) {
            TaskState& task = tasks_[tid];
            task.active_handoff.trial_status = "rolled_back";
            task.active_handoff.updated_at = epoch_ms();
            task.handoff_history.push_back(task.active_handoff);
            std::string msg = "已撤回本次 Web 修改并重跑本地服务，持久化数据与锁文件完整保留。";
            if (!restored.empty()) {
                msg += " 已还原 " + std::to_string(restored.size()) + " 个文件。";
            }
            if (!manual.empty()) {
                msg += " 保留人工修改 " + std::to_string(manual.size()) + " 个文件。";
            }
            task.add_message("progress", "已撤回 Web 修改并重启服务", msg);
            refresh_git_evidence(task, proj);
            store_.save(task);
        }

        Json r = Json::object();
        r["ok"] = (build_rc == 0 && svc_rc == 0);
        r["build_exit_code"] = build_rc;
        r["service_exit_code"] = svc_rc;
        r["elapsed_ms"] = build_ms + svc_ms;
        Json rf = Json::array();
        for (const auto& f : restored) rf.push_back(f);
        r["restored_files"] = std::move(rf);
        Json pm = Json::array();
        for (const auto& f : manual) pm.push_back(f);
        r["preserved_manual_files"] = std::move(pm);
        Json svc_st;
        if (load_web_service_state(project, svc_st)) r["service"] = std::move(svc_st);
        if (!tid.empty() && tasks_.count(tid)) r["task"] = tasks_[tid].to_json();
        return r;
    }
};

}  // namespace ohagent

#endif

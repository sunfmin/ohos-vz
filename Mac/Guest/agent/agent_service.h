#ifndef OHAGENT_SERVICE_H
#define OHAGENT_SERVICE_H

#include "agent_policy.h"
#include "codex_adapter.h"
#include "json.h"
#include "redactor.h"
#include "selection_handoff.h"
#include "task_store.h"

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
    std::string codex_bin = "/opt/codex/bin/codex";
    bool direct_exec = false;  // true only in offline host tests
};

struct SelectionTurnCtx {
    bool enabled = false;
    SelectionDraft draft;
    std::string turn_id;
    std::string snap_dir;
    std::string repo_host_dir;
};

class AgentService {
public:
    explicit AgentService(ServiceConfig cfg, std::unique_ptr<EngineAdapter> engine = nullptr)
        : cfg_(std::move(cfg)),
          store_(cfg_.state_dir),
          engine_(engine ? std::move(engine)
                         : std::make_unique<CodexAdapter>(cfg_.ohdev_enter_bin, cfg_.codex_bin)) {
        ensure_dir_recursive(cfg_.state_dir, 0755);
        ensure_dir_recursive(cfg_.auth_dir, 0700);
        ::chmod(cfg_.auth_dir.c_str(), 0700);
        auto loaded = store_.load_all();
        for (auto& t : loaded) {
            t.recover_after_restart();
            store_.save(t);
            tasks_[t.task_id] = std::move(t);
        }
    }

    ~AgentService() {
        stop_active_worker();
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
        if (op == "create_task") return op_create_task(req);
        if (op == "get_task") return op_get_task(req);
        if (op == "poll_events") return op_poll_events(req);
        if (op == "send_prompt") return op_send_prompt(req);
        if (op == "stop_turn") return op_stop_turn(req);
        if (op == "retry_turn" || op == "resume_turn") return op_retry_turn(req);
        if (op == "compact_context") return op_compact_context(req);
        if (op == "check_policy") return op_check_policy(req);
        if (op == "resolve_confirmation") return op_resolve_confirmation(req);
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
        return error_resp("unknown_op", "未知请求操作: " + op);
    }

    void wait_idle() {
        std::thread to_join;
        {
            std::lock_guard<std::mutex> lk(worker_mu_);
            if (worker_.joinable()) to_join = std::move(worker_);
        }
        if (to_join.joinable()) to_join.join();
    }

private:
    ServiceConfig cfg_;
    TaskStore store_;
    std::unique_ptr<EngineAdapter> engine_;
    std::mutex mu_;
    std::map<std::string, TaskState> tasks_;
    std::map<std::string, SelectionDraft> drafts_;
    std::string active_task_id_;
    int64_t cancelled_selections_ = 0;

    std::mutex worker_mu_;
    std::thread worker_;
    std::atomic<bool> worker_running_{false};
    std::atomic<pid_t> active_pgid_{-1};
    std::atomic<bool> cancel_flag_{false};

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

    void stop_active_worker() {
        cancel_flag_.store(true);
        pid_t pgid = active_pgid_.load();
        if (pgid > 0) {
            ::kill(-pgid, SIGTERM);
            for (int i = 0; i < 20; ++i) {
                if (active_pgid_.load() <= 0) break;
                ::usleep(50000);
            }
            pgid = active_pgid_.load();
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

    int run_in_project(const std::string& project,
                       const std::string& host_workspace,
                       const std::string& repo_subdir,
                       const std::string& policy_file,
                       const std::string& audit_file,
                       const std::string& task_id,
                       const std::vector<std::string>& cmd_argv,
                       std::string& output_out,
                       int64_t& elapsed_ms_out,
                       bool guarded = true) const {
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

        if (!cfg_.direct_exec) {
            argv.push_back(cfg_.ohdev_enter_bin);
            argv.push_back("--project");
            argv.push_back(project);
            if (!policy_file.empty()) {
                argv.push_back("--policy");
                argv.push_back(policy_file);
            }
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
            argv.push_back("/bin/sh");
            argv.push_back("-c");
            std::string script = "cd '" + work_dir + "' && exec \"$@\"";
            argv.push_back(script);
            argv.push_back("_");
            for (const auto& a : cmd_argv) argv.push_back(a);
        } else {
            argv = cmd_argv;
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
                if (!policy_file.empty()) ::setenv("OHDEV_POLICY", policy_file.c_str(), 1);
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
        if (is_file(repo_dir + "/build.zig")) {
            info.default_test_cmd = "zig build test";
        } else if (is_file(repo_dir + "/Makefile")) {
            info.default_test_cmd = "make test";
        } else if (is_file(repo_dir + "/test.sh")) {
            info.default_test_cmd = "sh test.sh";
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
        std::string out;
        int64_t ms = 0;
        if (run_in_project(task.project, proj.workspace_host_path, task.repo_name,
                           "", "", task.task_id, {"git", "rev-parse", "--abbrev-ref", "HEAD"},
                           out, ms, false) == 0) {
            std::string b = trim(out);
            if (!b.empty()) {
                task.branch = b;
                task.policy.branch = b;
            }
        }
        if (run_in_project(task.project, proj.workspace_host_path, task.repo_name,
                           "", "", task.task_id, {"git", "diff"}, out, ms, false) == 0) {
            task.evidence.git_diff = out;
        }
        if (run_in_project(task.project, proj.workspace_host_path, task.repo_name,
                           "", "", task.task_id, {"git", "status", "--short"}, out, ms, false) == 0) {
            task.evidence.git_status = out;
        }
    }

    void ingest_audit_file(TaskState& task) const {
        std::string ap = store_.audit_path(task.task_id);
        std::ifstream in(ap);
        if (!in) return;
        std::string line;
        size_t seen = 0;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            ++seen;
            if (seen <= task.audit_log.size()) continue;
            Json j;
            if (!Json::parse(line, j) || !j.is_object()) continue;
            task.audit_log.push_back(j);
            std::string eff = j.get_string("effect");
            if (eff == "deny") {
                task.add_message("policy", "策略已拦截",
                                 "[" + j.get_string("category_zh") + "] " + j.get_string("reason"),
                                 j.get_string("command"), 126);
            } else if (eff == "ask") {
                task.add_pending_confirmation(j.get_string("category"),
                                              j.get_string("category_zh"),
                                              j.get_string("command"),
                                              j.get_string("reason"));
                task.add_message("policy", "操作等待确认",
                                 "[" + j.get_string("category_zh") + "] " + j.get_string("reason"),
                                 j.get_string("command"), 125);
            }
        }
    }

    Json op_get_overview() {
        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["active_task_id"] = active_task_id_;
        Json projs = Json::array();
        for (const auto& p : scan_projects()) {
            Json pj = Json::object();
            pj["name"] = p.name;
            pj["uid"] = p.uid;
            pj["repo_subdir"] = p.repo_subdir;
            pj["branch"] = p.branch;
            pj["head_commit"] = p.head_commit;
            pj["default_test_cmd"] = p.default_test_cmd;
            projs.push_back(std::move(pj));
        }
        r["projects"] = std::move(projs);
        Json tlist = Json::array();
        for (const auto& kv : tasks_) {
            const auto& t = kv.second;
            Json tj = Json::object();
            tj["task_id"] = t.task_id;
            tj["title"] = t.title;
            tj["project"] = t.project;
            tj["repo_name"] = t.repo_name;
            tj["branch"] = t.branch;
            tj["status"] = t.status;
            tj["updated_at"] = t.updated_at;
            tlist.push_back(std::move(tj));
        }
        r["tasks"] = std::move(tlist);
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

        TaskState task;
        task.task_id = task_id;
        task.title = req.get_string("title", project + " 修复任务");
        task.project = found.name;
        task.repo_name = repo_subdir;
        task.branch = found.branch;
        task.base_commit = found.head_commit;
        task.status = "idle";
        task.created_at = epoch_ms();
        task.updated_at = task.created_at;

        std::string ws_root = cfg_.direct_exec ? found.workspace_host_path : "/workspace";
        task.policy = PolicyConfig::default_for(found.name, task.task_id, ws_root, found.branch);

        struct utsname u {};
        std::string arch = (::uname(&u) == 0) ? u.machine : "aarch64";
        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);

        task.evidence.test_command = test_cmd;
        task.evidence.device_uid = found.uid;
        task.evidence.device_arch = arch;
        task.evidence.workspace_path = (repo_subdir == ".") ? ws_root : (ws_root + "/" + repo_subdir);
        task.evidence.engine_name = engine_->engine_name();
        task.evidence.engine_version = auth.version;

        task.add_message("progress", "任务已绑定项目副本",
                         "项目 " + found.name + "（分支 " + found.branch + "，uid=" +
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
        int rc = run_in_project(task.project, proj.workspace_host_path, task.repo_name,
                                store_.policy_path(task.task_id), store_.audit_path(task.task_id),
                                task.task_id, {"/bin/sh", "-c", task.evidence.test_command},
                                out, ms, true);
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
        std::string tid = req.get_string("task_id", active_task_id_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = it->second.to_json();
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();
        r["running"] = worker_running_.load();
        return r;
    }

    Json op_poll_events(const Json& req) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string tid = req.get_string("task_id", active_task_id_);
        int64_t since = req.get_int("since_seq", 0);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        Json r = Json::object();
        r["ok"] = true;
        r["status"] = it->second.status;
        r["running"] = worker_running_.load();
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
        return r;
    }

    Json start_turn_common(const std::string& tid, const std::string& prompt,
                           const std::string& turn_key, bool is_retry, const std::string& model) {
        if (worker_running_.load()) {
            return error_resp("busy", "当前任务正在执行中，请等待或先点击停止");
        }
        auto auth = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec);
        ProjectInfo proj;
        bool proj_found = false;
        std::string resume_tid;
        std::string test_cmd;
        std::string repo_subdir;
        std::string effective_prompt = prompt;

        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;

            // Check if this exact side-effect turn already completed (idempotency guard!).
            if (!turn_key.empty() && task.has_completed_side_effect(turn_key)) {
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

            for (const auto& p : scan_projects()) {
                if (p.name == task.project) {
                    proj = p;
                    proj_found = true;
                    break;
                }
            }
            if (!proj_found) return error_resp("project_not_found", "项目目录不可用: " + task.project);

            if (effective_prompt.empty()) effective_prompt = task.last_prompt;
            if (effective_prompt.empty()) return error_resp("empty_prompt", "请输入中文指令");

            task.last_prompt = effective_prompt;
            task.status = "running";
            task.last_error.clear();
            task.evidence.engine_version = auth.version;
            if (!is_retry) {
                task.add_message("user", "开发者指令", effective_prompt);
            } else {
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
            active_task_id_ = tid;
            store_.save(task);
        }

        // Clean up previous finished thread handle if any.
        wait_idle();

        cancel_flag_.store(false);
        worker_running_.store(true);

        std::string step_key = turn_key.empty()
                                   ? ("turn:" + tid + ":" + fnv1a_hex(effective_prompt + "|" + std::to_string(epoch_ms())))
                                   : turn_key;

        {
            std::lock_guard<std::mutex> lk(worker_mu_);
            worker_ = std::thread([this, tid, proj, repo_subdir, test_cmd, effective_prompt,
                                   resume_tid, step_key, model]() {
                execute_turn_bg(tid, proj, repo_subdir, test_cmd, effective_prompt,
                                resume_tid, step_key, model);
            });
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["running"] = true;
        r["step_key"] = step_key;
        r["task"] = tasks_[tid].to_json();
        r["auth"] = auth.to_json();
        return r;
    }

    void execute_turn_bg(const std::string& tid,
                         const ProjectInfo& proj,
                         const std::string& repo_subdir,
                         const std::string& test_cmd,
                         const std::string& prompt,
                         const std::string& resume_tid,
                         const std::string& step_key,
                         const std::string& model,
                         SelectionTurnCtx sel_ctx = SelectionTurnCtx{}) {
        // 1. Run baseline test if configured and never run yet (skip baseline in selection mode
        //    to avoid slowing down interactive circle-to-fix when stable is already running).
        if (!sel_ctx.enabled) {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it != tasks_.end() && !test_cmd.empty() &&
                it->second.evidence.baseline_exit_code < 0) {
                run_baseline_test_locked(it->second, proj);
                store_.save(it->second);
            }
        }

        // 2. Idempotent reservation of the Codex modification turn.
        bool skip_turn = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) {
                worker_running_.store(false);
                return;
            }
            it->second.begin_step(step_key, "model_turn", "Codex 本地分析与修复", "codex exec",
                                  true, skip_turn);
            store_.save(it->second);
        }

        if (!skip_turn) {
            EngineTurnRequest er;
            er.project = proj.name;
            er.task_id = tid;
            er.workspace_host_path = proj.workspace_host_path;
            er.repo_subdir = repo_subdir;
            er.policy_file = store_.policy_path(tid);
            er.audit_file = store_.audit_path(tid);
            er.auth_dir = cfg_.auth_dir;
            er.prompt = prompt;
            er.resume_thread_id = resume_tid;
            er.model = model;
            er.direct_exec = cfg_.direct_exec;

            auto result = engine_->run_turn(
                er, active_pgid_, cancel_flag_,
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
                worker_running_.store(false);
                return;
            }
            TaskState& task = it->second;
            if (!result.thread_id.empty()) task.evidence.codex_thread_id = result.thread_id;
            task.evidence.elapsed_ms += result.elapsed_ms;
            ingest_audit_file(task);
            refresh_git_evidence(task, proj);

            if (!result.ok) {
                std::string st = result.cancelled     ? "cancelled"
                               : result.auth_missing  ? "auth_required"
                               : result.disconnected  ? "disconnected"
                                                      : "failed";
                task.fail_step(step_key, st, result.exit_code, result.raw_error, result.elapsed_ms);
                task.status = st;
                task.last_error = result.raw_error;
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
                store_.save(task);
                worker_running_.store(false);
                return;
            }
            task.complete_step(step_key, 0, result.assistant_text, result.elapsed_ms);
            store_.save(task);
        }

        // 3. Independent post-fix test verification on device (outside model text, real exit code!).
        int verify_rc = 0;
        if (!test_cmd.empty() && !cancel_flag_.load()) {
            std::string verify_key = "verify:" + step_key + ":" + test_cmd;
            bool skip_verify = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = tasks_.find(tid);
                if (it != tasks_.end()) {
                    it->second.begin_step(verify_key, "verify_test", "运行修复后验收测试", test_cmd,
                                          false, skip_verify);
                    store_.save(it->second);
                }
            }
            if (!skip_verify) {
                std::string out;
                int64_t ms = 0;
                int rc = run_in_project(proj.name, proj.workspace_host_path, repo_subdir,
                                        store_.policy_path(tid), store_.audit_path(tid), tid,
                                        {"/bin/sh", "-c", test_cmd}, out, ms, true);
                verify_rc = rc;
                std::lock_guard<std::mutex> lk(mu_);
                auto it = tasks_.find(tid);
                if (it != tasks_.end()) {
                    TaskState& task = it->second;
                    task.evidence.final_exit_code = rc;
                    task.evidence.final_output = out;
                    task.evidence.commands_run += 1;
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
                    store_.save(task);
                }
            }
        } else {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it != tasks_.end()) {
                TaskState& task = it->second;
                refresh_git_evidence(task, proj);
                ingest_audit_file(task);
                task.status = (task.count_pending_confirmations() > 0) ? "waiting_confirm" : "completed";
                store_.save(task);
            }
        }

        // 4. Selection handoff mode: finalize snapshot, re-verify version freshness, and stage candidate trial via ohapp try.
        if (sel_ctx.enabled && !cancel_flag_.load() && verify_rc == 0) {
            if (!sel_ctx.snap_dir.empty() && !sel_ctx.repo_host_dir.empty()) {
                WorkspaceSnapshot::finalize_post_turn(sel_ctx.repo_host_dir, sel_ctx.snap_dir);
            }

            // Re-check version freshness before building/activating candidate so stale edits never replace stable.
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
                    task.last_error = stale_reason.empty() ? "应用版本已变化，取消候选构建，稳定版未替换。" : stale_reason;
                    task.active_handoff.trial_status = "stale_version";
                    task.active_handoff.error_message = task.last_error;
                    task.active_handoff.updated_at = epoch_ms();
                    task.add_message("error", "版本已过期，取消候选构建", task.last_error);
                    store_.save(task);
                }
                worker_running_.store(false);
                return;
            }

            std::string try_key = "ohapp_try:" + step_key;
            bool skip_try = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = tasks_.find(tid);
                if (it != tasks_.end()) {
                    TaskState& task = it->second;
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

        worker_running_.store(false);
    }

    Json op_send_prompt(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string prompt = req.get_string("prompt");
        std::string turn_key = req.get_string("idempotency_key");
        std::string model = req.get_string("model");
        return start_turn_common(tid, prompt, turn_key, false, model);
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
        cancel_flag_.store(true);
        pid_t pgid = active_pgid_.load();
        if (pgid > 0) ::kill(-pgid, SIGTERM);
        wait_idle();

        std::lock_guard<std::mutex> lk(mu_);
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        if (it->second.status == "running") {
            it->second.status = "cancelled";
            it->second.last_error = "用户已停止当前执行";
            store_.save(it->second);
        }
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = it->second.to_json();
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
        auto it = tasks_.find(tid);
        if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
        TaskState& task = it->second;
        auto decision = SharedPolicyEvaluator::evaluate_command(task.policy, cmd,
                                                                task.evidence.workspace_path);
        Json audit = decision.to_audit_json(task.project, task.task_id, epoch_ms());
        task.audit_log.push_back(audit);
        if (decision.effect == PolicyEffect::Ask) {
            task.add_pending_confirmation(category_name(decision.category),
                                          category_label_zh(decision.category),
                                          decision.sanitized_command,
                                          decision.reason);
            task.status = "waiting_confirm";
            task.add_message("policy", "等待人工确认", decision.reason, decision.sanitized_command, 125);
        } else if (decision.effect == PolicyEffect::Deny) {
            task.add_message("policy", "策略阻止越权操作", decision.reason, decision.sanitized_command, 126);
        }
        store_.save(task);
        Json r = Json::object();
        r["ok"] = true;
        r["decision"] = audit;
        r["task"] = task.to_json();
        return r;
    }

    Json op_resolve_confirmation(const Json& req) {
        std::string tid = req.get_string("task_id", active_task_id_);
        std::string cid = req.get_string("confirmation_id");
        std::string action = req.get_string("action", "reject");  // approve_once | reject

        ProjectInfo proj;
        std::string cmd_to_run;
        std::string exec_key;
        std::string repo_subdir;
        bool should_exec = false;

        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tasks_.find(tid);
            if (it == tasks_.end()) return error_resp("task_not_found", "未找到任务: " + tid);
            TaskState& task = it->second;
            PendingConfirmation* target = nullptr;
            for (auto& c : task.pending_confirmations) {
                if (c.id == cid) {
                    target = &c;
                    break;
                }
            }
            if (!target) return error_resp("confirmation_not_found", "未找到待确认项: " + cid);
            if (target->status != "pending") {
                Json r = Json::object();
                r["ok"] = true;
                r["skipped_duplicate"] = true;
                r["task"] = task.to_json();
                return r;
            }
            if (action == "approve_once") {
                target->status = "approved";
                exec_key = "confirm_exec:" + target->idempotency_key;
                if (!task.has_completed_side_effect(exec_key)) {
                    cmd_to_run = target->command;
                    repo_subdir = task.repo_name;
                    should_exec = true;
                }
            } else {
                target->status = "rejected";
                task.add_message("policy", "已拒绝待确认操作", target->command);
                if (task.count_pending_confirmations() == 0 && task.status == "waiting_confirm") {
                    task.status = "idle";
                }
            }
            store_.save(task);
            if (should_exec) {
                for (const auto& p : scan_projects()) {
                    if (p.name == task.project) {
                        proj = p;
                        break;
                    }
                }
            }
        }

        if (should_exec && !proj.name.empty()) {
            bool skip = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                tasks_[tid].begin_step(exec_key, "confirm_action", "执行已确认操作", cmd_to_run,
                                       true, skip);
                store_.save(tasks_[tid]);
            }
            if (!skip) {
                std::string out;
                int64_t ms = 0;
                int rc = run_in_project(proj.name, proj.workspace_host_path, repo_subdir,
                                        "", "", tid, {"/bin/sh", "-c", cmd_to_run}, out, ms, false);
                std::lock_guard<std::mutex> lk(mu_);
                TaskState& task = tasks_[tid];
                task.complete_step(exec_key, rc, out, ms);
                task.add_message("command", "已确认执行: " + cmd_to_run, out, rc == 0 ? "" : out, rc);
                refresh_git_evidence(task, proj);
                if (task.count_pending_confirmations() == 0 && task.status == "waiting_confirm") {
                    task.status = (rc == 0) ? "completed" : "failed";
                }
                store_.save(task);
            }
        }

        std::lock_guard<std::mutex> lk(mu_);
        Json r = Json::object();
        r["ok"] = true;
        r["task"] = tasks_[tid].to_json();
        return r;
    }

    Json op_auth_status() {
        Json r = Json::object();
        r["ok"] = true;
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
        task.policy = PolicyConfig::default_for(found.name, task.task_id, ws_root, found.branch);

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
        r["running"] = worker_running_.load();
        r["cancelled_selections"] = cancelled_selections_;
        r["auth"] = engine_->check_auth(cfg_.auth_dir, cfg_.direct_exec).to_json();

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
        if (worker_running_.load()) {
            return error_resp("busy", "当前任务正在执行中，请等待完成或先点击停止");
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

        wait_idle();
        cancel_flag_.store(false);
        worker_running_.store(true);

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
            std::lock_guard<std::mutex> lk(worker_mu_);
            worker_ = std::thread([this, tid, proj, repo_subdir, test_cmd, grounded_prompt,
                                   resume_tid, step_key, model, sel_ctx]() {
                execute_turn_bg(tid, proj, repo_subdir, test_cmd, grounded_prompt,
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
};

}  // namespace ohagent

#endif

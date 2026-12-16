#ifndef OHAGENT_SERVICE_H
#define OHAGENT_SERVICE_H

#include "agent_policy.h"
#include "codex_adapter.h"
#include "json.h"
#include "redactor.h"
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
    std::string codex_bin = "/opt/codex/bin/codex";
    bool direct_exec = false;  // true only in offline host tests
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
    std::string active_task_id_;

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
                         const std::string& model) {
        // 1. Run baseline test if configured and never run yet.
        {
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
                    task.status = (task.count_pending_confirmations() > 0) ? "waiting_confirm"
                                : (rc == 0 ? "completed" : "failed");
                    if (rc != 0) {
                        task.last_error = "修复后测试仍失败（退出码 " + std::to_string(rc) + "）";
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
};

}  // namespace ohagent

#endif

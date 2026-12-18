#ifndef OHAGENT_CODEX_ADAPTER_H
#define OHAGENT_CODEX_ADAPTER_H

#include "json.h"
#include "redactor.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct AuthStatus {
    bool configured = false;
    std::string method;   // chatgpt | api_key | none
    std::string summary;  // Safe human-readable Chinese summary, never contains raw secrets
    std::string engine = "codex";
    std::string version;

    Json to_json() const {
        Json j = Json::object();
        j["configured"] = configured;
        j["method"] = method;
        j["summary"] = Redactor::redact(summary);
        j["engine"] = engine;
        j["version"] = version;
        return j;
    }
};

struct EngineEvent {
    std::string type;        // thread | status | reasoning | message | command_start | command_done | file_change | error | turn_done
    std::string thread_id;
    std::string title;
    std::string text;
    std::string command;
    std::string raw_error;
    int exit_code = -1;
};

struct EngineTurnRequest {
    std::string project;
    std::string task_id;
    std::string task_copy_id;
    std::string workspace_host_path;
    std::string repo_subdir;   // relative subdir inside workspace (e.g. "zig-math" or ".")
    std::string policy_file;
    std::string policy_dir;
    std::string audit_file;
    std::string auth_dir;
    std::string evidence_image_path;  // optional user-confirmed cropped region PNG
    std::string prompt;
    std::string resume_thread_id;
    std::string model;
    bool direct_exec = false;  // true only in offline macOS host unit tests with stand-in
};

struct EngineTurnResult {
    bool ok = false;
    bool cancelled = false;
    bool auth_missing = false;
    bool disconnected = false;
    int exit_code = -1;
    std::string thread_id;
    std::string assistant_text;
    std::string raw_error;
    int64_t elapsed_ms = 0;
};

// Swappable engine boundary: Codex is the first implementation; future engines
// implement this interface without changing the task state machine or ArkUI protocol.
class EngineAdapter {
public:
    virtual ~EngineAdapter() = default;
    virtual std::string engine_name() const = 0;
    virtual AuthStatus check_auth(const std::string& auth_dir, bool direct_exec) const = 0;
    virtual EngineTurnResult run_turn(const EngineTurnRequest& req,
                                      std::atomic<pid_t>& active_pgid,
                                      std::atomic<bool>& cancel_flag,
                                      const std::function<void(const EngineEvent&)>& on_event) const = 0;
};

class CodexAdapter : public EngineAdapter {
public:
    explicit CodexAdapter(std::string ohdev_enter_bin = "/data/dev/runtime/bin/ohdev-enter",
                          std::string codex_bin = "/opt/codex/bin/codex")
        : ohdev_enter_bin_(std::move(ohdev_enter_bin)), codex_bin_(std::move(codex_bin)) {}

    std::string engine_name() const override { return "codex"; }

    static bool parse_codex_jsonl_line(const std::string& line, EngineEvent& ev) {
        Json j;
        if (!Json::parse(line, j) || !j.is_object()) return false;
        std::string type = j.get_string("type");
        if (type == "thread.started") {
            ev.type = "thread";
            ev.thread_id = j.get_string("thread_id");
            ev.title = "Codex 会话已建立";
            ev.text = "会话 ID: " + ev.thread_id;
            return true;
        }
        if (type == "turn.started") {
            ev.type = "status";
            ev.title = "模型开始推理";
            ev.text = "Codex 正在设备工作区分析仓库与问题…";
            return true;
        }
        if (type == "turn.completed") {
            ev.type = "turn_done";
            ev.title = "本轮执行完成";
            return true;
        }
        if (type == "turn.failed" || type == "error") {
            ev.type = "error";
            ev.title = "模型执行失败";
            std::string msg = j.get_string("message");
            if (msg.empty()) {
                if (const Json* err = j.get("error")) {
                    msg = err->get_string("message", err->dump());
                }
            }
            ev.raw_error = Redactor::redact(msg.empty() ? line : msg);
            ev.text = ev.raw_error;
            return true;
        }
        if (type == "item.started" || type == "item.updated" || type == "item.completed") {
            const Json* item = j.get("item");
            if (!item || !item->is_object()) return false;
            std::string itype = item->get_string("type");
            if (itype == "agent_message") {
                ev.type = "message";
                ev.title = "Codex 回复";
                ev.text = Redactor::redact(item->get_string("text"));
                return !ev.text.empty();
            }
            if (itype == "reasoning") {
                ev.type = "reasoning";
                ev.title = "思考进展";
                ev.text = Redactor::redact(item->get_string("text"));
                return !ev.text.empty();
            }
            if (itype == "command_execution") {
                ev.command = Redactor::redact(item->get_string("command"));
                std::string out = Redactor::redact(item->get_string("aggregated_output"));
                int code = static_cast<int>(item->get_int("exit_code", -1));
                if (type == "item.started") {
                    ev.type = "command_start";
                    ev.title = "执行设备命令";
                    ev.text = ev.command;
                } else {
                    ev.type = "command_done";
                    ev.title = "命令执行结果";
                    ev.exit_code = code;
                    ev.text = out;
                    if (code != 0) ev.raw_error = out;
                }
                return true;
            }
            if (itype == "file_change") {
                ev.type = "file_change";
                ev.title = "修改项目文件";
                std::string summary;
                if (const Json* changes = item->get("changes")) {
                    for (const auto& ch : changes->as_array()) {
                        if (!summary.empty()) summary += ", ";
                        summary += ch.get_string("kind", "edit") + " " + ch.get_string("path");
                    }
                }
                ev.text = summary.empty() ? "已更新工作区文件" : summary;
                return true;
            }
        }
        return false;
    }

    static bool is_auth_error_text(const std::string& text) {
        return text.find("Not logged in") != std::string::npos ||
               text.find("invalid_api_key") != std::string::npos ||
               text.find("401 Unauthorized") != std::string::npos ||
               text.find("CODEX_API_KEY") != std::string::npos ||
               text.find("Missing bearer") != std::string::npos;
    }

    static bool is_network_error_text(const std::string& text) {
        return text.find("Connection refused") != std::string::npos ||
               text.find("error sending request") != std::string::npos ||
               text.find("stream disconnected") != std::string::npos ||
               text.find("dns error") != std::string::npos ||
               text.find("failed to lookup address") != std::string::npos ||
               text.find("Name or service not known") != std::string::npos ||
               text.find("Temporary failure in name resolution") != std::string::npos ||
               text.find("Could not resolve host") != std::string::npos ||
               text.find("No route to host") != std::string::npos ||
               text.find("Network is unreachable") != std::string::npos ||
               text.find("os error 101") != std::string::npos ||
               text.find("os error -3") != std::string::npos ||
               text.find("EAI_AGAIN") != std::string::npos ||
               text.find("timed out") != std::string::npos ||
               text.find("network_drop") != std::string::npos;
    }

    std::string detect_version(bool direct_exec) const {
        std::vector<std::string> argv;
        if (direct_exec) {
            argv = {codex_bin_, "--version"};
        } else if (::access("/data/dev/runtime/codex/bin/codex", X_OK) == 0) {
            argv = {"/data/dev/runtime/codex/bin/codex", "--version"};
        } else {
            return "codex-cli 0.177.4";
        }
        std::string out;
        int rc = run_capture(argv, {{"TMPDIR", "/data/local/tmp"}}, out);
        if (rc == 0 && !out.empty()) {
            std::istringstream iss(out);
            std::string line;
            std::string first_non_empty;
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                if (first_non_empty.empty()) first_non_empty = line;
                if (line.rfind("codex-cli", 0) == 0) return line;
            }
            if (!first_non_empty.empty()) return first_non_empty;
        }
        return "codex-cli (unavailable)";
    }

    AuthStatus check_auth(const std::string& auth_dir, bool direct_exec) const override {
        AuthStatus st;
        st.engine = "codex";
        st.version = detect_version(direct_exec);
        std::string auth_file = auth_dir + "/auth.json";
        std::ifstream in(auth_file);
        if (!in) {
            st.configured = false;
            st.method = "none";
            st.summary = "未检测到可用 Codex 授权，请点击“配置授权”完成设备登录或粘贴 API Key。";
            return st;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        Json j;
        if (!Json::parse(ss.str(), j) || !j.is_object()) {
            st.configured = false;
            st.method = "none";
            st.summary = "授权文件格式无效，请重新配置 Codex 授权。";
            return st;
        }
        std::string api_key = j.get_string("OPENAI_API_KEY");
        if (!api_key.empty()) {
            st.configured = true;
            st.method = "api_key";
            st.summary = "已通过本机 API Key 授权（敏感内容已隐藏）";
            return st;
        }
        const Json* tokens = j.get("tokens");
        if (tokens && tokens->is_object() && !tokens->get_string("access_token").empty()) {
            st.configured = true;
            st.method = "chatgpt";
            st.summary = "已通过 ChatGPT 账号凭据授权（敏感内容已隐藏）";
            return st;
        }
        if (j.get_string("auth_mode") == "chatgpt" && !j.get_string("access_token").empty()) {
            st.configured = true;
            st.method = "chatgpt";
            st.summary = "已通过 ChatGPT 账号凭据授权（敏感内容已隐藏）";
            return st;
        }
        st.configured = false;
        st.method = "none";
        st.summary = "授权凭据不完整，请重新登录 Codex。";
        return st;
    }

    // Write API key cleanly to auth_dir/auth.json (0600), never logging the key.
    static bool save_api_key(const std::string& auth_dir, const std::string& api_key) {
        if (api_key.size() < 8) return false;
        if (::mkdir(auth_dir.c_str(), 0700) != 0 && errno != EEXIST) return false;
        ::chmod(auth_dir.c_str(), 0700);
        Json j = Json::object();
        j["auth_mode"] = "apikey";
        j["OPENAI_API_KEY"] = api_key;
        std::string path = auth_dir + "/auth.json";
        int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        std::string payload = j.dump() + "\n";
        ssize_t n = ::write(fd, payload.data(), payload.size());
        ::fchmod(fd, 0600);
        ::fsync(fd);
        ::close(fd);
        return n == static_cast<ssize_t>(payload.size());
    }

    static bool revoke_auth(const std::string& auth_dir) {
        std::string auth_file = auth_dir + "/auth.json";
        std::string cfg_file = auth_dir + "/config.toml";
        ::unlink(auth_file.c_str());
        ::unlink(cfg_file.c_str());
        return true;
    }

    EngineTurnResult run_turn(const EngineTurnRequest& req,
                              std::atomic<pid_t>& active_pgid,
                              std::atomic<bool>& cancel_flag,
                              const std::function<void(const EngineEvent&)>& on_event) const override {
        auto started = std::chrono::steady_clock::now();
        EngineTurnResult res;

        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            res.raw_error = "无法创建输出管道";
            return res;
        }

        int audit_fd = -1;
        if (!req.audit_file.empty()) {
            audit_fd = ::open(req.audit_file.c_str(), O_CREAT | O_WRONLY | O_APPEND, 0644);
        }

        std::vector<std::string> argv;
        std::string work_dir = req.direct_exec
                                   ? (req.repo_subdir.empty() || req.repo_subdir == "."
                                          ? req.workspace_host_path
                                          : req.workspace_host_path + "/" + req.repo_subdir)
                                   : (req.repo_subdir.empty() || req.repo_subdir == "."
                                          ? "/workspace"
                                          : "/workspace/" + req.repo_subdir);

        if (!req.direct_exec) {
            argv.push_back(ohdev_enter_bin_);
            argv.push_back("--project");
            argv.push_back(req.project);
            if (!req.task_copy_id.empty()) {
                argv.push_back("--task-copy");
                argv.push_back(req.task_copy_id);
            }
            if (!req.policy_dir.empty()) {
                argv.push_back("--policy-dir");
                argv.push_back(req.policy_dir);
            } else if (!req.policy_file.empty()) {
                argv.push_back("--policy");
                argv.push_back(req.policy_file);
            }
            if (!req.auth_dir.empty()) {
                argv.push_back("--codex-auth");
                argv.push_back(req.auth_dir);
            }
            if (!req.evidence_image_path.empty()) {
                argv.push_back("--evidence-file");
                argv.push_back(req.evidence_image_path);
            }
            if (!req.task_id.empty()) {
                argv.push_back("--task-id");
                argv.push_back(req.task_id);
            }
            if (audit_fd >= 3) {
                argv.push_back("--audit-fd");
                argv.push_back(std::to_string(audit_fd));
            }
            argv.push_back("--agent-guard");
            argv.push_back("--");
        }

        argv.push_back(codex_bin_);
        argv.push_back("exec");
        if (!req.resume_thread_id.empty()) {
            argv.push_back("resume");
            argv.push_back("--json");
            argv.push_back("--dangerously-bypass-approvals-and-sandbox");
            argv.push_back("--skip-git-repo-check");
            argv.push_back("-c");
            argv.push_back("approval_policy=\"never\"");
            if (!req.model.empty()) {
                argv.push_back("-m");
                argv.push_back(req.model);
            }
            argv.push_back(req.resume_thread_id);
            argv.push_back(req.prompt);
        } else {
            argv.push_back("--json");
            argv.push_back("--dangerously-bypass-approvals-and-sandbox");
            argv.push_back("--skip-git-repo-check");
            argv.push_back("-c");
            argv.push_back("approval_policy=\"never\"");
            argv.push_back("-C");
            argv.push_back(work_dir);
            if (!req.evidence_image_path.empty()) {
                argv.push_back("-i");
                argv.push_back(req.direct_exec ? req.evidence_image_path : "/run/evidence/crop.png");
            }
            if (!req.model.empty()) {
                argv.push_back("-m");
                argv.push_back(req.model);
            }
            argv.push_back(req.prompt);
        }

        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            if (audit_fd >= 0) ::close(audit_fd);
            res.raw_error = "无法启动 Codex 子进程";
            return res;
        }
        if (pid == 0) {
            ::setpgid(0, 0);
            int devnull = ::open("/dev/null", O_RDONLY);
            if (devnull >= 0) {
                ::dup2(devnull, STDIN_FILENO);
                if (devnull > 2) ::close(devnull);
            }
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            if (req.direct_exec) {
                if (!req.auth_dir.empty()) ::setenv("CODEX_HOME", req.auth_dir.c_str(), 1);
                if (!req.policy_file.empty()) ::setenv("OHDEV_POLICY", req.policy_file.c_str(), 1);
                if (!req.workspace_host_path.empty()) ::setenv("OHDEV_WORKSPACE", req.workspace_host_path.c_str(), 1);
                if (audit_fd >= 3) {
                    std::string fds = std::to_string(audit_fd);
                    ::setenv("OHDEV_AUDIT_FD", fds.c_str(), 1);
                }
                if (!work_dir.empty()) (void)::chdir(work_dir.c_str());
            }
            std::vector<char*> cargv;
            cargv.reserve(argv.size() + 1);
            for (auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            std::fprintf(stderr, "exec %s failed: %s\n", cargv[0], std::strerror(errno));
            _exit(127);
        }

        ::setpgid(pid, pid);
        active_pgid.store(pid);
        ::close(pipefd[1]);
        if (audit_fd >= 0) ::close(audit_fd);

        std::string buf;
        std::string raw_tail;
        char chunk[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], chunk, sizeof(chunk));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            buf.append(chunk, static_cast<size_t>(n));
            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                buf.erase(0, nl + 1);
                if (line.empty()) continue;

                EngineEvent ev;
                if (parse_codex_jsonl_line(line, ev)) {
                    if (!ev.thread_id.empty()) res.thread_id = ev.thread_id;
                    if (ev.type == "message" && !ev.text.empty()) res.assistant_text = ev.text;
                    if (ev.type == "error" && !ev.raw_error.empty()) {
                        if (!raw_tail.empty()) raw_tail += "\n";
                        raw_tail += ev.raw_error;
                    }
                    if (on_event) on_event(ev);
                } else {
                    std::string safe = Redactor::redact(line);
                    if (raw_tail.size() < 8192) {
                        if (!raw_tail.empty()) raw_tail += "\n";
                        raw_tail += safe;
                    }
                }
            }
        }
        ::close(pipefd[0]);

        int status = 0;
        while (::waitpid(pid, &status, 0) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        active_pgid.store(-1);

        auto ended = std::chrono::steady_clock::now();
        res.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(ended - started).count();

        if (WIFEXITED(status)) {
            res.exit_code = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            res.exit_code = 128 + WTERMSIG(status);
        }

        res.cancelled = cancel_flag.load();
        res.raw_error = Redactor::redact(raw_tail);
        if (res.cancelled) {
            res.ok = false;
            if (res.raw_error.empty()) res.raw_error = "用户已停止当前执行";
        } else if (res.exit_code == 0) {
            res.ok = true;
        } else {
            res.ok = false;
            res.auth_missing = is_auth_error_text(res.raw_error);
            res.disconnected = is_network_error_text(res.raw_error);
            if (res.raw_error.empty()) {
                res.raw_error = "Codex 执行失败，退出码 " + std::to_string(res.exit_code);
            }
        }
        return res;
    }

private:
    std::string ohdev_enter_bin_;
    std::string codex_bin_;

    static int run_capture(const std::vector<std::string>& argv,
                           const std::vector<std::pair<std::string, std::string>>& extra_env,
                           std::string& out) {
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
            for (const auto& kv : extra_env) ::setenv(kv.first.c_str(), kv.second.c_str(), 1);
            std::vector<char*> cargv;
            for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            _exit(127);
        }
        ::close(pipefd[1]);
        char buf[1024];
        out.clear();
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            out.append(buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
        int st = 0;
        ::waitpid(pid, &st, 0);
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }
};

}  // namespace ohagent

#endif

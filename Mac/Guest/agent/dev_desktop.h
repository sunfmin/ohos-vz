#ifndef OHAGENT_DEV_DESKTOP_H
#define OHAGENT_DEV_DESKTOP_H

#include "agent_policy.h"
#include "coordinator.h"
#include "json.h"
#include "redactor.h"
#include "task_store.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct TaskUiSession {
    std::string task_id;
    std::string draft_text;
    int draft_cursor = 0;
    std::string editor_file;
    std::string editor_buffer;
    bool editor_dirty = false;
    int editor_cursor = 0;
    std::string terminal_input;
    int terminal_cursor = 0;
    std::string active_panel = "chat";
    int64_t updated_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["task_id"] = task_id;
        j["draft_text"] = Redactor::redact(draft_text);
        j["draft_cursor"] = draft_cursor;
        j["editor_file"] = editor_file;
        j["editor_buffer"] = Redactor::redact(editor_buffer);
        j["editor_dirty"] = editor_dirty;
        j["editor_cursor"] = editor_cursor;
        j["terminal_input"] = Redactor::redact(terminal_input);
        j["terminal_cursor"] = terminal_cursor;
        j["active_panel"] = active_panel;
        j["updated_at"] = updated_at;
        return j;
    }

    static TaskUiSession from_json(const Json& j) {
        TaskUiSession s;
        if (!j.is_object()) return s;
        s.task_id = j.get_string("task_id");
        s.draft_text = j.get_string("draft_text");
        s.draft_cursor = static_cast<int>(j.get_int("draft_cursor", 0));
        s.editor_file = j.get_string("editor_file");
        s.editor_buffer = j.get_string("editor_buffer");
        s.editor_dirty = j.get_bool("editor_dirty", false);
        s.editor_cursor = static_cast<int>(j.get_int("editor_cursor", 0));
        s.terminal_input = j.get_string("terminal_input");
        s.terminal_cursor = static_cast<int>(j.get_int("terminal_cursor", 0));
        s.active_panel = j.get_string("active_panel", "chat");
        s.updated_at = j.get_int("updated_at", 0);
        return s;
    }
};

struct DesktopState {
    bool dev_desktop_enabled = true;
    std::string last_boot_id;
    std::string last_view_mode = "coordinator";  // coordinator | task
    std::string active_task_id;
    std::string keyboard_override = "auto";      // auto | connected | disconnected
    bool network_offline_override = false;
    bool tiled_mode = false;                     // NEVER auto-enabled on keyboard attach
    std::vector<std::string> open_panes;         // subset of: terminal, editor, diff, preview
    std::vector<std::string> saved_panes;        // remembered across unplug / collapse
    std::string focused_pane = "chat";           // chat | terminal | editor | diff | preview
    std::string preview_project;
    std::map<std::string, TaskUiSession> task_sessions;
    int64_t updated_at = 0;

    static bool is_valid_pane(const std::string& p) {
        return p == "terminal" || p == "editor" || p == "diff" || p == "preview";
    }

    static std::vector<std::string> sanitize_panes(const std::vector<std::string>& raw) {
        std::vector<std::string> out;
        for (const auto& p : raw) {
            if (!is_valid_pane(p)) continue;
            if (std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
        }
        return out;
    }

    void toggle_pane(const std::string& pane) {
        if (!is_valid_pane(pane)) return;
        auto it = std::find(open_panes.begin(), open_panes.end(), pane);
        if (it != open_panes.end()) {
            open_panes.erase(it);
            if (open_panes.empty()) {
                tiled_mode = false;
                focused_pane = "chat";
            } else if (focused_pane == pane) {
                focused_pane = open_panes.back();
            }
        } else {
            open_panes.push_back(pane);
            tiled_mode = true;
            focused_pane = pane;
            saved_panes = open_panes;
        }
        updated_at = epoch_ms();
    }

    void set_tiling(bool enabled, const std::vector<std::string>& requested = {}) {
        if (enabled) {
            std::vector<std::string> next = sanitize_panes(requested);
            if (next.empty()) next = sanitize_panes(open_panes);
            if (next.empty()) next = sanitize_panes(saved_panes);
            if (next.empty()) next = {"terminal", "editor"};
            open_panes = next;
            saved_panes = next;
            tiled_mode = true;
            if (focused_pane == "chat" && !open_panes.empty()) {
                focused_pane = open_panes.front();
            }
        } else {
            if (!open_panes.empty()) saved_panes = open_panes;
            tiled_mode = false;
            focused_pane = "chat";
        }
        updated_at = epoch_ms();
    }

    // Policy invariant: plugging in a keyboard NEVER auto-tiles or jumps away.
    // Unplugging collapses visual tiling back to conversation-only home while preserving
    // saved_panes, active_task_id, drafts, cursors, editor buffers, terminal PIDs, and preview.
    void on_keyboard_detached() {
        if (tiled_mode) {
            if (!open_panes.empty()) saved_panes = open_panes;
            tiled_mode = false;
            focused_pane = "chat";
            updated_at = epoch_ms();
        }
    }

    Json to_json(const std::string& current_boot_id = "",
                 bool cold_boot = false,
                 bool kbd_connected = false,
                 const std::string& kbd_source = "none") const {
        Json j = Json::object();
        j["version"] = 1;
        j["dev_desktop_enabled"] = dev_desktop_enabled;
        j["last_boot_id"] = last_boot_id;
        j["current_boot_id"] = current_boot_id;
        j["cold_boot"] = cold_boot;
        j["entry_view_mode"] = cold_boot ? "coordinator" : last_view_mode;
        j["last_view_mode"] = last_view_mode;
        j["active_task_id"] = active_task_id;
        j["keyboard_override"] = keyboard_override;
        j["keyboard_connected"] = kbd_connected;
        j["keyboard_source"] = kbd_source;
        j["network_offline"] = network_offline_override;
        j["tiled_mode"] = tiled_mode;
        Json op = Json::array();
        for (const auto& p : open_panes) op.push_back(p);
        j["open_panes"] = std::move(op);
        Json sp = Json::array();
        for (const auto& p : saved_panes) sp.push_back(p);
        j["saved_panes"] = std::move(sp);
        j["focused_pane"] = focused_pane;
        j["preview_project"] = preview_project;
        Json ts = Json::object();
        for (const auto& kv : task_sessions) {
            ts[kv.first] = kv.second.to_json();
        }
        j["task_sessions"] = std::move(ts);
        j["updated_at"] = updated_at;
        return j;
    }

    static DesktopState from_json(const Json& j) {
        DesktopState d;
        if (!j.is_object()) return d;
        d.dev_desktop_enabled = j.get_bool("dev_desktop_enabled", true);
        d.last_boot_id = j.get_string("last_boot_id");
        d.last_view_mode = j.get_string("last_view_mode", "coordinator");
        if (d.last_view_mode != "coordinator" && d.last_view_mode != "task") {
            d.last_view_mode = "coordinator";
        }
        d.active_task_id = j.get_string("active_task_id");
        d.keyboard_override = j.get_string("keyboard_override", "auto");
        d.network_offline_override = j.get_bool("network_offline", false);
        d.tiled_mode = j.get_bool("tiled_mode", false);
        if (const Json* arr = j.get("open_panes")) {
            std::vector<std::string> raw;
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) raw.push_back(item.as_string());
            }
            d.open_panes = sanitize_panes(raw);
        }
        if (const Json* arr = j.get("saved_panes")) {
            std::vector<std::string> raw;
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) raw.push_back(item.as_string());
            }
            d.saved_panes = sanitize_panes(raw);
        }
        d.focused_pane = j.get_string("focused_pane", "chat");
        d.preview_project = j.get_string("preview_project");
        if (const Json* ts = j.get("task_sessions")) {
            if (ts->is_object()) {
                for (const auto& kv : ts->as_object()) {
                    TaskUiSession s = TaskUiSession::from_json(kv.second);
                    if (s.task_id.empty()) s.task_id = kv.first;
                    d.task_sessions[kv.first] = std::move(s);
                }
            }
        }
        d.updated_at = j.get_int("updated_at", 0);
        return d;
    }
};

class DesktopEnvironment {
public:
    static std::string current_boot_id() {
        if (const char* env = std::getenv("OHAGENT_BOOT_ID")) {
            if (env[0] != '\0') return std::string(env);
        }
        std::ifstream in("/proc/sys/kernel/random/boot_id");
        std::string line;
        if (in && std::getline(in, line)) {
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) {
                line.pop_back();
            }
            if (!line.empty()) return line;
        }
        return "host-session-default";
    }

    // Detect whether a real hardware/virtual alphanumeric keyboard exists in Linux input devices.
    static bool detect_linux_hardware_keyboard(const std::string& proc_devices_path = "/proc/bus/input/devices") {
        std::ifstream in(proc_devices_path);
        if (!in) return false;
        std::string line;
        std::string name;
        std::string ev_hex;
        std::string key_hex;
        auto check_block = [&]() -> bool {
            if (ev_hex.empty() || key_hex.empty()) return false;
            unsigned long long ev_mask = 0;
            try {
                ev_mask = std::stoull(ev_hex, nullptr, 16);
            } catch (...) {
                return false;
            }
            // Must support EV_KEY (bit 1 = 0x2). Ignore touchscreens (ABS_MT without full alpha keys).
            if ((ev_mask & 0x2ULL) == 0) return false;
            // Parse the lowest 64-bit word (keys 0..63) from the space-separated hex bitmap.
            // QWERTY keys KEY_Q(16)..KEY_P(25) are bits 16..25 = 0x03ff0000.
            std::istringstream iss(key_hex);
            std::string word, last_word;
            while (iss >> word) last_word = word;
            if (last_word.empty()) return false;
            unsigned long long low64 = 0;
            try {
                low64 = std::stoull(last_word, nullptr, 16);
            } catch (...) {
                return false;
            }
            const unsigned long long kQwertyMask = 0x03ff0000ULL;
            if ((low64 & kQwertyMask) != kQwertyMask) return false;
            std::string lower = name;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find("touchscreen") != std::string::npos) return false;
            return true;
        };

        while (std::getline(in, line)) {
            if (line.empty()) {
                if (check_block()) return true;
                name.clear();
                ev_hex.clear();
                key_hex.clear();
                continue;
            }
            if (line.rfind("N: Name=", 0) == 0) {
                name = line.substr(8);
            } else if (line.rfind("B: EV=", 0) == 0) {
                ev_hex = line.substr(6);
            } else if (line.rfind("B: KEY=", 0) == 0) {
                key_hex = line.substr(7);
            }
        }
        return check_block();
    }

    static bool resolve_keyboard(const DesktopState& st, std::string& source_out) {
        if (st.keyboard_override == "connected") {
            source_out = "virtual";
            return true;
        }
        if (st.keyboard_override == "disconnected") {
            source_out = "none";
            return false;
        }
        if (detect_linux_hardware_keyboard()) {
            source_out = "hardware";
            return true;
        }
        source_out = "none";
        return false;
    }
};

class DesktopStateStore {
public:
    explicit DesktopStateStore(std::string state_dir) : state_dir_(std::move(state_dir)) {
        ensure_dir_recursive(state_dir_, 0755);
    }

    std::string state_path() const { return state_dir_ + "/desktop_state.json"; }
    std::string mode_flag_path() const { return state_dir_ + "/dev-desktop.mode"; }
    std::string disabled_flag_path() const { return state_dir_ + "/dev-desktop.disabled"; }

    bool is_disabled_flag_present() const {
        struct stat st {};
        return ::stat(disabled_flag_path().c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

    DesktopState load() const {
        DesktopState d;
        std::ifstream in(state_path());
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            Json j;
            if (Json::parse(ss.str(), j)) {
                d = DesktopState::from_json(j);
            }
        }
        if (is_disabled_flag_present()) {
            d.dev_desktop_enabled = false;
        }
        return d;
    }

    bool save(const DesktopState& d) const {
        ensure_dir_recursive(state_dir_, 0755);
        // Sync fast-read mode file for desktop.cpp / ohagent-ctl without opening socket.
        if (d.dev_desktop_enabled) {
            ::unlink(disabled_flag_path().c_str());
            atomic_write_file(mode_flag_path(), "dev\n", 0644);
        } else {
            atomic_write_file(disabled_flag_path(), "disabled\n", 0644);
            atomic_write_file(mode_flag_path(), "classic\n", 0644);
        }
        return atomic_write_file(state_path(), d.to_json().dump(), 0644);
    }

private:
    std::string state_dir_;
};

// Safe real-file editor strictly bound to a task's isolated workspace repo directory.
class WorkspaceFileEditor {
public:
    struct FileItem {
        std::string path;
        int64_t size = 0;
        bool modified = false;
    };

    static bool is_valid_rel_path(const std::string& rel) {
        if (rel.empty() || rel.size() > 512) return false;
        if (rel[0] == '/' || rel[0] == '\\') return false;
        size_t i = 0;
        while (i < rel.size()) {
            size_t slash = rel.find('/', i);
            std::string seg = (slash == std::string::npos) ? rel.substr(i) : rel.substr(i, slash - i);
            if (seg.empty() || seg == "." || seg == "..") return false;
            if (seg == ".git") return false;
            if (slash == std::string::npos) break;
            i = slash + 1;
        }
        return true;
    }

    static bool should_skip_dir(const std::string& name) {
        return name == ".git" || name == ".zig-cache" || name == "zig-cache" ||
               name == "zig-out" || name == "node_modules" || name == ".ohdev";
    }

    static void list_files_recursive(const std::string& base_dir,
                                     const std::string& rel_prefix,
                                     const std::set<std::string>& dirty_set,
                                     std::vector<FileItem>& out,
                                     int depth = 0) {
        if (depth > 5 || out.size() >= 180) return;
        std::string cur = rel_prefix.empty() ? base_dir : (base_dir + "/" + rel_prefix);
        DIR* dp = ::opendir(cur.c_str());
        if (!dp) return;
        std::vector<std::string> names;
        while (dirent* ent = ::readdir(dp)) {
            std::string n = ent->d_name;
            if (n == "." || n == "..") continue;
            names.push_back(std::move(n));
        }
        ::closedir(dp);
        std::sort(names.begin(), names.end());

        for (const auto& n : names) {
            if (out.size() >= 180) break;
            std::string rel = rel_prefix.empty() ? n : (rel_prefix + "/" + n);
            std::string full = base_dir + "/" + rel;
            struct stat st {};
            if (::lstat(full.c_str(), &st) != 0) continue;
            if (S_ISLNK(st.st_mode)) continue;
            if (S_ISDIR(st.st_mode)) {
                if (should_skip_dir(n)) continue;
                list_files_recursive(base_dir, rel, dirty_set, out, depth + 1);
            } else if (S_ISREG(st.st_mode)) {
                if (st.st_size > 512 * 1024) continue;
                FileItem item;
                item.path = rel;
                item.size = static_cast<int64_t>(st.st_size);
                item.modified = dirty_set.count(rel) > 0;
                out.push_back(std::move(item));
            }
        }
    }

    static bool resolve_safe_target(const std::string& repo_dir,
                                    const std::string& rel_path,
                                    bool write_intent,
                                    const PolicyConfig& policy,
                                    std::string& full_out,
                                    std::string& err_out) {
        if (!is_valid_rel_path(rel_path)) {
            err_out = "文件路径不合法或包含越界段: " + rel_path;
            return false;
        }
        std::string real_repo = SharedPolicyEvaluator::canonical_path_or_self(repo_dir);
        std::string full = real_repo + "/" + rel_path;
        std::string policy_reason;
        bool tamper = false;
        if (!SharedPolicyEvaluator::check_path_allowed(full, real_repo, real_repo, write_intent,
                                                       policy_reason, &tamper)) {
            err_out = policy_reason;
            return false;
        }
        if (write_intent) {
            // Respect stricter repo blocked_paths overlay.
            for (const auto& bp : policy.repo_overlay.blocked_paths) {
                if (!bp.empty() && (rel_path == bp || rel_path.find(bp) != std::string::npos)) {
                    err_out = "仓库策略禁止编辑路径: " + rel_path;
                    return false;
                }
            }
            if (policy.rule_for(ActionCategory::LocalEditExec) == PolicyEffect::Deny) {
                err_out = "项目策略禁止本地编辑文件";
                return false;
            }
        }
        full_out = full;
        return true;
    }

    static bool read_file(const std::string& full_path, std::string& content_out, std::string& err_out) {
        struct stat st {};
        if (::lstat(full_path.c_str(), &st) != 0) {
            err_out = "文件不存在: " + full_path;
            return false;
        }
        if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
            err_out = "仅支持编辑常规文件";
            return false;
        }
        if (st.st_size > 256 * 1024) {
            err_out = "文件超过 256 KiB，暂不支持在编辑器中打开";
            return false;
        }
        std::ifstream in(full_path, std::ios::binary);
        if (!in) {
            err_out = "读取文件失败";
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        content_out = ss.str();
        return true;
    }

    static bool write_file(const std::string& full_path,
                           const std::string& content,
                           int project_uid,
                           std::string& err_out) {
        if (content.size() > 256 * 1024) {
            err_out = "写入内容超过 256 KiB 限制";
            return false;
        }
        struct stat st {};
        mode_t mode = 0644;
        if (::lstat(full_path.c_str(), &st) == 0) {
            if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
                err_out = "目标不是常规文件";
                return false;
            }
            mode = st.st_mode & 0777;
        } else {
            size_t slash = full_path.rfind('/');
            if (slash != std::string::npos) {
                ensure_dir_recursive(full_path.substr(0, slash), 0755);
            }
        }
        if (!atomic_write_file(full_path, content, mode)) {
            err_out = "原子写入文件失败";
            return false;
        }
        if (::geteuid() == 0 && project_uid >= 50001) {
            (void)::chown(full_path.c_str(), static_cast<uid_t>(project_uid),
                          static_cast<gid_t>(project_uid));
        }
        return true;
    }
};

// Persistent per-task PTY shell process manager.
// Keeps real shell PID, cwd, env, and background processes alive across rotate,
// keyboard unplug, tiling collapse, and task switch; strictly isolates input per task_id.
struct TaskPtySession {
    std::string task_id;
    std::string project;
    std::string workspace_dir;
    std::atomic<pid_t> pid{-1};
    std::atomic<int> master_fd{-1};
    std::atomic<bool> stop_flag{false};
    std::atomic<bool> alive{false};
    int64_t started_at = 0;

    mutable std::mutex out_mu;
    std::string output_buf;
    int64_t output_seq = 0;
    int last_exit_code = -1;
    std::mutex cmd_mu;

    std::thread reader_thread;

    ~TaskPtySession() {
        shutdown();
    }

    void append_output(const char* data, size_t len) {
        if (len == 0) return;
        std::lock_guard<std::mutex> lk(out_mu);
        output_buf.append(data, len);
        constexpr size_t kMaxBuf = 64 * 1024;
        if (output_buf.size() > kMaxBuf) {
            output_buf.erase(0, output_buf.size() - kMaxBuf);
        }
        output_seq += 1;
    }

    std::string snapshot_output(int64_t& seq_out) const {
        std::lock_guard<std::mutex> lk(out_mu);
        seq_out = output_seq;
        return output_buf;
    }

    bool check_alive() {
        pid_t p = pid.load();
        if (p <= 0) {
            alive.store(false);
            return false;
        }
        int status = 0;
        pid_t r = ::waitpid(p, &status, WNOHANG);
        if (r == p) {
            pid.store(-1);
            alive.store(false);
            return false;
        }
        if (::kill(p, 0) != 0 && errno == ESRCH) {
            pid.store(-1);
            alive.store(false);
            return false;
        }
        alive.store(true);
        return true;
    }

    void shutdown() {
        stop_flag.store(true);
        int fd = master_fd.exchange(-1);
        if (fd >= 0) ::close(fd);
        pid_t p = pid.exchange(-1);
        if (p > 0) {
            ::kill(-p, SIGTERM);
            ::kill(p, SIGTERM);
            for (int i = 0; i < 10; ++i) {
                int st = 0;
                if (::waitpid(p, &st, WNOHANG) == p) break;
                ::usleep(20000);
            }
            int st = 0;
            if (::waitpid(p, &st, WNOHANG) == 0) {
                ::kill(-p, SIGKILL);
                ::kill(p, SIGKILL);
                ::waitpid(p, &st, 0);
            }
        }
        alive.store(false);
        if (reader_thread.joinable()) reader_thread.join();
    }
};

class PersistentTerminalManager {
public:
    ~PersistentTerminalManager() { stop_all(); }

    std::shared_ptr<TaskPtySession> ensure_session(const std::string& task_id,
                                                   const std::string& project,
                                                   const std::string& work_dir_host,
                                                   const std::vector<std::string>& spawn_argv,
                                                   bool direct_exec,
                                                   std::string& err_out) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sessions_.find(task_id);
        if (it != sessions_.end() && it->second->check_alive()) {
            return it->second;
        }

        int in_pipe[2] = {-1, -1};
        int out_pipe[2] = {-1, -1};
        if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0) {
            if (in_pipe[0] >= 0) { ::close(in_pipe[0]); ::close(in_pipe[1]); }
            if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
            err_out = "无法创建持久终端通道";
            return nullptr;
        }
        (void)::fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);

        pid_t child = ::fork();
        if (child < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            err_out = "fork 持久终端失败";
            return nullptr;
        }
        if (child == 0) {
            ::setsid();
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::dup2(out_pipe[1], STDERR_FILENO);
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            if (direct_exec && !work_dir_host.empty()) {
                (void)::chdir(work_dir_host.c_str());
            }
            ::setenv("PS1", "", 1);
            ::setenv("PS2", "", 1);
            ::setenv("TERM", "dumb", 1);
            ::setenv("NO_COLOR", "1", 1);
            std::vector<char*> cargv;
            cargv.reserve(spawn_argv.size() + 1);
            for (const auto& a : spawn_argv) cargv.push_back(const_cast<char*>(a.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            _exit(127);
        }

        ::close(in_pipe[0]);
        ::close(out_pipe[1]);

        auto sess = std::make_shared<TaskPtySession>();
        sess->task_id = task_id;
        sess->project = project;
        sess->workspace_dir = work_dir_host;
        sess->pid.store(child);
        sess->master_fd.store(in_pipe[1]);
        sess->started_at = epoch_ms();
        sess->alive.store(true);

        int read_fd = out_pipe[0];
        sess->reader_thread = std::thread([sess, read_fd]() {
            char buf[2048];
            while (!sess->stop_flag.load()) {
                pollfd pfd{read_fd, POLLIN, 0};
                int rc = ::poll(&pfd, 1, 120);
                if (rc < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (rc == 0) continue;
                if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
                    ssize_t n = ::read(read_fd, buf, sizeof(buf));
                    if (n > 0) {
                        sess->append_output(buf, static_cast<size_t>(n));
                    } else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                        break;
                    }
                }
            }
            if (read_fd >= 0) ::close(read_fd);
            sess->alive.store(false);
        });

        sessions_[task_id] = sess;
        return sess;
    }

    std::shared_ptr<TaskPtySession> get_session(const std::string& task_id) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sessions_.find(task_id);
        if (it == sessions_.end()) return nullptr;
        it->second->check_alive();
        return it->second;
    }

    static bool write_raw(const std::shared_ptr<TaskPtySession>& sess, const std::string& data) {
        if (!sess || !sess->check_alive()) return false;
        if (data == "\x03") {
            pid_t p = sess->pid.load();
            if (p > 0) {
                ::kill(-p, SIGINT);
                ::kill(p, SIGINT);
            }
            return true;
        }
        int fd = sess->master_fd.load();
        if (fd < 0) return false;
        const char* p = data.data();
        size_t left = data.size();
        while (left > 0) {
            ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            p += n;
            left -= static_cast<size_t>(n);
        }
        return true;
    }

    // Execute a command inside the persistent shell, preserving shell PID, cwd, env, and background jobs.
    static bool run_command(const std::shared_ptr<TaskPtySession>& sess,
                            const std::string& cmd,
                            int timeout_ms,
                            int& exit_code_out,
                            std::string& cmd_output_out) {
        exit_code_out = -1;
        cmd_output_out.clear();
        if (!sess || !sess->check_alive()) return false;
        std::lock_guard<std::mutex> clk(sess->cmd_mu);

        size_t start_offset = 0;
        {
            std::lock_guard<std::mutex> olk(sess->out_mu);
            start_offset = sess->output_buf.size();
        }
        std::string marker = "__OHPTY_RC_" + coord_fnv1a_hex(sess->task_id + "|" + std::to_string(epoch_ms())).substr(0, 10) + "__:";
        std::string wrapped = cmd + "\nprintf '\\n" + marker + "%d\\n' $?\n";
        sess->append_output(("$ " + cmd + "\n").c_str(), cmd.size() + 3);
        start_offset += cmd.size() + 3;

        if (!write_raw(sess, wrapped)) return false;

        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> olk(sess->out_mu);
                size_t search_from = std::min(start_offset, sess->output_buf.size());
                size_t pos = sess->output_buf.find(marker, search_from);
                if (pos != std::string::npos) {
                    size_t nl = sess->output_buf.find('\n', pos);
                    if (nl != std::string::npos) {
                        std::string code_str = sess->output_buf.substr(
                            pos + marker.size(), nl - (pos + marker.size()));
                        while (!code_str.empty() &&
                               (code_str.back() == '\r' || code_str.back() == ' ')) {
                            code_str.pop_back();
                        }
                        try {
                            exit_code_out = std::stoi(code_str);
                        } catch (...) {
                            exit_code_out = 0;
                        }
                        std::string raw_out = sess->output_buf.substr(search_from, pos - search_from);
                        // Strip marker line cleanly from the visible terminal ring buffer.
                        size_t erase_start = pos;
                        if (erase_start > 0 && sess->output_buf[erase_start - 1] == '\n') {
                            erase_start -= 1;
                        }
                        sess->output_buf.erase(erase_start, (nl + 1) - erase_start);
                        sess->last_exit_code = exit_code_out;
                        cmd_output_out = raw_out;
                        return true;
                    }
                }
            }
            if (!sess->check_alive()) break;
            ::usleep(25000);
        }
        // Timed out or process still running in foreground; return partial output without killing shell.
        std::lock_guard<std::mutex> olk(sess->out_mu);
        size_t search_from = std::min(start_offset, sess->output_buf.size());
        cmd_output_out = sess->output_buf.substr(search_from);
        return false;
    }

    void stop_all() {
        std::map<std::string, std::shared_ptr<TaskPtySession>> copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            copy.swap(sessions_);
        }
        for (auto& kv : copy) {
            if (kv.second) kv.second->shutdown();
        }
    }

private:
    std::mutex mu_;
    std::map<std::string, std::shared_ptr<TaskPtySession>> sessions_;
};

}  // namespace ohagent

#endif  // OHAGENT_DEV_DESKTOP_H

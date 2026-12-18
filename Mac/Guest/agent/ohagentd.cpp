#include "agent_service.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};
std::atomic<int> g_active_clients{0};

void handle_signal(int) {
    g_stop.store(true);
}

int bind_unix_socket(const std::string& path, mode_t mode, uid_t uid, gid_t gid, bool chown_sock) {
    size_t slash = path.rfind('/');
    if (slash != std::string::npos) {
        ohagent::ensure_dir_recursive(path.substr(0, slash), 0755);
    }
    ::unlink(path.c_str());
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::strcpy(addr.sun_path, path.c_str());
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    ::chmod(path.c_str(), mode);
    if (chown_sock) (void)::chown(path.c_str(), uid, gid);
    if (::listen(fd, 16) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

void write_all(int fd, const std::string& data) {
    const char* p = data.data();
    size_t left = data.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        p += n;
        left -= static_cast<size_t>(n);
    }
}

bool write_raw_all(int fd, const char* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::write(fd, buf + sent, len - sent);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

void proxy_preview_rfb(int client_fd, ohagent::AgentService& svc) {
    std::string backend = svc.active_preview_socket_path();
    if (backend.empty()) {
        ::close(client_fd);
        return;
    }
    int bfd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (bfd < 0) {
        ::close(client_fd);
        return;
    }
    (void)::fcntl(bfd, F_SETFD, FD_CLOEXEC);
    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (backend.size() >= sizeof(addr.sun_path)) {
        ::close(bfd);
        ::close(client_fd);
        return;
    }
    std::strcpy(addr.sun_path, backend.c_str());
    if (::connect(bfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(bfd);
        ::close(client_fd);
        return;
    }
    char buf[65536];
    while (!g_stop.load()) {
        pollfd pfds[2] = {{client_fd, POLLIN, 0}, {bfd, POLLIN, 0}};
        int rc = ::poll(pfds, 2, 200);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
            if (n <= 0 || !write_raw_all(bfd, buf, static_cast<size_t>(n))) break;
        }
        if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = ::recv(bfd, buf, sizeof(buf), 0);
            if (n <= 0 || !write_raw_all(client_fd, buf, static_cast<size_t>(n))) break;
        }
    }
    ::close(bfd);
    ::close(client_fd);
}

void serve_client(int fd, ohagent::AgentService& svc) {
    std::string buf;
    char chunk[4096];
    for (;;) {
        ssize_t n = ::read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf.append(chunk, static_cast<size_t>(n));
        if (buf.size() > 1024 * 1024) break;
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (line.empty()) continue;
            ohagent::Json req;
            ohagent::Json resp;
            std::string err;
            if (!ohagent::Json::parse(line, req, &err)) {
                resp = ohagent::Json::object();
                resp["ok"] = false;
                resp["error_code"] = "bad_json";
                resp["error"] = err;
            } else {
                resp = svc.handle_request(req);
            }
            std::string out = resp.dump();
            out.push_back('\n');
            write_all(fd, out);
        }
    }
    ::close(fd);
}

void usage() {
    std::fprintf(stderr,
                 "Usage: ohagentd [--socket PATH] [--app-socket PATH] [--preview-socket PATH]\n"
                 "                [--capture-socket PATH] [--whisper-bin BIN] [--whisper-model PATH]\n"
                 "                [--dev-root DIR] [--state-dir DIR] [--auth-dir DIR]\n"
                 "                [--ohdev-enter BIN] [--ohdev-guard BIN] [--ohapp-bin BIN] [--ohsvc-bin BIN]\n"
                 "                [--codex-bin BIN] [--sysfs-root DIR] [--direct-exec]\n");
    std::exit(2);
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    ohagent::ServiceConfig cfg;
    std::string control_sock = "/data/dev/agent/control.sock";
    std::string app_sock = "/data/app/el2/100/base/com.sunfmin.agent/haps/entry/files/agent.sock";
    std::string app_preview_sock = "/data/app/el2/100/base/com.sunfmin.agent/haps/entry/files/preview.sock";
    std::string cand_app_sock = "/data/app/el2/100/base/com.sunfmin.agent.candidate/haps/entry/files/agent.sock";
    std::string cand_preview_sock = "/data/app/el2/100/base/com.sunfmin.agent.candidate/haps/entry/files/preview.sock";
    std::string preview_sock = "/data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/agent.sock";
    std::string capture_sock = "/data/app/el2/100/base/com.sunfmin.capture/haps/entry/files/agent.sock";

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            control_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--app-socket") == 0 && i + 1 < argc) {
            app_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--agent-preview-socket") == 0 && i + 1 < argc) {
            app_preview_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--candidate-app-socket") == 0 && i + 1 < argc) {
            cand_app_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--candidate-preview-socket") == 0 && i + 1 < argc) {
            cand_preview_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--preview-socket") == 0 && i + 1 < argc) {
            preview_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--capture-socket") == 0 && i + 1 < argc) {
            capture_sock = argv[++i];
        } else if (std::strcmp(argv[i], "--whisper-bin") == 0 && i + 1 < argc) {
            cfg.whisper_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--whisper-model") == 0 && i + 1 < argc) {
            cfg.whisper_model = argv[++i];
        } else if (std::strcmp(argv[i], "--dev-root") == 0 && i + 1 < argc) {
            cfg.dev_root = argv[++i];
        } else if (std::strcmp(argv[i], "--state-dir") == 0 && i + 1 < argc) {
            cfg.state_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--auth-dir") == 0 && i + 1 < argc) {
            cfg.auth_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--ohdev-enter") == 0 && i + 1 < argc) {
            cfg.ohdev_enter_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--ohapp-bin") == 0 && i + 1 < argc) {
            cfg.ohapp_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--ohdesktop-bin") == 0 && i + 1 < argc) {
            cfg.ohdesktop_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--ohsvc-bin") == 0 && i + 1 < argc) {
            cfg.ohsvc_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--ohdev-guard") == 0 && i + 1 < argc) {
            cfg.ohdev_guard_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--codex-bin") == 0 && i + 1 < argc) {
            cfg.codex_bin = argv[++i];
        } else if (std::strcmp(argv[i], "--sysfs-root") == 0 && i + 1 < argc) {
            cfg.sysfs_root = argv[++i];
        } else if (std::strcmp(argv[i], "--direct-exec") == 0) {
            cfg.direct_exec = true;
        } else {
            usage();
        }
    }

    int ctrl_fd = bind_unix_socket(control_sock, 0600, 0, 0, false);
    if (ctrl_fd < 0) {
        std::fprintf(stderr, "ohagentd: bind %s failed: %s\n",
                     control_sock.c_str(), std::strerror(errno));
        return 1;
    }

    if (!capture_sock.empty()) {
        size_t sl = capture_sock.rfind('/');
        if (sl != std::string::npos) cfg.capture_files_dir = capture_sock.substr(0, sl);
    }

    int app_fd = -1;
    int app_preview_fd = -1;
    int cand_app_fd = -1;
    int cand_preview_fd = -1;
    int preview_fd = -1;
    int capture_fd = -1;
    auto try_bind_client_sock = [](const std::string& path, int& fd_ref) {
        if (fd_ref >= 0 || path.empty()) return;
        size_t slash = path.rfind('/');
        if (slash == std::string::npos) return;
        std::string dir = path.substr(0, slash);
        struct stat st {};
        if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return;
        fd_ref = bind_unix_socket(path, 0660, st.st_uid, st.st_gid, true);
    };
    try_bind_client_sock(app_sock, app_fd);
    try_bind_client_sock(app_preview_sock, app_preview_fd);
    try_bind_client_sock(cand_app_sock, cand_app_fd);
    try_bind_client_sock(cand_preview_sock, cand_preview_fd);
    try_bind_client_sock(preview_sock, preview_fd);
    try_bind_client_sock(capture_sock, capture_fd);

    ohagent::AgentService service(cfg);

    int64_t last_wd_ms = 0;
    auto ensure_client_sock = [&try_bind_client_sock](const std::string& path, int& fd_ref) {
        if (fd_ref >= 0 && !path.empty()) {
            struct stat st {};
            if (::stat(path.c_str(), &st) != 0) {
                ::close(fd_ref);
                fd_ref = -1;
            }
        }
        if (fd_ref < 0) try_bind_client_sock(path, fd_ref);
    };
    while (!g_stop.load()) {
        ensure_client_sock(app_sock, app_fd);
        ensure_client_sock(app_preview_sock, app_preview_fd);
        ensure_client_sock(cand_app_sock, cand_app_fd);
        ensure_client_sock(cand_preview_sock, cand_preview_fd);
        ensure_client_sock(preview_sock, preview_fd);
        ensure_client_sock(capture_sock, capture_fd);

        int64_t now_wd = ohagent::epoch_ms();
        if (now_wd - last_wd_ms >= 1000) {
            last_wd_ms = now_wd;
            service.tick_desktop_watchdog();
        }

        std::vector<pollfd> pfds;
        pfds.push_back({ctrl_fd, POLLIN, 0});
        if (app_fd >= 0) pfds.push_back({app_fd, POLLIN, 0});
        if (app_preview_fd >= 0) pfds.push_back({app_preview_fd, POLLIN, 0});
        if (cand_app_fd >= 0) pfds.push_back({cand_app_fd, POLLIN, 0});
        if (cand_preview_fd >= 0) pfds.push_back({cand_preview_fd, POLLIN, 0});
        if (preview_fd >= 0) pfds.push_back({preview_fd, POLLIN, 0});
        if (capture_fd >= 0) pfds.push_back({capture_fd, POLLIN, 0});
        int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 500);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        for (const auto& p : pfds) {
            if (p.revents & POLLIN) {
                int cfd = ::accept(p.fd, nullptr, nullptr);
                if (cfd >= 0) {
                    bool is_rfb = (p.fd == app_preview_fd || p.fd == cand_preview_fd);
                    g_active_clients.fetch_add(1);
                    std::thread([cfd, is_rfb, &service]() {
                        if (is_rfb) proxy_preview_rfb(cfd, service);
                        else serve_client(cfd, service);
                        g_active_clients.fetch_sub(1);
                    }).detach();
                }
            }
        }
    }

    for (int i = 0; i < 40 && g_active_clients.load() > 0; ++i) {
        ::usleep(50000);
    }

    if (ctrl_fd >= 0) ::close(ctrl_fd);
    if (app_fd >= 0) ::close(app_fd);
    if (app_preview_fd >= 0) ::close(app_preview_fd);
    if (cand_app_fd >= 0) ::close(cand_app_fd);
    if (cand_preview_fd >= 0) ::close(cand_preview_fd);
    if (preview_fd >= 0) ::close(preview_fd);
    if (capture_fd >= 0) ::close(capture_fd);
    ::unlink(control_sock.c_str());
    if (!app_sock.empty()) ::unlink(app_sock.c_str());
    if (!app_preview_sock.empty()) ::unlink(app_preview_sock.c_str());
    if (!cand_app_sock.empty()) ::unlink(cand_app_sock.c_str());
    if (!cand_preview_sock.empty()) ::unlink(cand_preview_sock.c_str());
    if (!preview_sock.empty()) ::unlink(preview_sock.c_str());
    if (!capture_sock.empty()) ::unlink(capture_sock.c_str());
    return 0;
}

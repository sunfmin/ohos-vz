#define _GNU_SOURCE
#include "policy.h"
#include "release_policy.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool read_trim_file(const char *path, char *buf, size_t buf_sz) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, buf_sz - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return n > 0;
}

static int connect_unix(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void check_action_request(const char *dev_root, const char *project) {
    char app_dir[PATH_MAX], req_path[PATH_MAX], state_path[PATH_MAX];
    snprintf(app_dir, sizeof(app_dir), "%s/projects/%s/app", dev_root, project);
    snprintf(req_path, sizeof(req_path), "%s/preview/action.req", app_dir);
    snprintf(state_path, sizeof(state_path), "%s/current.state", app_dir);

    char req_buf[256], state_buf[2048];
    if (!read_trim_file(req_path, req_buf, sizeof(req_buf))) return;
    unlink(req_path);

    if (!read_trim_file(state_path, state_buf, sizeof(state_buf))) return;
    struct ohapp_state st;
    if (!ohapp_parse_state_kv(state_buf, &st)) return;
    if (strcmp(st.active, "candidate") != 0 || !ohapp_valid_nonce(st.trial_nonce)) return;

    char verb[16];
    if (!ohapp_validate_action_request(req_buf, st.trial_nonce, verb)) return;

    char ohapp_bin[PATH_MAX];
    snprintf(ohapp_bin, sizeof(ohapp_bin), "%s/runtime/bin/ohapp", dev_root);
    pid_t pid = fork();
    if (pid == 0) {
        execl(ohapp_bin, "ohapp", verb, project, (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
}

static bool write_all(int fd, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static void proxy_session(int client_fd, int backend_fd, const char *dev_root, const char *project) {
    uint8_t buf[65536];
    while (!g_stop) {
        check_action_request(dev_root, project);
        struct pollfd fds[2] = {
            { .fd = client_fd, .events = POLLIN, .revents = 0 },
            { .fd = backend_fd, .events = POLLIN, .revents = 0 },
        };
        int n = poll(fds, 2, 150);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) break;
        if (n == 0) continue;

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t r = recv(client_fd, buf, sizeof(buf), 0);
            if (r <= 0) break;
            if (!write_all(backend_fd, buf, (size_t)r)) break;
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t r = recv(backend_fd, buf, sizeof(buf), 0);
            if (r <= 0) break;
            if (!write_all(client_fd, buf, (size_t)r)) break;
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: ohpreview-relay <preview-files-dir> <dev-root>\n");
        return 2;
    }
    const char *files_dir = argv[1];
    const char *dev_root = argv[2];

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    struct stat dir_st;
    if (stat(files_dir, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
        fprintf(stderr, "ohpreview-relay: preview files dir missing: %s\n", files_dir);
        return 1;
    }

    char listen_path[PATH_MAX];
    snprintf(listen_path, sizeof(listen_path), "%s/rfb.sock", files_dir);
    unlink(listen_path);

    int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) {
        perror("socket");
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(listen_path) >= sizeof(addr.sun_path)) {
        close(srv);
        return 1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", listen_path);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(srv);
        return 1;
    }
    if (chown(listen_path, dir_st.st_uid, dir_st.st_gid) != 0) {
        perror("chown");
    }
    if (chmod(listen_path, 0600) != 0) {
        perror("chmod");
    }
    if (listen(srv, 4) != 0) {
        perror("listen");
        unlink(listen_path);
        close(srv);
        return 1;
    }

    char active_ptr_path[PATH_MAX];
    snprintf(active_ptr_path, sizeof(active_ptr_path), "%s/runtime/active-preview", dev_root);

    while (!g_stop) {
        char project[OHDEV_NAME_MAX + 1] = "";
        if (read_trim_file(active_ptr_path, project, sizeof(project)) && ohdev_valid_project_name(project)) {
            check_action_request(dev_root, project);
        }

        struct pollfd pfd = { .fd = srv, .events = POLLIN, .revents = 0 };
        int r = poll(&pfd, 1, 200);
        if (r <= 0) continue;
        int client_fd = accept(srv, NULL, NULL);
        if (client_fd < 0) continue;

        if (!read_trim_file(active_ptr_path, project, sizeof(project)) || !ohdev_valid_project_name(project)) {
            close(client_fd);
            continue;
        }
        char backend_sock[PATH_MAX];
        snprintf(backend_sock, sizeof(backend_sock), "%s/projects/%s/app/preview/rfb.sock", dev_root, project);
        int backend_fd = connect_unix(backend_sock);
        if (backend_fd < 0) {
            close(client_fd);
            continue;
        }
        proxy_session(client_fd, backend_fd, dev_root, project);
        close(backend_fd);
        close(client_fd);
    }

    unlink(listen_path);
    close(srv);
    return 0;
}

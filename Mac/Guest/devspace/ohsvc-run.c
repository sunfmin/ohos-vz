#define _GNU_SOURCE
#include "policy.h"
#include "service_policy.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_CONNS 64
#define RELAY_BUF_SZ 16384

static volatile sig_atomic_t g_stop = 0;

static void handle_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static void json_escape_append(FILE *f, const char *s) {
    fputc('"', f);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', f);
                fputc(*p, f);
            } else if (*p == '\n') {
                fputs("\\n", f);
            } else if (*p == '\r') {
                fputs("\\r", f);
            } else if (*p == '\t') {
                fputs("\\t", f);
            } else if (*p < 0x20) {
                fprintf(f, "\\u%04x", *p);
            } else {
                fputc(*p, f);
            }
        }
    }
    fputc('"', f);
}

struct svc_state {
    const char *project;
    const char *state_file;
    const char *log_file;
    const char *command_display;
    const char *conflict_owner;
    int preferred_port;
    int assigned_port;
    int internal_port;
    bool port_conflict_resolved;
    pid_t supervisor_pid;
    pid_t enter_pid;
    pid_t child_pid;
    long long started_at_ms;
    int exit_code;
};

static void write_state_json(const struct svc_state *st, const char *status, const char *last_error) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", st->state_file, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "{\n");
    fprintf(f, "  \"project\": "); json_escape_append(f, st->project); fprintf(f, ",\n");
    fprintf(f, "  \"status\": "); json_escape_append(f, status); fprintf(f, ",\n");
    fprintf(f, "  \"url\": \"http://127.0.0.1:%d\",\n", st->assigned_port);
    fprintf(f, "  \"bind_host\": \"127.0.0.1\",\n");
    fprintf(f, "  \"exposed_externally\": false,\n");
    fprintf(f, "  \"preferred_port\": %d,\n", st->preferred_port);
    fprintf(f, "  \"assigned_port\": %d,\n", st->assigned_port);
    fprintf(f, "  \"internal_port\": %d,\n", st->internal_port);
    fprintf(f, "  \"port_conflict_resolved\": %s,\n", st->port_conflict_resolved ? "true" : "false");
    fprintf(f, "  \"conflict_owner\": "); json_escape_append(f, st->conflict_owner ? st->conflict_owner : ""); fprintf(f, ",\n");
    fprintf(f, "  \"supervisor_pid\": %ld,\n", (long)st->supervisor_pid);
    fprintf(f, "  \"enter_pid\": %ld,\n", (long)st->enter_pid);
    fprintf(f, "  \"child_pid\": %ld,\n", (long)st->child_pid);
    fprintf(f, "  \"log_file\": "); json_escape_append(f, st->log_file); fprintf(f, ",\n");
    fprintf(f, "  \"command\": "); json_escape_append(f, st->command_display); fprintf(f, ",\n");
    fprintf(f, "  \"started_at_ms\": %lld,\n", st->started_at_ms);
    fprintf(f, "  \"updated_at_ms\": %lld,\n", now_ms());
    fprintf(f, "  \"exit_code\": %d,\n", st->exit_code);
    fprintf(f, "  \"last_error\": "); json_escape_append(f, last_error ? last_error : ""); fprintf(f, "\n");
    fprintf(f, "}\n");
    fclose(f);
    chmod(tmp, 0644);
    rename(tmp, st->state_file);
}

static bool read_file_buf(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t used = 0;
    while (used + 1 < sz) {
        ssize_t n = read(fd, buf + used, sz - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    return used > 0;
}

static int probe_child_listening_port(pid_t child_pid, int preferred_port) {
    char path[128];
    char buf[32768];
    int found = 0;
    snprintf(path, sizeof(path), "/proc/%ld/net/tcp", (long)child_pid);
    if (read_file_buf(path, buf, sizeof(buf))) {
        found = ohsvc_parse_proc_net_tcp_listening_port(buf, preferred_port);
        if (found == preferred_port) return found;
    }
    snprintf(path, sizeof(path), "/proc/%ld/net/tcp6", (long)child_pid);
    if (read_file_buf(path, buf, sizeof(buf))) {
        int found6 = ohsvc_parse_proc_net_tcp_listening_port(buf, preferred_port);
        if (found6 == preferred_port) return found6;
        if (found == 0) found = found6;
    }
    return found;
}

static int connect_in_child_netns(int host_netns_fd, int child_netns_fd, int port) {
    if (setns(child_netns_fd, CLONE_NEWNET) != 0) return -1;

    // Try IPv4 loopback first (also reaches dual-stack :: listeners on Linux).
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons((uint16_t)port);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            (void)setns(host_netns_fd, CLONE_NEWNET);
            return fd;
        }
        close(fd);
    }

    // Fallback to IPv6 loopback ::1 if listener is IPv6-only.
    fd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        struct sockaddr_in6 addr6;
        memset(&addr6, 0, sizeof(addr6));
        addr6.sin6_family = AF_INET6;
        addr6.sin6_addr = in6addr_loopback;
        addr6.sin6_port = htons((uint16_t)port);
        if (connect(fd, (struct sockaddr *)&addr6, sizeof(addr6)) == 0) {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            (void)setns(host_netns_fd, CLONE_NEWNET);
            return fd;
        }
        close(fd);
    }

    (void)setns(host_netns_fd, CLONE_NEWNET);
    return -1;
}

struct relay_conn {
    int client_fd;
    int target_fd;
    char c2t[RELAY_BUF_SZ];
    size_t c2t_len;
    bool client_eof;
    char t2c[RELAY_BUF_SZ];
    size_t t2c_len;
    bool target_eof;
};

static void close_conn(struct relay_conn *c) {
    if (c->client_fd >= 0) close(c->client_fd);
    if (c->target_fd >= 0) close(c->target_fd);
    memset(c, 0, sizeof(*c));
    c->client_fd = -1;
    c->target_fd = -1;
}

static void stop_child_cleanly(pid_t enter_pid, pid_t child_pid) {
    if (child_pid > 0) kill(child_pid, SIGTERM);
    if (enter_pid > 0) kill(enter_pid, SIGTERM);
    for (int i = 0; i < 25; ++i) {
        int st = 0;
        if (enter_pid > 0 && waitpid(enter_pid, &st, WNOHANG) == enter_pid) {
            enter_pid = -1;
            break;
        }
        if (child_pid > 0 && kill(child_pid, 0) != 0 && errno == ESRCH) {
            child_pid = -1;
            if (enter_pid <= 0) break;
        }
        usleep(100000);
    }
    // Killing PID 1 of the child's CLONE_NEWPID namespace atomically terminates all descendants.
    if (child_pid > 0) kill(child_pid, SIGKILL);
    if (enter_pid > 0) {
        kill(enter_pid, SIGKILL);
        int st = 0;
        waitpid(enter_pid, &st, 0);
    }
}

static void usage(void) {
    fprintf(stderr,
            "Usage: ohsvc-run --project NAME --state-file FILE --log-file FILE --ohdev-enter BIN\n"
            "                 --workdir DIR --preferred-port N --assigned-port N\n"
            "                 [--conflict-owner NAME] [--data-env KEY=VAL] -- CMD [ARGS...]\n");
    exit(2);
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--pick-port") == 0) {
        int preferred = atoi(argv[2]);
        int reserved[128];
        size_t rcount = 0;
        for (int i = 3; i < argc && rcount < 128; ++i) {
            int p = atoi(argv[i]);
            if (ohsvc_valid_port(p)) reserved[rcount++] = p;
        }
        bool conflict = false;
        int picked = ohsvc_pick_free_loopback_port(preferred, 200, reserved, rcount, &conflict);
        if (picked < 0) return 1;
        printf("%d %s\n", picked, conflict ? "conflict" : "clean");
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    (void)setsid();
    for (int fd = 3; fd < 256; ++fd) close(fd);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    const char *project = NULL;
    const char *state_file = NULL;
    const char *log_file = NULL;
    const char *ohdev_enter = "/data/dev/runtime/bin/ohdev-enter";
    const char *workdir = "/workspace";
    const char *conflict_owner = "";
    const char *data_env = NULL;
    int preferred_port = 3000;
    int assigned_port = 3000;
    int cmd_index = -1;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            project = argv[++i];
        } else if (strcmp(argv[i], "--state-file") == 0 && i + 1 < argc) {
            state_file = argv[++i];
        } else if (strcmp(argv[i], "--log-file") == 0 && i + 1 < argc) {
            log_file = argv[++i];
        } else if (strcmp(argv[i], "--ohdev-enter") == 0 && i + 1 < argc) {
            ohdev_enter = argv[++i];
        } else if (strcmp(argv[i], "--workdir") == 0 && i + 1 < argc) {
            workdir = argv[++i];
        } else if (strcmp(argv[i], "--conflict-owner") == 0 && i + 1 < argc) {
            conflict_owner = argv[++i];
        } else if (strcmp(argv[i], "--data-env") == 0 && i + 1 < argc) {
            data_env = argv[++i];
        } else if (strcmp(argv[i], "--preferred-port") == 0 && i + 1 < argc) {
            preferred_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--assigned-port") == 0 && i + 1 < argc) {
            assigned_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--") == 0) {
            cmd_index = i + 1;
            break;
        } else {
            usage();
        }
    }

    if (!project || !state_file || !log_file || cmd_index < 0 || cmd_index >= argc ||
        !ohsvc_valid_port(assigned_port)) {
        usage();
    }

    char cmd_disp[512] = "";
    size_t dpos = 0;
    for (int i = cmd_index; i < argc && dpos + 2 < sizeof(cmd_disp); ++i) {
        if (i > cmd_index) cmd_disp[dpos++] = ' ';
        size_t l = strlen(argv[i]);
        if (dpos + l >= sizeof(cmd_disp)) l = sizeof(cmd_disp) - 1 - dpos;
        memcpy(cmd_disp + dpos, argv[i], l);
        dpos += l;
        cmd_disp[dpos] = '\0';
    }

    struct svc_state st;
    memset(&st, 0, sizeof(st));
    st.project = project;
    st.state_file = state_file;
    st.log_file = log_file;
    st.command_display = cmd_disp;
    st.conflict_owner = conflict_owner;
    st.preferred_port = preferred_port;
    st.assigned_port = assigned_port;
    st.port_conflict_resolved = (assigned_port != preferred_port);
    st.supervisor_pid = getpid();
    st.started_at_ms = now_ms();

    // Bind loopback-only listener strictly on 127.0.0.1:<assigned_port> in host netns.
    int listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) {
        write_state_json(&st, "failed", "socket() failed");
        return 1;
    }
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in laddr;
    memset(&laddr, 0, sizeof(laddr));
    laddr.sin_family = AF_INET;
    laddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    laddr.sin_port = htons((uint16_t)assigned_port);
    if (bind(listen_fd, (struct sockaddr *)&laddr, sizeof(laddr)) != 0) {
        char err[160];
        snprintf(err, sizeof(err), "bind 127.0.0.1:%d failed: %s", assigned_port, strerror(errno));
        write_state_json(&st, "failed", err);
        close(listen_fd);
        return 1;
    }
    if (listen(listen_fd, 64) != 0) {
        write_state_json(&st, "failed", "listen() failed");
        close(listen_fd);
        return 1;
    }

    int host_netns_fd = open("/proc/self/ns/net", O_RDONLY | O_CLOEXEC);
    if (host_netns_fd < 0) {
        write_state_json(&st, "failed", "cannot open /proc/self/ns/net");
        close(listen_fd);
        return 1;
    }

    char child_pid_file[PATH_MAX];
    snprintf(child_pid_file, sizeof(child_pid_file), "%s.child.pid", state_file);
    unlink(child_pid_file);

    write_state_json(&st, "starting", "");

    int log_fd = open(log_file, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (log_fd < 0) {
        write_state_json(&st, "failed", "cannot open service log file");
        close(host_netns_fd);
        close(listen_fd);
        return 1;
    }

    char port_env[64];
    snprintf(port_env, sizeof(port_env), "PORT=%d", assigned_port);

    pid_t enter_pid = fork();
    if (enter_pid < 0) {
        write_state_json(&st, "failed", "fork failed");
        close(log_fd);
        close(host_netns_fd);
        close(listen_fd);
        return 1;
    }
    if (enter_pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(log_fd, STDOUT_FILENO);
        dup2(log_fd, STDERR_FILENO);
        close(log_fd);
        close(listen_fd);
        close(host_netns_fd);

        char *cargv[64];
        int ci = 0;
        cargv[ci++] = (char *)ohdev_enter;
        cargv[ci++] = (char *)"--project";
        cargv[ci++] = (char *)project;
        cargv[ci++] = (char *)"--workdir";
        cargv[ci++] = (char *)workdir;
        cargv[ci++] = (char *)"--netns-loopback";
        cargv[ci++] = (char *)"--pid-file";
        cargv[ci++] = child_pid_file;
        cargv[ci++] = (char *)"--env";
        cargv[ci++] = (char *)"HOST=127.0.0.1";
        cargv[ci++] = (char *)"--env";
        cargv[ci++] = port_env;
        if (data_env && data_env[0]) {
            cargv[ci++] = (char *)"--env";
            cargv[ci++] = (char *)data_env;
        }
        cargv[ci++] = (char *)"--";
        for (int k = cmd_index; k < argc && ci < 63; ++k) {
            cargv[ci++] = argv[k];
        }
        cargv[ci] = NULL;
        execv(ohdev_enter, cargv);
        fprintf(stderr, "ohsvc-run: exec %s failed: %s\n", ohdev_enter, strerror(errno));
        _exit(127);
    }

    close(log_fd);
    st.enter_pid = enter_pid;

    // Wait for child PID inside CLONE_NEWNET + CLONE_NEWPID and its TCP listener.
    int child_netns_fd = -1;
    for (int i = 0; i < 150 && !g_stop; ++i) {
        int wst = 0;
        if (waitpid(enter_pid, &wst, WNOHANG) == enter_pid) {
            st.exit_code = WIFEXITED(wst) ? WEXITSTATUS(wst) : 128;
            write_state_json(&st, "failed", "service exited during startup (see service log)");
            unlink(child_pid_file);
            close(host_netns_fd);
            close(listen_fd);
            return 1;
        }
        if (st.child_pid <= 0) {
            char pbuf[64];
            if (read_file_buf(child_pid_file, pbuf, sizeof(pbuf))) {
                long cp = strtol(pbuf, NULL, 10);
                if (cp > 0) {
                    st.child_pid = (pid_t)cp;
                    char ns_path[128];
                    snprintf(ns_path, sizeof(ns_path), "/proc/%ld/ns/net", cp);
                    child_netns_fd = open(ns_path, O_RDONLY | O_CLOEXEC);
                }
            }
        }
        if (st.child_pid > 0) {
            int lp = probe_child_listening_port(st.child_pid, assigned_port);
            if (lp == 0 && preferred_port != assigned_port) {
                lp = probe_child_listening_port(st.child_pid, preferred_port);
            }
            if (lp > 0) {
                st.internal_port = lp;
                break;
            }
        }
        usleep(100000);
    }

    if (g_stop || st.child_pid <= 0 || child_netns_fd < 0 || st.internal_port <= 0) {
        stop_child_cleanly(enter_pid, st.child_pid);
        write_state_json(&st, "failed",
                         st.internal_port <= 0 ? "service did not open a local TCP port within 15s"
                                               : "failed to attach child loopback namespace");
        unlink(child_pid_file);
        if (child_netns_fd >= 0) close(child_netns_fd);
        close(host_netns_fd);
        close(listen_fd);
        return 1;
    }

    write_state_json(&st, "running", "");

    struct relay_conn conns[MAX_CONNS];
    for (int i = 0; i < MAX_CONNS; ++i) {
        memset(&conns[i], 0, sizeof(conns[i]));
        conns[i].client_fd = -1;
        conns[i].target_fd = -1;
    }

    while (!g_stop) {
        int wst = 0;
        if (waitpid(enter_pid, &wst, WNOHANG) == enter_pid) {
            st.exit_code = WIFEXITED(wst) ? WEXITSTATUS(wst) : 128;
            write_state_json(&st, "failed", "service process exited unexpectedly");
            enter_pid = -1;
            break;
        }

        struct pollfd pfds[1 + MAX_CONNS * 2];
        int pmap_idx[1 + MAX_CONNS * 2];
        int pmap_side[1 + MAX_CONNS * 2];
        nfds_t nfds = 0;

        pfds[nfds].fd = listen_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        pmap_idx[nfds] = -1;
        pmap_side[nfds] = 0;
        nfds++;

        for (int i = 0; i < MAX_CONNS; ++i) {
            if (conns[i].client_fd >= 0) {
                short ev = 0;
                if (!conns[i].client_eof && conns[i].c2t_len < RELAY_BUF_SZ) ev |= POLLIN;
                if (conns[i].t2c_len > 0) ev |= POLLOUT;
                if (ev) {
                    pfds[nfds].fd = conns[i].client_fd;
                    pfds[nfds].events = ev;
                    pfds[nfds].revents = 0;
                    pmap_idx[nfds] = i;
                    pmap_side[nfds] = 1;
                    nfds++;
                }
            }
            if (conns[i].target_fd >= 0) {
                short ev = 0;
                if (!conns[i].target_eof && conns[i].t2c_len < RELAY_BUF_SZ) ev |= POLLIN;
                if (conns[i].c2t_len > 0) ev |= POLLOUT;
                if (ev) {
                    pfds[nfds].fd = conns[i].target_fd;
                    pfds[nfds].events = ev;
                    pfds[nfds].revents = 0;
                    pmap_idx[nfds] = i;
                    pmap_side[nfds] = 2;
                    nfds++;
                }
            }
        }

        int rc = poll(pfds, nfds, 250);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;

        if (pfds[0].revents & POLLIN) {
            for (;;) {
                int cfd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (cfd < 0) break;
                int slot = -1;
                for (int i = 0; i < MAX_CONNS; ++i) {
                    if (conns[i].client_fd < 0) {
                        slot = i;
                        break;
                    }
                }
                if (slot < 0) {
                    close(cfd);
                    continue;
                }
                int tfd = connect_in_child_netns(host_netns_fd, child_netns_fd, st.internal_port);
                if (tfd < 0) {
                    close(cfd);
                    continue;
                }
                conns[slot].client_fd = cfd;
                conns[slot].target_fd = tfd;
                conns[slot].c2t_len = 0;
                conns[slot].t2c_len = 0;
                conns[slot].client_eof = false;
                conns[slot].target_eof = false;
            }
        }

        for (nfds_t k = 1; k < nfds; ++k) {
            if (!pfds[k].revents) continue;
            int idx = pmap_idx[k];
            int side = pmap_side[k];
            struct relay_conn *c = &conns[idx];
            if (c->client_fd < 0 || c->target_fd < 0) continue;

            if (pfds[k].revents & (POLLERR | POLLNVAL)) {
                close_conn(c);
                continue;
            }
            if (side == 1) {
                if (pfds[k].revents & (POLLIN | POLLHUP)) {
                    ssize_t n = read(c->client_fd, c->c2t + c->c2t_len, RELAY_BUF_SZ - c->c2t_len);
                    if (n > 0) c->c2t_len += (size_t)n;
                    else if (n == 0 || (errno != EAGAIN && errno != EINTR)) c->client_eof = true;
                }
                if (pfds[k].revents & POLLOUT) {
                    ssize_t n = write(c->client_fd, c->t2c, c->t2c_len);
                    if (n > 0) {
                        memmove(c->t2c, c->t2c + n, c->t2c_len - (size_t)n);
                        c->t2c_len -= (size_t)n;
                    } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
                        close_conn(c);
                        continue;
                    }
                }
            } else if (side == 2) {
                if (pfds[k].revents & (POLLIN | POLLHUP)) {
                    ssize_t n = read(c->target_fd, c->t2c + c->t2c_len, RELAY_BUF_SZ - c->t2c_len);
                    if (n > 0) c->t2c_len += (size_t)n;
                    else if (n == 0 || (errno != EAGAIN && errno != EINTR)) c->target_eof = true;
                }
                if (pfds[k].revents & POLLOUT) {
                    ssize_t n = write(c->target_fd, c->c2t, c->c2t_len);
                    if (n > 0) {
                        memmove(c->c2t, c->c2t + n, c->c2t_len - (size_t)n);
                        c->c2t_len -= (size_t)n;
                    } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
                        close_conn(c);
                        continue;
                    }
                }
            }
            if (c->client_eof && c->c2t_len == 0) shutdown(c->target_fd, SHUT_WR);
            if (c->target_eof && c->t2c_len == 0) shutdown(c->client_fd, SHUT_WR);
            if ((c->client_eof && c->target_eof && c->c2t_len == 0 && c->t2c_len == 0)) {
                close_conn(c);
            }
        }
    }

    for (int i = 0; i < MAX_CONNS; ++i) close_conn(&conns[i]);
    if (enter_pid > 0) {
        stop_child_cleanly(enter_pid, st.child_pid);
        write_state_json(&st, "stopped", "");
    }
    unlink(child_pid_file);
    close(child_netns_fd);
    close(host_netns_fd);
    close(listen_fd);
    return 0;
}

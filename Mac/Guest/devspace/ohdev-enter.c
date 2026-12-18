#define _GNU_SOURCE
#include "policy.h"

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <net/if.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_child_pid = -1;

static void forward_signal(int sig) {
    pid_t pid = (pid_t)g_child_pid;
    if (pid > 0) kill(pid, sig);
}

static void die_msg(const char *msg) {
    fprintf(stderr, "ohdev-enter: %s\n", msg);
    _exit(126);
}

static void die_errno(const char *ctx) {
    fprintf(stderr, "ohdev-enter: %s: %s\n", ctx, strerror(errno));
    _exit(126);
}

static void join_path(char *out, size_t out_sz, const char *root, const char *rel) {
    int n;
    if (strcmp(root, "/") == 0) {
        n = snprintf(out, out_sz, "%s", rel);
    } else {
        n = snprintf(out, out_sz, "%s%s", root, rel);
    }
    if (n < 0 || (size_t)n >= out_sz) die_msg("path too long");
}

static bool is_real_dir(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_real_file(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void mkdir_checked(const char *path, mode_t mode) {
    if (mkdir(path, mode) != 0 && errno != EEXIST) die_errno(path);
    if (chmod(path, mode) != 0) die_errno(path);
}

static void write_text_file(const char *path, const char *content, mode_t mode) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) die_errno(path);
    size_t len = strlen(content);
    const char *p = content;
    while (len > 0) {
        ssize_t k = write(fd, p, len);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            close(fd);
            die_errno(path);
        }
        p += k;
        len -= (size_t)k;
    }
    if (fchmod(fd, mode) != 0) {
        close(fd);
        die_errno(path);
    }
    close(fd);
}

static void copy_file_if_present_sized(const char *src, const char *dst, mode_t mode,
                                       off_t max_size, uid_t uid, gid_t gid, bool set_owner) {
    int in_fd = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in_fd < 0) return;
    struct stat st;
    if (fstat(in_fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > max_size) {
        close(in_fd);
        return;
    }
    int out_fd = open(dst, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (out_fd < 0) {
        close(in_fd);
        die_errno(dst);
    }
    char buf[4096];
    for (;;) {
        ssize_t n = read(in_fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        const char *p = buf;
        size_t left = (size_t)n;
        while (left > 0) {
            ssize_t k = write(out_fd, p, left);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) {
                close(in_fd);
                close(out_fd);
                die_errno(dst);
            }
            p += k;
            left -= (size_t)k;
        }
    }
    close(in_fd);
    if (fchmod(out_fd, mode) != 0) {
        close(out_fd);
        die_errno(dst);
    }
    if (set_owner && fchown(out_fd, uid, gid) != 0) {
        close(out_fd);
        die_errno(dst);
    }
    close(out_fd);
}

static void copy_file_if_present(const char *src, const char *dst, mode_t mode) {
    copy_file_if_present_sized(src, dst, mode, 65536, 0, 0, false);
}

static void bind_mount(const char *src, const char *dst, bool readonly) {
    if (mount(src, dst, NULL, MS_BIND, NULL) != 0) die_errno(dst);
    unsigned long flags = MS_BIND | MS_REMOUNT | MS_NOSUID | MS_NODEV;
    if (readonly) flags |= MS_RDONLY;
    if (mount(NULL, dst, NULL, flags, NULL) != 0) die_errno(dst);
}

static void bind_device(const char *src, const char *dst) {
    int fd = open(dst, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (fd < 0) die_errno(dst);
    close(fd);
    if (mount(src, dst, NULL, MS_BIND, NULL) != 0) die_errno(dst);
}

static void close_extra_fds(int keep_fd) {
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) {
        for (int fd = 3; fd < 1024; ++fd) {
            if (fd != keep_fd) close(fd);
        }
        return;
    }
    int dir_fd = dirfd(dir);
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        uint32_t fd_u32 = 0;
        if (!ohdev_parse_u32(ent->d_name, &fd_u32)) continue;
        int fd = (int)fd_u32;
        if (fd >= 3 && fd != dir_fd && fd != keep_fd) close(fd);
    }
    closedir(dir);
}

static bool read_small_file(const char *path, char *buf, size_t buf_sz) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return false;
    }
    size_t used = 0;
    while (used + 1 < buf_sz) {
        ssize_t n = read(fd, buf + used, buf_sz - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    return true;
}

static void trim_whitespace(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

static bool valid_proxy_url(const char *s) {
    if (!s || !s[0]) return false;
    size_t len = strlen(s);
    if (len < 10 || len > 128) return false;
    if (strncmp(s, "http://", 7) != 0 && strncmp(s, "https://", 8) != 0 &&
        strncmp(s, "socks5://", 9) != 0) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == ':' || c == '/' || c == '.' || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

static void verify_project_dir(const char *path, uid_t uid, gid_t gid) {
    struct stat st;
    if (lstat(path, &st) != 0) die_errno(path);
    if (!S_ISDIR(st.st_mode)) die_msg("project directory is not a real directory");
    if (st.st_uid != uid || st.st_gid != gid) die_msg("project directory owner mismatch");
    if ((st.st_mode & 07777) != 0700) die_msg("project directory must have mode 0700");
}

static void bring_up_loopback(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) die_errno("socket loopback");
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, "lo", IFNAMSIZ - 1);
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) != 0) {
        close(fd);
        die_errno("SIOCGIFFLAGS lo");
    }
    ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
    if (ioctl(fd, SIOCSIFFLAGS, &ifr) != 0) {
        close(fd);
        die_errno("SIOCSIFFLAGS lo");
    }
    close(fd);
}

static bool parse_toolchain_env_file(const char *path,
                                     char *tc_path_out, size_t tc_path_sz,
                                     char *tc_lib_out, size_t tc_lib_sz,
                                     char *goroot_out, size_t goroot_sz,
                                     char *pyhome_out, size_t pyhome_sz) {
    tc_path_out[0] = '\0';
    tc_lib_out[0] = '\0';
    goroot_out[0] = '\0';
    pyhome_out[0] = '\0';
    char buf[2048];
    if (!read_small_file(path, buf, sizeof(buf))) return false;
    char *p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        trim_whitespace(p);
        if (strncmp(p, "TOOLCHAIN_PATH=", 15) == 0) {
            const char *v = p + 15;
            if (ohdev_valid_toolchain_path(v)) {
                snprintf(tc_path_out, tc_path_sz, "%s", v);
            }
        } else if (strncmp(p, "TOOLCHAIN_LIB_PATH=", 19) == 0) {
            const char *v = p + 19;
            if (ohdev_valid_toolchain_path(v)) {
                snprintf(tc_lib_out, tc_lib_sz, "%s", v);
            }
        } else if (strncmp(p, "GOROOT=", 7) == 0) {
            const char *v = p + 7;
            if (ohdev_valid_goroot(v)) {
                snprintf(goroot_out, goroot_sz, "%s", v);
            }
        } else if (strncmp(p, "PYTHONHOME=", 11) == 0) {
            const char *v = p + 11;
            if (ohdev_valid_pythonhome(v)) {
                snprintf(pyhome_out, pyhome_sz, "%s", v);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return tc_path_out[0] != '\0' || goroot_out[0] != '\0';
}

static void resolve_exec_path(const char *cmd, bool agent_guard, const char *tc_path,
                              char *out, size_t out_sz) {
    if (strchr(cmd, '/')) {
        int n = snprintf(out, out_sz, "%s", cmd);
        if (n < 0 || (size_t)n >= out_sz) die_msg("command path too long");
        return;
    }
    if (agent_guard) {
        int n = snprintf(out, out_sz, "/opt/agent/guard-bin/%s", cmd);
        if (n > 0 && (size_t)n < out_sz && access(out, X_OK) == 0) return;
        n = snprintf(out, out_sz, "/opt/codex/bin/%s", cmd);
        if (n > 0 && (size_t)n < out_sz && access(out, X_OK) == 0) return;
    }
    if (tc_path && tc_path[0]) {
        const char *p = tc_path;
        while (*p) {
            const char *colon = strchr(p, ':');
            size_t len = colon ? (size_t)(colon - p) : strlen(p);
            if (len > 0 && len < 200) {
                char seg[220];
                memcpy(seg, p, len);
                seg[len] = '\0';
                int n = snprintf(out, out_sz, "%s/%s", seg, cmd);
                if (n > 0 && (size_t)n < out_sz && access(out, X_OK) == 0) return;
            }
            if (!colon) break;
            p = colon + 1;
        }
    }
    static const char *const std_dirs[] = {
        "/opt/ohsdk/bin", "/opt/ohsdk/usr/lib/jvm/java-17-openjdk/bin",
        "/opt/ohsdk/usr/bin", "/opt/dev/bin", "/opt/zig", "/opt/codex/bin",
        "/usr/bin", "/bin"
    };
    for (size_t i = 0; i < sizeof(std_dirs) / sizeof(std_dirs[0]); ++i) {
        int n = snprintf(out, out_sz, "%s/%s", std_dirs[i], cmd);
        if (n > 0 && (size_t)n < out_sz && access(out, X_OK) == 0) return;
    }
    fprintf(stderr, "ohdev-enter: command not found: %s\n", cmd);
    _exit(127);
}

static void drop_privileges(uid_t uid, gid_t gid) {
    for (int cap = 0; cap <= 64; ++cap) {
        (void)prctl(PR_CAPBSET_DROP, cap, 0, 0, 0);
    }
    if (setgroups(0, NULL) != 0) die_errno("setgroups");
    if (setresgid(gid, gid, gid) != 0) die_errno("setresgid");
    if (setresuid(uid, uid, uid) != 0) die_errno("setresuid");
    if (getuid() != uid || geteuid() != uid || getgid() != gid || getegid() != gid || uid == 0) {
        die_msg("privilege drop verification failed");
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) die_errno("PR_SET_NO_NEW_PRIVS");
}

static void usage(void) {
    fprintf(stderr,
            "Usage: ohdev-enter [--host-root DIR] [--project NAME] [--task-copy ID] [--mount-primary-ro]\n"
            "                   [--policy FILE | --policy-dir DIR] [--workdir DIR] [--codex-auth DIR]\n"
            "                   [--evidence-file FILE] [--task-id ID] [--audit-fd N]\n"
            "                   [--env KEY=VAL] [--netns-loopback] [--pid-file PATH] [--agent-guard]\n"
            "                   [--shell | -- CMD [ARGS...]]\n");
    _exit(2);
}

int main(int argc, char **argv) {
    const char *host_root = "/";
    const char *project_arg = NULL;
    const char *task_copy = NULL;
    bool mount_primary_ro = false;
    const char *policy_file = NULL;
    const char *policy_dir = NULL;
    const char *workdir_arg = NULL;
    const char *codex_auth_dir = NULL;
    const char *evidence_file = NULL;
    const char *task_id = NULL;
    const char *pid_file = NULL;
    const char *extra_envs[16];
    int extra_env_count = 0;
    int audit_fd = -1;
    bool agent_guard = false;
    bool netns_loopback = false;
    bool interactive_shell = false;
    int cmd_index = -1;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--host-root") == 0) {
            if (++i >= argc) usage();
            host_root = argv[i];
        } else if (strcmp(argv[i], "--project") == 0) {
            if (++i >= argc) usage();
            project_arg = argv[i];
        } else if (strcmp(argv[i], "--task-copy") == 0) {
            if (++i >= argc) usage();
            task_copy = argv[i];
        } else if (strcmp(argv[i], "--mount-primary-ro") == 0) {
            mount_primary_ro = true;
        } else if (strcmp(argv[i], "--policy") == 0) {
            if (++i >= argc) usage();
            policy_file = argv[i];
        } else if (strcmp(argv[i], "--policy-dir") == 0) {
            if (++i >= argc) usage();
            policy_dir = argv[i];
        } else if (strcmp(argv[i], "--workdir") == 0) {
            if (++i >= argc) usage();
            workdir_arg = argv[i];
        } else if (strcmp(argv[i], "--codex-auth") == 0) {
            if (++i >= argc) usage();
            codex_auth_dir = argv[i];
        } else if (strcmp(argv[i], "--evidence-file") == 0) {
            if (++i >= argc) usage();
            evidence_file = argv[i];
        } else if (strcmp(argv[i], "--task-id") == 0) {
            if (++i >= argc) usage();
            task_id = argv[i];
        } else if (strcmp(argv[i], "--pid-file") == 0) {
            if (++i >= argc) usage();
            pid_file = argv[i];
        } else if (strcmp(argv[i], "--env") == 0) {
            if (++i >= argc) usage();
            if (!ohdev_valid_extra_env(argv[i])) die_msg("invalid or disallowed --env entry");
            if (extra_env_count >= 16) die_msg("too many --env entries");
            extra_envs[extra_env_count++] = argv[i];
        } else if (strcmp(argv[i], "--netns-loopback") == 0) {
            netns_loopback = true;
        } else if (strcmp(argv[i], "--audit-fd") == 0) {
            if (++i >= argc) usage();
            uint32_t fd_val = 0;
            if (!ohdev_parse_u32(argv[i], &fd_val) || fd_val < 3 || fd_val > 1023) {
                die_msg("invalid audit-fd");
            }
            audit_fd = (int)fd_val;
        } else if (strcmp(argv[i], "--agent-guard") == 0) {
            agent_guard = true;
        } else if (strcmp(argv[i], "--shell") == 0) {
            interactive_shell = true;
        } else if (strcmp(argv[i], "--") == 0) {
            cmd_index = i + 1;
            break;
        } else {
            usage();
        }
    }

    if (task_id && !ohdev_valid_project_name(task_id)) die_msg("invalid task-id");
    if (task_copy && !ohdev_valid_project_name(task_copy)) die_msg("invalid task-copy");
    if (mount_primary_ro && !task_copy) die_msg("--mount-primary-ro requires --task-copy");

    if (!interactive_shell && (cmd_index < 0 || cmd_index >= argc)) {
        interactive_shell = true;
    }

    if (host_root[0] != '/' || !is_real_dir(host_root)) die_msg("invalid host-root");

    char project[OHDEV_NAME_MAX + 1];
    if (project_arg) {
        if (!ohdev_valid_project_name(project_arg)) die_msg("invalid project name");
        strncpy(project, project_arg, OHDEV_NAME_MAX);
        project[OHDEV_NAME_MAX] = '\0';
    } else {
        char active_path[PATH_MAX];
        join_path(active_path, sizeof(active_path), host_root, "/data/dev/runtime/active-project");
        char active_buf[128];
        if (read_small_file(active_path, active_buf, sizeof(active_buf))) {
            trim_whitespace(active_buf);
            if (!ohdev_valid_project_name(active_buf)) die_msg("invalid active-project");
            strncpy(project, active_buf, OHDEV_NAME_MAX);
            project[OHDEV_NAME_MAX] = '\0';
        } else {
            strcpy(project, "default");
        }
    }

    char meta_rel[PATH_MAX];
    char meta_path[PATH_MAX];
    snprintf(meta_rel, sizeof(meta_rel), "/data/dev/projects/%s/meta", project);
    join_path(meta_path, sizeof(meta_path), host_root, meta_rel);
    char meta_buf[1024];
    if (!read_small_file(meta_path, meta_buf, sizeof(meta_buf))) {
        fprintf(stderr, "ohdev-enter: project '%s' is not initialized (%s)\n", project, meta_path);
        return 126;
    }
    struct ohdev_project_meta meta;
    if (!ohdev_parse_meta(meta_buf, project, &meta)) die_msg("invalid project metadata");

    char proj_ws_rel[PATH_MAX], proj_primary_ws_rel[PATH_MAX], proj_home_rel[PATH_MAX], proj_app_rel[PATH_MAX];
    char proj_ws[PATH_MAX], proj_primary_ws[PATH_MAX], proj_home[PATH_MAX], proj_app[PATH_MAX];
    snprintf(proj_primary_ws_rel, sizeof(proj_primary_ws_rel), "/data/dev/projects/%s/workspace", project);
    join_path(proj_primary_ws, sizeof(proj_primary_ws), host_root, proj_primary_ws_rel);
    if (task_copy) {
        snprintf(proj_ws_rel, sizeof(proj_ws_rel), "/data/dev/projects/%s/tasks/%s/workspace", project, task_copy);
    } else {
        snprintf(proj_ws_rel, sizeof(proj_ws_rel), "/data/dev/projects/%s/workspace", project);
    }
    snprintf(proj_home_rel, sizeof(proj_home_rel), "/data/dev/projects/%s/home", project);
    snprintf(proj_app_rel, sizeof(proj_app_rel), "/data/dev/projects/%s/app", project);
    join_path(proj_ws, sizeof(proj_ws), host_root, proj_ws_rel);
    join_path(proj_home, sizeof(proj_home), host_root, proj_home_rel);
    join_path(proj_app, sizeof(proj_app), host_root, proj_app_rel);
    verify_project_dir(proj_ws, (uid_t)meta.uid, (gid_t)meta.gid);
    if (mount_primary_ro) {
        verify_project_dir(proj_primary_ws, (uid_t)meta.uid, (gid_t)meta.gid);
    }
    verify_project_dir(proj_home, (uid_t)meta.uid, (gid_t)meta.gid);
    bool has_proj_app = false;
    {
        struct stat app_st;
        if (lstat(proj_app, &app_st) == 0) {
            verify_project_dir(proj_app, (uid_t)meta.uid, (gid_t)meta.gid);
            has_proj_app = true;
        }
    }

    // Prefer reusing existing ARM64 Alpine userland under /data/tools/ghostty;
    // fall back to standalone runtime base when installed on a bare image.
    char base_root[PATH_MAX], base_probe[PATH_MAX];
    join_path(base_root, sizeof(base_root), host_root, "/data/tools/ghostty");
    snprintf(base_probe, sizeof(base_probe), "%s/bin/busybox", base_root);
    if (!is_real_file(base_probe)) {
        join_path(base_root, sizeof(base_root), host_root, "/data/dev/runtime/base");
        snprintf(base_probe, sizeof(base_probe), "%s/bin/busybox", base_root);
        if (!is_real_file(base_probe)) die_msg("no ARM64 Linux base userland found");
    }

    char tools_dir[PATH_MAX], zig_dir[PATH_MAX], sources_dir[PATH_MAX], mnt_dir[PATH_MAX];
    char codex_dir[PATH_MAX], agent_dir[PATH_MAX], toolchains_dir[PATH_MAX], shared_cache_dir[PATH_MAX], ohsdk_dir[PATH_MAX];
    join_path(tools_dir, sizeof(tools_dir), host_root, "/data/dev/runtime/tools/usr");
    join_path(zig_dir, sizeof(zig_dir), host_root, "/data/dev/runtime/zig");
    join_path(codex_dir, sizeof(codex_dir), host_root, "/data/dev/runtime/codex");
    join_path(agent_dir, sizeof(agent_dir), host_root, "/data/dev/runtime/agent");
    join_path(toolchains_dir, sizeof(toolchains_dir), host_root, "/data/dev/runtime/toolchains");
    join_path(shared_cache_dir, sizeof(shared_cache_dir), host_root, "/data/dev/cache");
    join_path(ohsdk_dir, sizeof(ohsdk_dir), host_root, "/data/dev/runtime/ohsdk");
    join_path(sources_dir, sizeof(sources_dir), host_root, "/data/dev/sources");
    join_path(mnt_dir, sizeof(mnt_dir), host_root, "/data/dev/runtime/.mnt");
    if (!is_real_dir(tools_dir)) die_msg("dev tools runtime missing");
    if (!is_real_dir(zig_dir)) die_msg("zig runtime missing");
    if (!is_real_dir(mnt_dir)) die_msg("runtime mountpoint missing");
    bool has_ohsdk = is_real_dir(ohsdk_dir);

    char tc_env_rel[PATH_MAX], tc_env_path[PATH_MAX];
    char tc_path[512] = "";
    char tc_lib_path[512] = "";
    char tc_goroot[200] = "";
    char tc_pyhome[200] = "";
    snprintf(tc_env_rel, sizeof(tc_env_rel), "/data/dev/projects/%s/toolchain.env", project);
    join_path(tc_env_path, sizeof(tc_env_path), host_root, tc_env_rel);
    if (!parse_toolchain_env_file(tc_env_path, tc_path, sizeof(tc_path),
                                  tc_lib_path, sizeof(tc_lib_path),
                                  tc_goroot, sizeof(tc_goroot),
                                  tc_pyhome, sizeof(tc_pyhome))) {
        char def_bin[PATH_MAX];
        snprintf(def_bin, sizeof(def_bin), "%s/default/bin", toolchains_dir);
        if (is_real_dir(def_bin)) {
            snprintf(tc_path, sizeof(tc_path), "/opt/toolchains/default/bin");
        }
    }

    const char *caller_term = getenv("TERM");
    char env_storage[80][256];
    char *envp[80];
    int env_count = ohdev_build_env(project, caller_term, env_storage, 80, envp);
    if (env_count < 0) {
        die_msg("failed to construct clean environment");
    }
    if (task_copy) {
        for (int ei = 0; ei < env_count; ++ei) {
            if (strncmp(envp[ei], "PS1=", 4) == 0) {
                snprintf(env_storage[ei], 256, "PS1=dev-%s[%s]:\\w$ ", project, task_copy);
            }
        }
        snprintf(env_storage[env_count], 256, "OHDEV_TASK_COPY=%s", task_copy);
        envp[env_count] = env_storage[env_count];
        env_count++;
    }
    if (has_ohsdk) {
        static const char *const kOhSdkEnv[] = {
            "JAVA_HOME=/opt/ohsdk/usr/lib/jvm/java-17-openjdk",
            "NODE_HOME=/opt/ohsdk/usr",
            "DEVECO_SDK_HOME=/opt/ohsdk/sdk",
            "OHOS_BASE_SDK_HOME=/opt/ohsdk/sdk",
            "HVIGOR_USER_HOME=/home/dev/.hvigor",
            "NODE_PATH=/opt/ohsdk/node_modules:/opt/ohsdk/hvigor/hvigor/node_modules:/opt/ohsdk/hvigor/hvigor-ohos-plugin/node_modules",
            "LD_LIBRARY_PATH=/opt/ohsdk/usr/lib:/opt/ohsdk/usr/lib/llvm21/lib:/opt/ohsdk/lib:/opt/ohsdk/usr/lib/jvm/java-17-openjdk/lib:/opt/ohsdk/usr/lib/jvm/java-17-openjdk/lib/server",
            "ICU_DATA=/opt/ohsdk/usr/share/icu/78.3",
            "NODE_ICU_DATA=/opt/ohsdk/usr/share/icu/78.3",
            "TZ=UTC",
        };
        for (size_t oi = 0; oi < sizeof(kOhSdkEnv) / sizeof(kOhSdkEnv[0]) && env_count + 1 < 76; ++oi) {
            snprintf(env_storage[env_count], 256, "%s", kOhSdkEnv[oi]);
            envp[env_count] = env_storage[env_count];
            env_count++;
        }
    }
    // Build PATH honoring per-project toolchain selection and optional OHOS SDK while keeping agent guard first.
    {
        char full_path[512];
        const char *guard_pfx = agent_guard ? "/opt/agent/guard-bin:/opt/codex/bin:" : "";
        const char *ohsdk_seg = has_ohsdk ? "/opt/ohsdk/bin:/opt/ohsdk/usr/lib/jvm/java-17-openjdk/bin:/opt/ohsdk/usr/bin:" : "";
        if (tc_path[0]) {
            snprintf(full_path, sizeof(full_path), "PATH=%s%s:%s/opt/dev/bin:/opt/zig:/usr/bin:/bin",
                     guard_pfx, tc_path, ohsdk_seg);
        } else if (agent_guard || has_ohsdk) {
            snprintf(full_path, sizeof(full_path), "PATH=%s%s/opt/dev/bin:/opt/zig:/usr/bin:/bin",
                     guard_pfx, ohsdk_seg);
        } else {
            full_path[0] = '\0';
        }
        if (full_path[0]) {
            for (int ei = 0; ei < env_count; ++ei) {
                if (strncmp(envp[ei], "PATH=", 5) == 0) {
                    snprintf(env_storage[ei], 256, "%s", full_path);
                    break;
                }
            }
        }
    }
    if (agent_guard) {
        for (int ei = 0; ei < env_count; ++ei) {
            if (strncmp(envp[ei], "SHELL=", 6) == 0) {
                snprintf(env_storage[ei], 256, "SHELL=/opt/agent/guard-bin/ohdev-sh");
            }
        }
        snprintf(env_storage[env_count], 256, "OHDEV_POLICY=/etc/ohdev/policy.json");
        envp[env_count] = env_storage[env_count];
        env_count++;
        if (task_id) {
            snprintf(env_storage[env_count], 256, "OHDEV_TASK_ID=%s", task_id);
            envp[env_count] = env_storage[env_count];
            env_count++;
        }
        if (audit_fd >= 3) {
            snprintf(env_storage[env_count], 256, "OHDEV_AUDIT_FD=%d", audit_fd);
            envp[env_count] = env_storage[env_count];
            env_count++;
        }
    }
    // Per-project isolated dependency/build caches inside /home/dev/.cache.
    {
        static const char *const kCacheEnvs[] = {
            "XDG_CACHE_HOME=/home/dev/.cache",
            "NPM_CONFIG_CACHE=/home/dev/.cache/npm",
            "GOPATH=/home/dev/.cache/go",
            "GOMODCACHE=/home/dev/.cache/go/mod",
            "GOCACHE=/home/dev/.cache/go/build",
            "GOTOOLCHAIN=local",
            "PIP_CACHE_DIR=/home/dev/.cache/pip",
            "CARGO_HOME=/home/dev/.cache/cargo",
        };
        for (size_t ci = 0; ci < sizeof(kCacheEnvs) / sizeof(kCacheEnvs[0]) && env_count < 74; ++ci) {
            snprintf(env_storage[env_count], 256, "%s", kCacheEnvs[ci]);
            envp[env_count] = env_storage[env_count];
            env_count++;
        }
        if (tc_goroot[0] && env_count < 74) {
            snprintf(env_storage[env_count], 256, "GOROOT=%s", tc_goroot);
            envp[env_count] = env_storage[env_count];
            env_count++;
        }
        if (tc_pyhome[0] && env_count < 74) {
            snprintf(env_storage[env_count], 256, "PYTHONHOME=%s", tc_pyhome);
            envp[env_count] = env_storage[env_count];
            env_count++;
        }
        if (tc_lib_path[0]) {
            bool merged_ld = false;
            for (int ei = 0; ei < env_count; ++ei) {
                if (strncmp(envp[ei], "LD_LIBRARY_PATH=", 16) == 0) {
                    char prev[256];
                    snprintf(prev, sizeof(prev), "%s", env_storage[ei] + 16);
                    snprintf(env_storage[ei], 256, "LD_LIBRARY_PATH=/usr/lib:/lib:%s:%s", tc_lib_path, prev);
                    merged_ld = true;
                    break;
                }
            }
            if (!merged_ld && env_count < 74) {
                snprintf(env_storage[env_count], 256, "LD_LIBRARY_PATH=/usr/lib:/lib:%s", tc_lib_path);
                envp[env_count] = env_storage[env_count];
                env_count++;
            }
        }
    }
    if (codex_auth_dir) {
        snprintf(env_storage[env_count], 256, "CODEX_HOME=/run/codex-home");
        envp[env_count] = env_storage[env_count];
        env_count++;
        char proxy_path[PATH_MAX];
        char proxy_buf[160];
        snprintf(proxy_path, sizeof(proxy_path), "%s/proxy", codex_auth_dir);
        if (read_small_file(proxy_path, proxy_buf, sizeof(proxy_buf))) {
            trim_whitespace(proxy_buf);
            if (valid_proxy_url(proxy_buf) && env_count + 8 < 78) {
                static const char *const kProxyKeys[] = {
                    "HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy", "ALL_PROXY", "all_proxy"
                };
                for (size_t pk = 0; pk < sizeof(kProxyKeys) / sizeof(kProxyKeys[0]); ++pk) {
                    snprintf(env_storage[env_count], 256, "%s=%s", kProxyKeys[pk], proxy_buf);
                    envp[env_count] = env_storage[env_count];
                    env_count++;
                }
                snprintf(env_storage[env_count], 256, "NO_PROXY=127.0.0.1,localhost");
                envp[env_count] = env_storage[env_count];
                env_count++;
                snprintf(env_storage[env_count], 256, "no_proxy=127.0.0.1,localhost");
                envp[env_count] = env_storage[env_count];
                env_count++;
            }
        }
    }
    for (int ei = 0; ei < extra_env_count && env_count < 79; ++ei) {
        snprintf(env_storage[env_count], 256, "%s", extra_envs[ei]);
        envp[env_count] = env_storage[env_count];
        env_count++;
    }
    envp[env_count] = NULL;

    close_extra_fds(audit_fd);

    // Non-interactive commands isolate PID namespace as well. Interactive TTY
    // sessions keep the controlling PTY's session/pgid intact while mounting a
    // hidepid=2 /proc so job control, Ctrl-C, and SIGWINCH work seamlessly.
    bool use_pidns = !interactive_shell || !isatty(0) || netns_loopback;
    int unshare_flags = CLONE_NEWNS | (use_pidns ? CLONE_NEWPID : 0) | (netns_loopback ? CLONE_NEWNET : 0);
    if (unshare(unshare_flags) != 0) die_errno("unshare");

    if (use_pidns) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = forward_signal;
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);

        pid_t child = fork();
        if (child < 0) die_errno("fork");
        if (child > 0) {
            g_child_pid = child;
            if (pid_file && pid_file[0]) {
                char pid_buf[32];
                snprintf(pid_buf, sizeof(pid_buf), "%ld\n", (long)child);
                write_text_file(pid_file, pid_buf, 0644);
            }
            int status = 0;
            while (waitpid(child, &status, 0) < 0) {
                if (errno == EINTR) continue;
                die_errno("waitpid");
            }
            if (WIFEXITED(status)) return WEXITSTATUS(status);
            if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
            return 1;
        }
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGINT, SIG_DFL);
    }

    if (netns_loopback) {
        bring_up_loopback();
    }

    if (mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
        if (errno != EINVAL || strcmp(host_root, "/") == 0 ||
            mount("none", host_root, NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
            die_errno("mount rprivate");
        }
    }

    if (mount("tmpfs", mnt_dir, "tmpfs", MS_NOSUID | MS_NODEV, "size=4m,mode=0755") != 0) {
        die_errno("mount newroot tmpfs");
    }

    char dst[PATH_MAX], src[PATH_MAX];
    const char *skeleton[] = {
        "bin", "lib", "usr", "opt", "opt/dev", "opt/zig", "opt/codex", "opt/agent",
        "opt/toolchains", "opt/cache", "opt/ohsdk",
        "etc", "dev", "proc", "run", "tmp", "home", "home/dev", "workspace"
    };
    for (size_t i = 0; i < sizeof(skeleton) / sizeof(skeleton[0]); ++i) {
        snprintf(dst, sizeof(dst), "%s/%s", mnt_dir, skeleton[i]);
        mkdir_checked(dst, 0755);
    }

    // Bind-mount base Linux userland and dev runtimes read-only.
    const char *base_dirs[] = {"bin", "lib", "usr"};
    for (size_t i = 0; i < sizeof(base_dirs) / sizeof(base_dirs[0]); ++i) {
        snprintf(src, sizeof(src), "%s/%s", base_root, base_dirs[i]);
        snprintf(dst, sizeof(dst), "%s/%s", mnt_dir, base_dirs[i]);
        bind_mount(src, dst, true);
    }
    snprintf(dst, sizeof(dst), "%s/opt/dev", mnt_dir);
    bind_mount(tools_dir, dst, true);
    snprintf(dst, sizeof(dst), "%s/opt/zig", mnt_dir);
    bind_mount(zig_dir, dst, true);
    if (is_real_dir(codex_dir)) {
        snprintf(dst, sizeof(dst), "%s/opt/codex", mnt_dir);
        bind_mount(codex_dir, dst, true);
    }
    if (is_real_dir(agent_dir)) {
        snprintf(dst, sizeof(dst), "%s/opt/agent", mnt_dir);
        bind_mount(agent_dir, dst, true);
    }
    if (is_real_dir(toolchains_dir)) {
        snprintf(dst, sizeof(dst), "%s/opt/toolchains", mnt_dir);
        bind_mount(toolchains_dir, dst, true);
    }
    if (is_real_dir(shared_cache_dir)) {
        snprintf(dst, sizeof(dst), "%s/opt/cache", mnt_dir);
        bind_mount(shared_cache_dir, dst, true);
    }
    if (has_ohsdk) {
        snprintf(dst, sizeof(dst), "%s/opt/ohsdk", mnt_dir);
        bind_mount(ohsdk_dir, dst, true);
    }

    if (is_real_dir(sources_dir)) {
        snprintf(dst, sizeof(dst), "%s/sources", mnt_dir);
        mkdir_checked(dst, 0755);
        bind_mount(sources_dir, dst, true);
    }

    // Minimal read-only /etc with only this project's non-root account.
    snprintf(dst, sizeof(dst), "%s/etc", mnt_dir);
    if (mount("tmpfs", dst, "tmpfs", MS_NOSUID | MS_NODEV, "size=2m,mode=0755") != 0) {
        die_errno("mount etc tmpfs");
    }
    char etc_content[512];
    snprintf(etc_content, sizeof(etc_content),
             "root:x:0:0:root:/root:/bin/false\n"
             "dev-%s:x:%u:%u:Developer:/home/dev:/bin/sh\n",
             project, meta.uid, meta.gid);
    snprintf(dst, sizeof(dst), "%s/etc/passwd", mnt_dir);
    write_text_file(dst, etc_content, 0644);

    snprintf(etc_content, sizeof(etc_content),
             "root:x:0:\n"
             "dev-%s:x:%u:\n",
             project, meta.gid);
    snprintf(dst, sizeof(dst), "%s/etc/group", mnt_dir);
    write_text_file(dst, etc_content, 0644);

    snprintf(dst, sizeof(dst), "%s/etc/hosts", mnt_dir);
    write_text_file(dst, "127.0.0.1 localhost\n::1 localhost\n", 0644);

    snprintf(dst, sizeof(dst), "%s/etc/nsswitch.conf", mnt_dir);
    write_text_file(dst, "passwd: files\ngroup: files\nhosts: files dns\n", 0644);

    if (task_copy) {
        snprintf(etc_content, sizeof(etc_content),
                 "umask 0022\n"
                 "export PS1='dev-%s[%s]:\\w$ '\n",
                 project, task_copy);
    } else {
        snprintf(etc_content, sizeof(etc_content),
                 "umask 0022\n"
                 "export PS1='dev-%s:\\w$ '\n",
                 project);
    }
    snprintf(dst, sizeof(dst), "%s/etc/profile", mnt_dir);
    write_text_file(dst, etc_content, 0644);

    char resolv_src[PATH_MAX];
    snprintf(dst, sizeof(dst), "%s/etc/resolv.conf", mnt_dir);
    join_path(resolv_src, sizeof(resolv_src), host_root, "/data/dev/runtime/resolv.conf");
    if (is_real_file(resolv_src)) {
        copy_file_if_present(resolv_src, dst, 0644);
    } else {
        join_path(resolv_src, sizeof(resolv_src), host_root, "/etc/resolv.conf");
        copy_file_if_present(resolv_src, dst, 0644);
    }

    snprintf(src, sizeof(src), "%s/etc/ssl", base_root);
    if (!is_real_dir(src)) {
        join_path(src, sizeof(src), host_root, "/etc/ssl");
    }
    if (is_real_dir(src)) {
        snprintf(dst, sizeof(dst), "%s/etc/ssl", mnt_dir);
        mkdir_checked(dst, 0755);
        bind_mount(src, dst, true);
    }

    if (policy_dir && is_real_dir(policy_dir)) {
        snprintf(dst, sizeof(dst), "%s/etc/ohdev", mnt_dir);
        mkdir_checked(dst, 0755);
        bind_mount(policy_dir, dst, true);
    } else if (policy_file && is_real_file(policy_file)) {
        snprintf(dst, sizeof(dst), "%s/etc/ohdev", mnt_dir);
        mkdir_checked(dst, 0755);
        snprintf(dst, sizeof(dst), "%s/etc/ohdev/policy.json", mnt_dir);
        copy_file_if_present_sized(policy_file, dst, 0644, 262144, 0, 0, false);
    }

    snprintf(dst, sizeof(dst), "%s/etc", mnt_dir);
    if (mount(NULL, dst, NULL, MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, NULL) != 0) {
        die_errno("remount etc ro");
    }

    // Ephemeral /run/codex-home for authorized Codex sessions (never inside /workspace),
    // and optional /run/evidence/crop.png for user-confirmed cropped selection images.
    bool need_run_tmpfs = (codex_auth_dir && is_real_dir(codex_auth_dir)) ||
                          (evidence_file && is_real_file(evidence_file));
    if (need_run_tmpfs) {
        snprintf(dst, sizeof(dst), "%s/run", mnt_dir);
        if (mount("tmpfs", dst, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=32m,mode=0755") != 0) {
            die_errno("mount run tmpfs");
        }
    }
    if (codex_auth_dir && is_real_dir(codex_auth_dir)) {
        snprintf(dst, sizeof(dst), "%s/run/codex-home", mnt_dir);
        mkdir_checked(dst, 0700);
        if (chown(dst, (uid_t)meta.uid, (gid_t)meta.gid) != 0) die_errno("chown codex-home");
        snprintf(src, sizeof(src), "%s/auth.json", codex_auth_dir);
        snprintf(dst, sizeof(dst), "%s/run/codex-home/auth.json", mnt_dir);
        copy_file_if_present_sized(src, dst, 0400, 262144, (uid_t)meta.uid, (gid_t)meta.gid, true);
        snprintf(src, sizeof(src), "%s/config.toml", codex_auth_dir);
        snprintf(dst, sizeof(dst), "%s/run/codex-home/config.toml", mnt_dir);
        copy_file_if_present_sized(src, dst, 0400, 65536, (uid_t)meta.uid, (gid_t)meta.gid, true);
        char sess_name[128];
        if (task_copy) {
            snprintf(sess_name, sizeof(sess_name), ".codex-sessions-%s", task_copy);
        } else {
            snprintf(sess_name, sizeof(sess_name), ".codex-sessions");
        }
        snprintf(src, sizeof(src), "%s/%s", proj_home, sess_name);
        mkdir_checked(src, 0700);
        if (chown(src, (uid_t)meta.uid, (gid_t)meta.gid) != 0) die_errno("chown codex-sessions");
        snprintf(dst, sizeof(dst), "%s/run/codex-home/sessions", mnt_dir);
        char sess_target[160];
        snprintf(sess_target, sizeof(sess_target), "/home/dev/%s", sess_name);
        if (symlink(sess_target, dst) != 0) die_errno("symlink codex sessions");
    }
    if (evidence_file && is_real_file(evidence_file)) {
        snprintf(dst, sizeof(dst), "%s/run/evidence", mnt_dir);
        mkdir_checked(dst, 0700);
        if (chown(dst, (uid_t)meta.uid, (gid_t)meta.gid) != 0) die_errno("chown evidence dir");
        snprintf(dst, sizeof(dst), "%s/run/evidence/crop.png", mnt_dir);
        copy_file_if_present_sized(evidence_file, dst, 0400, 8 * 1024 * 1024, (uid_t)meta.uid, (gid_t)meta.gid, true);
    }

    // Private /dev with allowlisted safe devices only (no hvc*, uinput, ohvz*, block/*).
    snprintf(dst, sizeof(dst), "%s/dev", mnt_dir);
    if (mount("tmpfs", dst, "tmpfs", MS_NOSUID | MS_NOEXEC, "size=2m,mode=0755") != 0) {
        die_errno("mount dev tmpfs");
    }
    for (size_t i = 0; i < OHDEV_ALLOWED_DEVICE_COUNT; ++i) {
        char dev_rel[64];
        snprintf(dev_rel, sizeof(dev_rel), "/dev/%s", OHDEV_ALLOWED_DEVICES[i]);
        join_path(src, sizeof(src), host_root, dev_rel);
        snprintf(dst, sizeof(dst), "%s/dev/%s", mnt_dir, OHDEV_ALLOWED_DEVICES[i]);
        bind_device(src, dst);
    }
    snprintf(dst, sizeof(dst), "%s/dev/pts", mnt_dir);
    mkdir_checked(dst, 0755);
    if (mount("devpts", dst, "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620") != 0) {
        die_errno("mount devpts");
    }
    snprintf(dst, sizeof(dst), "%s/dev/ptmx", mnt_dir);
    if (symlink("pts/ptmx", dst) != 0) die_errno("symlink ptmx");

    snprintf(dst, sizeof(dst), "%s/dev/shm", mnt_dir);
    mkdir_checked(dst, 01777);
    if (mount("tmpfs", dst, "tmpfs", MS_NOSUID | MS_NODEV, "size=64m,mode=1777") != 0) {
        die_errno("mount shm");
    }
    snprintf(dst, sizeof(dst), "%s/dev/fd", mnt_dir);
    (void)symlink("/proc/self/fd", dst);
    snprintf(dst, sizeof(dst), "%s/dev/stdin", mnt_dir);
    (void)symlink("/proc/self/fd/0", dst);
    snprintf(dst, sizeof(dst), "%s/dev/stdout", mnt_dir);
    (void)symlink("/proc/self/fd/1", dst);
    snprintf(dst, sizeof(dst), "%s/dev/stderr", mnt_dir);
    (void)symlink("/proc/self/fd/2", dst);

    // Private /proc (hidepid=2 ensures even interactive sessions without PID ns
    // cannot inspect OpenHarmony services or other projects' processes).
    snprintf(dst, sizeof(dst), "%s/proc", mnt_dir);
    if (mount("proc", dst, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, "hidepid=2") != 0) {
        if (mount("proc", dst, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) != 0) {
            die_errno("mount proc");
        }
    }

    // Private writable /tmp (exec allowed for compiler temporary test runners).
    snprintf(dst, sizeof(dst), "%s/tmp", mnt_dir);
    if (mount("tmpfs", dst, "tmpfs", MS_NOSUID | MS_NODEV, "size=512m,mode=1777") != 0) {
        die_errno("mount tmp");
    }

    // Project's own persistent writable directories only.
    snprintf(dst, sizeof(dst), "%s/workspace", mnt_dir);
    bind_mount(proj_ws, dst, false);
    if (mount_primary_ro) {
        snprintf(dst, sizeof(dst), "%s/primary", mnt_dir);
        mkdir_checked(dst, 0755);
        bind_mount(proj_primary_ws, dst, true);
    }
    snprintf(dst, sizeof(dst), "%s/home/dev", mnt_dir);
    bind_mount(proj_home, dst, false);
    if (has_proj_app) {
        snprintf(dst, sizeof(dst), "%s/app", mnt_dir);
        mkdir_checked(dst, 0755);
        bind_mount(proj_app, dst, false);
    }

    // Lock newroot itself read-only before entering it.
    if (mount(NULL, mnt_dir, NULL, MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, NULL) != 0) {
        die_errno("remount newroot ro");
    }

    if (chdir(mnt_dir) != 0) die_errno("chdir newroot");
    if (chroot(".") != 0) die_errno("chroot");
    if (workdir_arg && workdir_arg[0]) {
        char target_wd[PATH_MAX];
        if (workdir_arg[0] == '/') {
            snprintf(target_wd, sizeof(target_wd), "%s", workdir_arg);
        } else {
            snprintf(target_wd, sizeof(target_wd), "/workspace/%s", workdir_arg);
        }
        if (!ohdev_path_within_root("/workspace", target_wd)) {
            die_msg("workdir escapes /workspace");
        }
        if (chdir(target_wd) != 0) die_errno("chdir workdir");
    } else {
        if (chdir("/workspace") != 0) die_errno("chdir /workspace");
    }

    drop_privileges((uid_t)meta.uid, (gid_t)meta.gid);

    if (interactive_shell) {
        struct utsname u;
        if (uname(&u) == 0) {
            printf("\033[1;32mDev Workspace\033[0m  %s  \xc2\xb7  %s  \xc2\xb7  %s  \xc2\xb7  uid=%u\n\n",
                   project, u.machine, u.release, meta.uid);
            fflush(stdout);
        }
        if (access("/bin/bash", X_OK) == 0) {
            char *shell_argv[] = {"bash", "--noprofile", "--rcfile", "/etc/profile", "-i", NULL};
            execve("/bin/bash", shell_argv, envp);
        } else {
            char *shell_argv[] = {"sh", "-i", NULL};
            execve("/bin/sh", shell_argv, envp);
        }
        die_errno("exec shell");
    } else {
        char resolved[PATH_MAX];
        resolve_exec_path(argv[cmd_index], agent_guard, tc_path, resolved, sizeof(resolved));
        execve(resolved, &argv[cmd_index], envp);
        die_errno(resolved);
    }
    return 127;
}

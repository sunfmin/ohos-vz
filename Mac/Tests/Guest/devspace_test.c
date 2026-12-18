#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../Guest/devspace/policy.h"

static void test_project_names(void) {
    assert(ohdev_valid_project_name("default"));
    assert(ohdev_valid_project_name("alpha"));
    assert(ohdev_valid_project_name("zig-math_1.0"));
    assert(ohdev_valid_project_name("a"));

    assert(!ohdev_valid_project_name(NULL));
    assert(!ohdev_valid_project_name(""));
    assert(!ohdev_valid_project_name("."));
    assert(!ohdev_valid_project_name(".."));
    assert(!ohdev_valid_project_name("../escape"));
    assert(!ohdev_valid_project_name("a..b"));
    assert(!ohdev_valid_project_name("a/b"));
    assert(!ohdev_valid_project_name("-leading"));
    assert(!ohdev_valid_project_name(".hidden"));
    assert(!ohdev_valid_project_name("UpperCase"));
    assert(!ohdev_valid_project_name("has space"));
    assert(!ohdev_valid_project_name("semi;colon"));

    char too_long[OHDEV_NAME_MAX + 2];
    memset(too_long, 'a', OHDEV_NAME_MAX + 1);
    too_long[OHDEV_NAME_MAX + 1] = '\0';
    assert(!ohdev_valid_project_name(too_long));
    too_long[OHDEV_NAME_MAX] = '\0';
    assert(ohdev_valid_project_name(too_long));
}

static void test_uid_ranges_and_devices(void) {
    assert(!ohdev_valid_uid(0));
    assert(!ohdev_valid_uid(1000));
    assert(!ohdev_valid_uid(2000));
    assert(!ohdev_valid_uid(50000));
    assert(ohdev_valid_uid(50001));
    assert(ohdev_valid_uid(55555));
    assert(ohdev_valid_uid(59999));
    assert(!ohdev_valid_uid(60000));
    assert(!ohdev_valid_uid(20010047));

    assert(ohdev_allowed_device_name("null"));
    assert(ohdev_allowed_device_name("zero"));
    assert(ohdev_allowed_device_name("full"));
    assert(ohdev_allowed_device_name("random"));
    assert(ohdev_allowed_device_name("urandom"));
    assert(ohdev_allowed_device_name("tty"));

    // Host serial consoles, input devices, and raw disks must never be allowed.
    assert(!ohdev_allowed_device_name("hvc0"));
    assert(!ohdev_allowed_device_name("hvc1"));
    assert(!ohdev_allowed_device_name("hvc2"));
    assert(!ohdev_allowed_device_name("hvc3"));
    assert(!ohdev_allowed_device_name("uinput"));
    assert(!ohdev_allowed_device_name("ohvz-input"));
    assert(!ohdev_allowed_device_name("block/vdd"));
    assert(!ohdev_allowed_device_name("kmsg"));
    assert(!ohdev_allowed_device_name("mem"));
}

static void test_meta_parsing(void) {
    struct ohdev_project_meta meta;

    assert(ohdev_parse_meta("name=alpha\nuid=50001\ngid=50001\n", "alpha", &meta));
    assert(strcmp(meta.name, "alpha") == 0);
    assert(meta.uid == 50001);
    assert(meta.gid == 50001);

    // Reject root UID, mismatched name, mismatched gid, out-of-range UID, unknown keys.
    assert(!ohdev_parse_meta("name=alpha\nuid=0\ngid=0\n", "alpha", &meta));
    assert(!ohdev_parse_meta("name=beta\nuid=50001\ngid=50001\n", "alpha", &meta));
    assert(!ohdev_parse_meta("name=alpha\nuid=50001\ngid=50002\n", "alpha", &meta));
    assert(!ohdev_parse_meta("name=alpha\nuid=2000\ngid=2000\n", "alpha", &meta));
    assert(!ohdev_parse_meta("name=alpha\nuid=50001\ngid=50001\nextra=1\n", "alpha", &meta));
    assert(!ohdev_parse_meta("name=alpha\nuid=50001\n", "alpha", &meta));
    assert(!ohdev_parse_meta("name=alpha\nuid=50001\ngid=50001\nuid=50002\n", "alpha", &meta));
}

static void test_env_whitelist(void) {
    char storage[20][256];
    char *envp[20];
    int count = ohdev_build_env("alpha", "xterm-256color", storage, 20, envp);
    assert(count > 0);
    assert(envp[count] == NULL);

    bool has_home = false, has_user = false, has_path = false, has_zig_cache = false;
    bool has_git_exec = false, has_project = false;
    for (int i = 0; i < count; ++i) {
        assert(strncmp(envp[i], "DISPLAY=", 8) != 0);
        assert(strncmp(envp[i], "XAUTHORITY=", 11) != 0);
        assert(strncmp(envp[i], "DBUS_SESSION_BUS_ADDRESS=", 25) != 0);
        assert(strncmp(envp[i], "XDG_RUNTIME_DIR=", 16) != 0);
        assert(strncmp(envp[i], "LD_PRELOAD=", 11) != 0);
        if (strcmp(envp[i], "HOME=/home/dev") == 0) has_home = true;
        if (strcmp(envp[i], "USER=dev-alpha") == 0) has_user = true;
        if (strcmp(envp[i], "PATH=/opt/dev/bin:/opt/zig:/usr/bin:/bin") == 0) has_path = true;
        if (strcmp(envp[i], "ZIG_GLOBAL_CACHE_DIR=/home/dev/.cache/zig") == 0) has_zig_cache = true;
        if (strcmp(envp[i], "GIT_EXEC_PATH=/opt/dev/libexec/git-core") == 0) has_git_exec = true;
        if (strcmp(envp[i], "OHDEV_PROJECT=alpha") == 0) has_project = true;
    }
    assert(has_home && has_user && has_path && has_zig_cache && has_git_exec && has_project);

    // Malicious TERM falls back to xterm-256color.
    count = ohdev_build_env("alpha", "bad;term$(id)", storage, 20, envp);
    assert(count > 0);
    bool has_safe_term = false;
    for (int i = 0; i < count; ++i) {
        if (strcmp(envp[i], "TERM=xterm-256color") == 0) has_safe_term = true;
    }
    assert(has_safe_term);

    // Invalid project name is refused.
    assert(ohdev_build_env("../bad", "xterm-256color", storage, 20, envp) == -1);
}

static void test_path_and_symlink_containment(void) {
    assert(ohdev_canonical_within("/workspace", "/workspace"));
    assert(ohdev_canonical_within("/workspace", "/workspace/repo/src/math.zig"));
    assert(!ohdev_canonical_within("/workspace", "/workspace-other/file"));
    assert(!ohdev_canonical_within("/workspace", "/etc/passwd"));

    char tmpl[] = "/tmp/ohdev-test-XXXXXX";
    char *base = mkdtemp(tmpl);
    assert(base != NULL);

    char proj_a[PATH_MAX], proj_b[PATH_MAX], file_a[PATH_MAX], file_b[PATH_MAX];
    char link_in[PATH_MAX], link_escape[PATH_MAX];
    snprintf(proj_a, sizeof(proj_a), "%s/alpha", base);
    snprintf(proj_b, sizeof(proj_b), "%s/beta", base);
    assert(mkdir(proj_a, 0700) == 0);
    assert(mkdir(proj_b, 0700) == 0);

    snprintf(file_a, sizeof(file_a), "%s/inside.txt", proj_a);
    snprintf(file_b, sizeof(file_b), "%s/secret.txt", proj_b);
    FILE *fa = fopen(file_a, "w");
    assert(fa != NULL);
    fputs("alpha\n", fa);
    fclose(fa);
    FILE *fb = fopen(file_b, "w");
    assert(fb != NULL);
    fputs("beta-secret\n", fb);
    fclose(fb);

    snprintf(link_in, sizeof(link_in), "%s/good-link", proj_a);
    snprintf(link_escape, sizeof(link_escape), "%s/escape-link", proj_a);
    assert(symlink("inside.txt", link_in) == 0);
    assert(symlink("../beta/secret.txt", link_escape) == 0);

    assert(ohdev_path_within_root(proj_a, proj_a));
    assert(ohdev_path_within_root(proj_a, file_a));
    assert(ohdev_path_within_root(proj_a, link_in));
    assert(!ohdev_path_within_root(proj_a, file_b));
    assert(!ohdev_path_within_root(proj_a, link_escape));
    assert(!ohdev_path_within_root(proj_a, "/etc/hosts"));

    unlink(link_escape);
    unlink(link_in);
    unlink(file_a);
    unlink(file_b);
    rmdir(proj_a);
    rmdir(proj_b);
    rmdir(base);
}

static void test_toolchain_and_service_env_validation(void) {
    assert(ohdev_valid_toolchain_path("/opt/toolchains/node/22.24.0/bin"));
    assert(ohdev_valid_toolchain_path("/opt/toolchains/node/22.24.0/bin:/opt/toolchains/native/bin:/opt/zig"));
    assert(!ohdev_valid_toolchain_path(""));
    assert(!ohdev_valid_toolchain_path("/usr/bin"));
    assert(!ohdev_valid_toolchain_path("/opt/toolchains/node/../etc"));
    assert(!ohdev_valid_toolchain_path("/opt/toolchains/node/22/bin;id"));

    assert(ohdev_valid_goroot("/opt/toolchains/go/1.24.13/usr/lib/go"));
    assert(!ohdev_valid_goroot("/tmp/go"));
    assert(!ohdev_valid_goroot("/opt/toolchains/go/../bad"));

    assert(ohdev_valid_extra_env("PORT=3001"));
    assert(ohdev_valid_extra_env("HOST=127.0.0.1"));
    assert(ohdev_valid_extra_env("SQLITE_DB_LOCATION=/app/state/todo.db"));
    assert(ohdev_valid_extra_env("SQLITE_DB_LOCATION=/tmp/test-todo.db"));
    assert(ohdev_valid_extra_env("HTTPS_PROXY=http://127.0.0.1:17890"));
    assert(!ohdev_valid_extra_env("LD_PRELOAD=/tmp/evil.so"));
    assert(!ohdev_valid_extra_env("PATH=/tmp/evil"));
    assert(!ohdev_valid_extra_env("SQLITE_DB_LOCATION=/etc/todos/todo.db"));
    assert(!ohdev_valid_extra_env("SQLITE_DB_LOCATION=/app/state/../../etc/passwd"));
    assert(!ohdev_valid_extra_env("PORT=3000;id"));
}

int main(void) {
    test_project_names();
    test_uid_ranges_and_devices();
    test_meta_parsing();
    test_env_whitelist();
    test_path_and_symlink_containment();
    test_toolchain_and_service_env_validation();
    puts("guest devspace policy tests passed");
    return 0;
}

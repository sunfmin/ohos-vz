#ifndef OHDEV_POLICY_H
#define OHDEV_POLICY_H

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// Non-privileged developer workspace UID/GID range, disjoint from OpenHarmony
// system accounts (0..10000) and app UIDs (20010000+).
#define OHDEV_UID_MIN 50001u
#define OHDEV_UID_MAX 59999u
#define OHDEV_NAME_MAX 64u

// Safe character devices exposed inside the workspace's private /dev tmpfs.
// Host serial ports (hvc*), uinput, block devices, and ohvz FIFOs are never exposed.
static const char *const OHDEV_ALLOWED_DEVICES[] = {
    "null",
    "zero",
    "full",
    "random",
    "urandom",
    "tty",
};

#define OHDEV_ALLOWED_DEVICE_COUNT (sizeof(OHDEV_ALLOWED_DEVICES) / sizeof(OHDEV_ALLOWED_DEVICES[0]))

static inline bool ohdev_valid_project_name(const char *name) {
    if (!name || !name[0]) return false;
    size_t len = strlen(name);
    if (len == 0 || len > OHDEV_NAME_MAX) return false;
    unsigned char first = (unsigned char)name[0];
    if (!(islower(first) || isdigit(first))) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (!(islower(c) || isdigit(c) || c == '-' || c == '_' || c == '.')) return false;
        if (c == '.' && i + 1 < len && name[i + 1] == '.') return false;
    }
    return true;
}

static inline bool ohdev_valid_uid(uint32_t id) {
    return id >= OHDEV_UID_MIN && id <= OHDEV_UID_MAX;
}

static inline bool ohdev_allowed_device_name(const char *name) {
    if (!name || !name[0]) return false;
    for (size_t i = 0; i < OHDEV_ALLOWED_DEVICE_COUNT; ++i) {
        if (strcmp(name, OHDEV_ALLOWED_DEVICES[i]) == 0) return true;
    }
    return false;
}

struct ohdev_project_meta {
    char name[OHDEV_NAME_MAX + 1];
    uint32_t uid;
    uint32_t gid;
};

static inline bool ohdev_parse_u32(const char *s, uint32_t *out) {
    if (!s || !s[0]) return false;
    uint64_t val = 0;
    for (const char *p = s; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        val = val * 10u + (uint64_t)(*p - '0');
        if (val > UINT32_MAX) return false;
    }
    *out = (uint32_t)val;
    return true;
}

static inline bool ohdev_parse_meta(const char *text, const char *expected_name,
                                    struct ohdev_project_meta *out) {
    if (!text || !expected_name || !out || !ohdev_valid_project_name(expected_name)) return false;
    memset(out, 0, sizeof(*out));
    bool got_name = false, got_uid = false, got_gid = false;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len > 0 && p[0] != '#') {
            char line[256];
            if (len >= sizeof(line)) return false;
            memcpy(line, p, len);
            line[len] = '\0';
            char *eq = strchr(line, '=');
            if (!eq) return false;
            *eq = '\0';
            const char *key = line;
            const char *val = eq + 1;
            if (strcmp(key, "name") == 0) {
                if (got_name || !ohdev_valid_project_name(val)) return false;
                strncpy(out->name, val, OHDEV_NAME_MAX);
                out->name[OHDEV_NAME_MAX] = '\0';
                got_name = true;
            } else if (strcmp(key, "uid") == 0) {
                if (got_uid || !ohdev_parse_u32(val, &out->uid)) return false;
                got_uid = true;
            } else if (strcmp(key, "gid") == 0) {
                if (got_gid || !ohdev_parse_u32(val, &out->gid)) return false;
                got_gid = true;
            } else {
                return false;
            }
        }
        p = nl ? nl + 1 : p + strlen(p);
    }
    if (!got_name || !got_uid || !got_gid) return false;
    if (strcmp(out->name, expected_name) != 0) return false;
    if (!ohdev_valid_uid(out->uid) || !ohdev_valid_uid(out->gid) || out->uid != out->gid) {
        return false;
    }
    return true;
}

static inline bool ohdev_valid_term(const char *term) {
    if (!term || !term[0]) return false;
    size_t len = strlen(term);
    if (len > 64) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)term[i];
        if (!(isalnum(c) || c == '-' || c == '_' || c == '+' || c == '.')) return false;
    }
    return true;
}

// Verify canonical path `candidate` lies strictly within `root` (or equals `root`).
// Rejects prefix collisions like /workspace2 against /workspace.
static inline bool ohdev_canonical_within(const char *root, const char *candidate) {
    if (!root || !candidate || root[0] != '/' || candidate[0] != '/') return false;
    size_t rlen = strlen(root);
    while (rlen > 1 && root[rlen - 1] == '/') rlen--;
    if (strncmp(candidate, root, rlen) != 0) return false;
    if (rlen == 1) return true;
    return candidate[rlen] == '\0' || candidate[rlen] == '/';
}

// Resolve `candidate_path` with realpath() and ensure it does not escape `root_dir`
// via `..` or symlinks.
static inline bool ohdev_path_within_root(const char *root_dir, const char *candidate_path) {
    if (!root_dir || !candidate_path) return false;
    char real_root[PATH_MAX];
    char real_cand[PATH_MAX];
    if (!realpath(root_dir, real_root)) return false;
    if (!realpath(candidate_path, real_cand)) return false;
    return ohdev_canonical_within(real_root, real_cand);
}

// Build a strictly whitelisted environment array into caller-provided storage.
// Returns the number of entries written (excluding terminating NULL), or -1 on error.
static inline int ohdev_build_env(const char *project, const char *term,
                                  char storage[][256], size_t max_entries,
                                  char **envp_out) {
    if (!project || !ohdev_valid_project_name(project) || !storage || !envp_out) return -1;
    const char *safe_term = ohdev_valid_term(term) ? term : "xterm-256color";
    const size_t needed = 16;
    if (max_entries < needed + 1) return -1;

    int i = 0;
    int n = 0;
    n = snprintf(storage[i], 256, "HOME=/home/dev");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "USER=dev-%s", project);
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "LOGNAME=dev-%s", project);
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "SHELL=/bin/sh");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "PATH=/opt/dev/bin:/opt/zig:/usr/bin:/bin");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "TERM=%s", safe_term);
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "LANG=C.UTF-8");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "TMPDIR=/tmp");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "ZIG_GLOBAL_CACHE_DIR=/home/dev/.cache/zig");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "GIT_EXEC_PATH=/opt/dev/libexec/git-core");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "GIT_TEMPLATE_DIR=/opt/dev/share/git-core/templates");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "GIT_CONFIG_NOSYSTEM=1");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "OHDEV_PROJECT=%s", project);
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "OHDEV_WORKSPACE=/workspace");
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    n = snprintf(storage[i], 256, "PS1=dev-%s:\\w$ ", project);
    if (n < 0 || n >= 256) return -1;
    envp_out[i] = storage[i];
    i++;

    envp_out[i] = NULL;
    return i;
}

// Validate a colon-separated list of sandbox toolchain bin directories.
// Every segment must lie strictly under /opt/toolchains/ or /opt/zig with no "..".
static inline bool ohdev_valid_toolchain_path(const char *path) {
    if (!path || !path[0]) return false;
    size_t len = strlen(path);
    if (len >= 512) return false;
    const char *p = path;
    int segs = 0;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t slen = colon ? (size_t)(colon - p) : strlen(p);
        if (slen == 0 || slen >= 160) return false;
        bool ok_prefix =
            (slen > 16 && strncmp(p, "/opt/toolchains/", 16) == 0) ||
            (slen == 8 && strncmp(p, "/opt/zig", 8) == 0);
        if (!ok_prefix) return false;
        for (size_t i = 0; i < slen; ++i) {
            unsigned char c = (unsigned char)p[i];
            if (!(isalnum(c) || c == '/' || c == '.' || c == '-' || c == '_')) return false;
            if (c == '.' && i + 1 < slen && p[i + 1] == '.') return false;
        }
        segs++;
        if (segs > 12) return false;
        if (!colon) break;
        p = colon + 1;
        if (!*p) return false;
    }
    return segs > 0;
}

static inline bool ohdev_valid_goroot(const char *path) {
    if (!path || !path[0]) return false;
    size_t len = strlen(path);
    if (len <= 19 || len >= 180) return false;
    if (strncmp(path, "/opt/toolchains/go/", 19) != 0) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)path[i];
        if (!(isalnum(c) || c == '/' || c == '.' || c == '-' || c == '_')) return false;
        if (c == '.' && i + 1 < len && path[i + 1] == '.') return false;
    }
    return true;
}

static inline bool ohdev_valid_pythonhome(const char *path) {
    if (!path || !path[0]) return false;
    size_t len = strlen(path);
    if (len <= 23 || len >= 180) return false;
    if (strncmp(path, "/opt/toolchains/python/", 23) != 0) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)path[i];
        if (!(isalnum(c) || c == '/' || c == '.' || c == '-' || c == '_')) return false;
        if (c == '.' && i + 1 < len && path[i + 1] == '.') return false;
    }
    return true;
}

// Validate an explicit --env KEY=VAL entry against the safe service/build whitelist.
static inline bool ohdev_valid_extra_env(const char *kv) {
    if (!kv || !kv[0]) return false;
    size_t len = strlen(kv);
    if (len >= 240) return false;
    const char *eq = strchr(kv, '=');
    if (!eq || eq == kv) return false;
    size_t klen = (size_t)(eq - kv);
    const char *val = eq + 1;

    static const char *const kAllowedKeys[] = {
        "PORT", "HOST", "NODE_ENV", "SQLITE_DB_LOCATION", "DATABASE_URL",
        "APP_DATA_DIR", "GOPROXY", "NPM_CONFIG_REGISTRY", "NPM_CONFIG_OFFLINE",
        "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "NO_PROXY",
        "http_proxy", "https_proxy", "all_proxy", "no_proxy",
    };
    bool key_ok = false;
    for (size_t i = 0; i < sizeof(kAllowedKeys) / sizeof(kAllowedKeys[0]); ++i) {
        if (strlen(kAllowedKeys[i]) == klen && strncmp(kv, kAllowedKeys[i], klen) == 0) {
            key_ok = true;
            break;
        }
    }
    if (!key_ok) return false;

    for (const char *p = val; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7f || c == ';' || c == '`' || c == '$') return false;
    }
    if (klen == 18 && strncmp(kv, "SQLITE_DB_LOCATION", 18) == 0) {
        if (!(ohdev_canonical_within("/app/state", val) ||
              ohdev_canonical_within("/workspace", val) ||
              ohdev_canonical_within("/tmp", val))) {
            return false;
        }
        if (strstr(val, "..") != NULL) return false;
    }
    return true;
}

#endif

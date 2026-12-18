#define _GNU_SOURCE
#include "hap_policy.h"

#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

static void die(const char *msg) {
    fprintf(stderr, "ohhap-ctl: %s\n", msg);
    exit(1);
}

static char *read_entire_file(const char *path, size_t max_bytes) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz > max_bytes) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static bool write_atomic(const char *path, const char *content, mode_t mode) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
    int fd = open(tmp, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t len = strlen(content);
    const char *p = content;
    while (len > 0) {
        ssize_t k = write(fd, p, len);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            close(fd);
            unlink(tmp);
            return false;
        }
        p += k;
        len -= (size_t)k;
    }
    (void)fsync(fd);
    (void)fchmod(fd, mode);
    close(fd);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static bool load_state(const char *app_dir, struct ohapp_state *st) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/state.kv", app_dir);
    char *buf = read_entire_file(path, 16384);
    if (!buf) return false;
    bool ok = ohapp_parse_state_kv(buf, st);
    free(buf);
    return ok;
}

static void save_state(const char *app_dir, const struct ohapp_state *st) {
    char kv[2048];
    if (!ohapp_format_state_kv(st, kv, sizeof(kv))) die("format state failed");
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/state.kv", app_dir);
    if (!write_atomic(path, kv, 0644)) die("write state.kv failed");

    char js[2048];
    snprintf(js, sizeof(js),
             "{\n"
             "  \"kind\": \"hap\",\n"
             "  \"project\": \"%s\",\n"
             "  \"repo\": \"%s\",\n"
             "  \"stable\": \"%s\",\n"
             "  \"candidate\": \"%s\",\n"
             "  \"previous_stable\": \"%s\",\n"
             "  \"active\": \"%s\",\n"
             "  \"active_release\": \"%s\",\n"
             "  \"last_error\": \"%s\",\n"
             "  \"next_seq\": %u\n"
             "}\n",
             st->project, st->repo, st->stable, st->candidate,
             st->previous_stable, st->active, ohapp_active_release_id(st),
             st->last_error, st->next_seq);
    snprintf(path, sizeof(path), "%s/current.json", app_dir);
    if (!write_atomic(path, js, 0644)) die("write current.json failed");
}

static bool verify_hap_release(const char *app_dir, const char *rel_id) {
    if (!rel_id || !rel_id[0] || !ohapp_valid_release_id(rel_id)) return false;
    char hap_path[PATH_MAX], sha_path[PATH_MAX];
    snprintf(hap_path, sizeof(hap_path), "%s/releases/%s/entry-signed.hap", app_dir, rel_id);
    snprintf(sha_path, sizeof(sha_path), "%s/releases/%s/sha256", app_dir, rel_id);
    char *recorded = read_entire_file(sha_path, 256);
    if (!recorded) return false;
    size_t len = strlen(recorded);
    while (len > 0 && (recorded[len - 1] == '\n' || recorded[len - 1] == '\r' || recorded[len - 1] == ' ')) {
        recorded[--len] = '\0';
    }
    char actual[OHAPP_SHA_HEX_LEN + 1];
    bool ok = ohapp_valid_sha256(recorded) &&
              ohapp_sha256_file(hap_path, actual) &&
              strcmp(recorded, actual) == 0;
    free(recorded);
    return ok;
}

static void read_trimmed_small(const char *path, char *out, size_t out_sz, const char *fallback) {
    char *buf = read_entire_file(path, 512);
    if (!buf) {
        snprintf(out, out_sz, "%s", fallback);
        return;
    }
    ohapp_sanitize_single_line(buf, out, out_sz);
    free(buf);
    if (!out[0]) snprintf(out, out_sz, "%s", fallback);
}

int main(int argc, char **argv) {
    if (argc < 2) die("missing subcommand");
    const char *cmd = argv[1];

    if (strcmp(cmd, "sha256") == 0) {
        if (argc != 3) die("usage: ohhap-ctl sha256 <file>");
        char hex[OHAPP_SHA_HEX_LEN + 1];
        if (!ohapp_sha256_file(argv[2], hex)) die("failed to hash file");
        printf("%s\n", hex);
        return 0;
    }

    if (strcmp(cmd, "validate-manifest") == 0) {
        if (argc != 3) die("usage: ohhap-ctl validate-manifest <module.json>");
        char *raw = read_entire_file(argv[2], 1024 * 1024);
        if (!raw) die("无法读取 HAP 的 module.json，请检查文件格式。");
        struct ohhap_manifest m;
        char reason[OHHAP_REASON_MAX];
        bool ok = ohhap_parse_module_json(raw, &m, reason);
        free(raw);
        if (!ok) die(reason);
        printf("bundle=%s\nversion_code=%llu\nversion_name=%s\nmain_ability=%s\nservice=%d\n",
               m.bundle, (unsigned long long)m.version_code, m.version_name,
               m.main_ability, m.has_service_extension ? 1 : 0);
        return 0;
    }

    if (strcmp(cmd, "validate-desktop-candidate-manifest") == 0) {
        if (argc != 3) die("usage: ohhap-ctl validate-desktop-candidate-manifest <module.json>");
        char *raw = read_entire_file(argv[2], 1024 * 1024);
        if (!raw) die("无法读取候选桌面 HAP 的 module.json。");
        struct ohhap_manifest m;
        char reason[OHHAP_REASON_MAX];
        bool ok = ohhap_parse_desktop_candidate_manifest(raw, &m, reason);
        free(raw);
        if (!ok) die(reason);
        printf("bundle=%s\nversion_code=%llu\nversion_name=%s\nmain_ability=%s\nservice=%d\n",
               m.bundle, (unsigned long long)m.version_code, m.version_name,
               m.main_ability, m.has_service_extension ? 1 : 0);
        return 0;
    }

    if (strcmp(cmd, "check-bm-dump") == 0) {
        if (argc != 4) die("usage: ohhap-ctl check-bm-dump <expected-bundle> <dump-file>");
        char *raw = read_entire_file(argv[3], 4 * 1024 * 1024);
        if (!raw) die("无法读取 bm dump 输出。");
        struct ohhap_device_info info;
        char reason[OHHAP_REASON_MAX];
        bool ok = ohhap_parse_bm_dump(raw, argv[2], &info, reason);
        free(raw);
        if (!ok) die(reason);
        printf("bundle=%s\nversion_code=%llu\nversion_name=%s\nuid=%llu\napp_id=%s\nfingerprint=%s\nmain_ability=%s\nicon=%s\nvisible=%d\n",
               info.bundle, (unsigned long long)info.version_code, info.version_name,
               (unsigned long long)info.uid, info.app_id, info.fingerprint,
               info.main_ability, info.icon_name, info.has_visible_entry ? 1 : 0);
        return 0;
    }

    if (strcmp(cmd, "check-bm-install") == 0) {
        if (argc != 4) die("usage: ohhap-ctl check-bm-install <service:0|1> <output-file>");
        bool svc = strcmp(argv[2], "1") == 0;
        char *raw = read_entire_file(argv[3], 256 * 1024);
        if (!raw) die("无法读取 bm install 输出。");
        char reason[OHHAP_REASON_MAX];
        bool ok = ohhap_check_bm_install(raw, svc, reason);
        free(raw);
        if (!ok) die(reason);
        printf("ok\n");
        return 0;
    }

    if (strcmp(cmd, "check-signer") == 0) {
        if (argc != 5) die("usage: ohhap-ctl check-signer <expected-sha|none> <actual-sha> <verified:0|1>");
        bool verified = strcmp(argv[4], "1") == 0;
        char reason[OHHAP_REASON_MAX];
        if (!ohhap_check_signature_policy(true, verified, argv[2], argv[3], reason)) {
            die(reason);
        }
        printf("ok\n");
        return 0;
    }

    if (strcmp(cmd, "init") == 0) {
        if (argc != 5) die("usage: ohhap-ctl init <app_dir> <project> <repo>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) {
            ohapp_state_init(&st, argv[3], argv[4]);
            save_state(argv[2], &st);
        }
        char kind_path[PATH_MAX];
        snprintf(kind_path, sizeof(kind_path), "%s/kind", argv[2]);
        (void)write_atomic(kind_path, "hap\n", 0644);
        return 0;
    }

    if (strcmp(cmd, "get") == 0) {
        if (argc != 4) die("usage: ohhap-ctl get <app_dir> <field>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        const char *f = argv[3];
        if (strcmp(f, "project") == 0) printf("%s\n", st.project);
        else if (strcmp(f, "repo") == 0) printf("%s\n", st.repo);
        else if (strcmp(f, "stable") == 0) printf("%s\n", st.stable);
        else if (strcmp(f, "candidate") == 0) printf("%s\n", st.candidate);
        else if (strcmp(f, "previous_stable") == 0) printf("%s\n", st.previous_stable);
        else if (strcmp(f, "active") == 0) printf("%s\n", st.active);
        else if (strcmp(f, "active_release") == 0) printf("%s\n", ohapp_active_release_id(&st));
        else if (strcmp(f, "last_error") == 0) printf("%s\n", st.last_error);
        else die("unknown field");
        return 0;
    }

    if (strcmp(cmd, "next-id") == 0) {
        if (argc != 4) die("usage: ohhap-ctl next-id <app_dir> <hap-file>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        char hex[OHAPP_SHA_HEX_LEN + 1];
        if (!ohapp_sha256_file(argv[3], hex)) die("failed to hash hap");
        char id[OHAPP_ID_MAX + 1];
        if (!ohapp_format_release_id(st.next_seq, hex, id)) die("format release id failed");
        printf("%s %s\n", id, hex);
        return 0;
    }

    if (strcmp(cmd, "tx-begin") == 0) {
        if (argc != 7) die("usage: ohhap-ctl tx-begin <app_dir> <op> <phase> <target> <staging>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        struct ohapp_tx tx;
        memset(&tx, 0, sizeof(tx));
        snprintf(tx.op, sizeof(tx.op), "%s", argv[3]);
        snprintf(tx.phase, sizeof(tx.phase), "%s", argv[4]);
        snprintf(tx.prev_stable, sizeof(tx.prev_stable), "%s", st.stable);
        snprintf(tx.prev_candidate, sizeof(tx.prev_candidate), "%s", st.candidate);
        snprintf(tx.prev_active, sizeof(tx.prev_active), "%s", st.active);
        snprintf(tx.target_release, sizeof(tx.target_release), "%s", argv[5]);
        snprintf(tx.staging_dir, sizeof(tx.staging_dir), "%s", argv[6]);
        char buf[1024], path[PATH_MAX];
        if (!ohapp_format_tx_kv(&tx, buf, sizeof(buf))) die("format tx failed");
        snprintf(path, sizeof(path), "%s/tx.state", argv[2]);
        if (!write_atomic(path, buf, 0644)) die("write tx.state failed");
        return 0;
    }

    if (strcmp(cmd, "tx-phase") == 0) {
        if (argc != 5) die("usage: ohhap-ctl tx-phase <app_dir> <phase> <target>");
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/tx.state", argv[2]);
        char *raw = read_entire_file(path, 4096);
        if (!raw) die("tx.state missing");
        struct ohapp_tx tx;
        bool ok = ohapp_parse_tx_kv(raw, &tx);
        free(raw);
        if (!ok) die("invalid tx.state");
        snprintf(tx.phase, sizeof(tx.phase), "%s", argv[3]);
        if (argv[4][0]) snprintf(tx.target_release, sizeof(tx.target_release), "%s", argv[4]);
        char buf[1024];
        if (!ohapp_format_tx_kv(&tx, buf, sizeof(buf))) die("format tx failed");
        if (!write_atomic(path, buf, 0644)) die("write tx.state failed");
        return 0;
    }

    if (strcmp(cmd, "tx-clear") == 0) {
        if (argc != 3) die("usage: ohhap-ctl tx-clear <app_dir>");
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/tx.state", argv[2]);
        (void)unlink(path);
        return 0;
    }

    if (strcmp(cmd, "record-error") == 0) {
        if (argc != 4) die("usage: ohhap-ctl record-error <app_dir> <msg>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        ohapp_apply_build_failure(&st, argv[3]);
        save_state(argv[2], &st);
        return 0;
    }

    if (strcmp(cmd, "commit-release") == 0) {
        if (argc != 11) {
            die("usage: ohhap-ctl commit-release <app_dir> <rel_id> <as_cand:0|1> <git_head> <dirty> <bundle> <ver_code> <ver_name> <signer_sha>");
        }
        const char *app_dir = argv[2];
        const char *rel_id = argv[3];
        bool as_cand = strcmp(argv[4], "1") == 0;
        const char *git_head = argv[5];
        const char *dirty = argv[6];
        const char *bundle = argv[7];
        const char *ver_code = argv[8];
        const char *ver_name = argv[9];
        const char *signer_sha = argv[10];

        struct ohapp_state st;
        if (!load_state(app_dir, &st)) die("state not initialized");

        char hap_path[PATH_MAX], sha_path[PATH_MAX], meta_path[PATH_MAX];
        snprintf(hap_path, sizeof(hap_path), "%s/releases/%s/entry-signed.hap", app_dir, rel_id);
        char hex[OHAPP_SHA_HEX_LEN + 1];
        if (!ohapp_sha256_file(hap_path, hex)) die("release hap missing");
        snprintf(sha_path, sizeof(sha_path), "%s/releases/%s/sha256", app_dir, rel_id);
        char sha_line[OHAPP_SHA_HEX_LEN + 4];
        snprintf(sha_line, sizeof(sha_line), "%s\n", hex);
        if (!write_atomic(sha_path, sha_line, 0644)) die("write sha256 failed");

        char meta_json[2048];
        snprintf(meta_json, sizeof(meta_json),
                 "{\n"
                 "  \"release_id\": \"%s\",\n"
                 "  \"kind\": \"hap\",\n"
                 "  \"bundle\": \"%s\",\n"
                 "  \"version_code\": %s,\n"
                 "  \"version_name\": \"%s\",\n"
                 "  \"hap_sha256\": \"%s\",\n"
                 "  \"signer_sha256\": \"%s\",\n"
                 "  \"git_head\": \"%s\",\n"
                 "  \"git_dirty\": %s\n"
                 "}\n",
                 rel_id, bundle, ver_code, ver_name, hex, signer_sha,
                 git_head, strcmp(dirty, "true") == 0 ? "true" : "false");
        snprintf(meta_path, sizeof(meta_path), "%s/releases/%s/release.json", app_dir, rel_id);
        if (!write_atomic(meta_path, meta_json, 0644)) die("write release.json failed");

        char nonce[33] = "0123456789abcdef0123456789abcdef";
        if (as_cand) {
            int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
            uint8_t raw[16];
            if (fd >= 0 && read(fd, raw, sizeof(raw)) == (ssize_t)sizeof(raw)) {
                static const char hx[] = "0123456789abcdef";
                for (int i = 0; i < 16; ++i) {
                    nonce[i * 2] = hx[raw[i] >> 4];
                    nonce[i * 2 + 1] = hx[raw[i] & 0x0f];
                }
                nonce[32] = '\0';
            }
            if (fd >= 0) close(fd);
        }
        if (!ohapp_apply_build_success(&st, rel_id, as_cand, as_cand ? nonce : "")) {
            die("apply build success failed");
        }
        save_state(app_dir, &st);
        printf("%s\n", hex);
        return 0;
    }

    if (strcmp(cmd, "keep") == 0) {
        if (argc != 3) die("usage: ohhap-ctl keep <app_dir>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        if (!st.candidate[0] || !verify_hap_release(argv[2], st.candidate)) {
            die("candidate release missing or failed integrity verification");
        }
        if (!ohapp_apply_keep(&st)) die("no active candidate to keep");
        save_state(argv[2], &st);
        printf("%s\n", st.stable);
        return 0;
    }

    if (strcmp(cmd, "rollback") == 0) {
        if (argc < 3 || argc > 4) die("usage: ohhap-ctl rollback <app_dir> [previous]");
        bool to_prev = (argc == 4 && strcmp(argv[3], "previous") == 0);
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        const char *target = to_prev ? st.previous_stable : st.stable;
        if (!verify_hap_release(argv[2], target)) die("target stable release failed verification");
        if (!ohapp_apply_rollback(&st, to_prev)) die("rollback failed");
        save_state(argv[2], &st);
        printf("%s\n", st.stable);
        return 0;
    }

    if (strcmp(cmd, "recover") == 0) {
        if (argc != 3) die("usage: ohhap-ctl recover <app_dir>");
        struct ohapp_state st;
        if (!load_state(argv[2], &st)) die("state not initialized");
        char tx_path[PATH_MAX];
        snprintf(tx_path, sizeof(tx_path), "%s/tx.state", argv[2]);
        struct ohapp_tx tx;
        const struct ohapp_tx *tx_ptr = NULL;
        char *tx_raw = read_entire_file(tx_path, 4096);
        if (tx_raw) {
            if (ohapp_parse_tx_kv(tx_raw, &tx)) tx_ptr = &tx;
            free(tx_raw);
        }
        bool stable_ok = verify_hap_release(argv[2], st.stable);
        bool cand_ok = verify_hap_release(argv[2], st.candidate);
        bool prev_ok = tx_ptr ? verify_hap_release(argv[2], tx_ptr->prev_stable) : false;
        char reason[128];
        if (!ohapp_reconcile_recovery(&st, tx_ptr, stable_ok, cand_ok, prev_ok, reason)) {
            die("no verified stable release available for recovery");
        }
        save_state(argv[2], &st);
        (void)unlink(tx_path);
        printf("%s\n", reason);
        return 0;
    }

    if (strcmp(cmd, "write-scene") == 0) {
        if (argc != 10) {
            die("usage: ohhap-ctl write-scene <app_dir> <uid> <bundle> <ver_code> <ver_name> <signer_sha> <dev_uid> <app_id>");
        }
        const char *app_dir = argv[2];
        const char *uid_s = argv[3];
        const char *bundle = argv[4];
        const char *ver_code = argv[5];
        const char *ver_name = argv[6];
        const char *signer_sha = argv[7];
        const char *dev_uid = argv[8];
        const char *app_id = argv[9];

        struct ohapp_state st;
        if (!load_state(app_dir, &st)) die("state not initialized");
        const char *active_rel = ohapp_active_release_id(&st);
        char sha[OHAPP_SHA_HEX_LEN + 1] = "none";
        char git_head[96] = "unknown";
        char git_dirty[16] = "false";
        if (active_rel[0]) {
            char p[PATH_MAX];
            snprintf(p, sizeof(p), "%s/releases/%s/sha256", app_dir, active_rel);
            read_trimmed_small(p, sha, sizeof(sha), "none");
            snprintf(p, sizeof(p), "%s/releases/%s/git.head", app_dir, active_rel);
            read_trimmed_small(p, git_head, sizeof(git_head), "unknown");
            snprintf(p, sizeof(p), "%s/releases/%s/git.dirty", app_dir, active_rel);
            read_trimmed_small(p, git_dirty, sizeof(git_dirty), "false");
        }

        char scene[2048];
        snprintf(scene, sizeof(scene),
                 "{\n"
                 "  \"kind\": \"hap\",\n"
                 "  \"project\": \"%s\",\n"
                 "  \"uid\": %s,\n"
                 "  \"repo_path\": \"%s\",\n"
                 "  \"bundle\": \"%s\",\n"
                 "  \"version_code\": %s,\n"
                 "  \"version_name\": \"%s\",\n"
                 "  \"device_uid\": %s,\n"
                 "  \"app_id\": \"%s\",\n"
                 "  \"signer_sha256\": \"%s\",\n"
                 "  \"active_role\": \"%s\",\n"
                 "  \"active_release\": \"%s\",\n"
                 "  \"stable_release\": \"%s\",\n"
                 "  \"candidate_release\": \"%s\",\n"
                 "  \"previous_stable\": \"%s\",\n"
                 "  \"artifact_sha256\": \"%s\",\n"
                 "  \"git_head\": \"%s\",\n"
                 "  \"git_dirty\": %s,\n"
                 "  \"last_error\": \"%s\"\n"
                 "}\n",
                 st.project, uid_s, st.repo, bundle, ver_code, ver_name,
                 dev_uid, app_id, signer_sha,
                 st.active[0] ? st.active : "none",
                 active_rel, st.stable, st.candidate, st.previous_stable,
                 sha, git_head, strcmp(git_dirty, "true") == 0 ? "true" : "false",
                 st.last_error);
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/scene.json", app_dir);
        if (!write_atomic(path, scene, 0644)) die("write scene.json failed");
        return 0;
    }

    die("unknown subcommand");
    return 1;
}

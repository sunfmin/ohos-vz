#define _GNU_SOURCE
#include "policy.h"
#include "release_policy.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void die(const char *msg) {
    fprintf(stderr, "ohapp-ctl: %s\n", msg);
    exit(1);
}

static bool read_file_all(const char *path, char *buf, size_t buf_sz) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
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

static bool write_file_atomic(const char *path, const char *data, mode_t mode) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
    int fd = open(tmp, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t len = strlen(data);
    const char *p = data;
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

static void random_hex_nonce(char out[33]) {
    uint8_t raw[16];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) die("cannot open /dev/urandom");
    size_t got = 0;
    while (got < sizeof(raw)) {
        ssize_t n = read(fd, raw + got, sizeof(raw) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            die("short read from /dev/urandom");
        }
        got += (size_t)n;
    }
    close(fd);
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(raw); ++i) {
        out[i * 2] = digits[raw[i] >> 4];
        out[i * 2 + 1] = digits[raw[i] & 0x0fu];
    }
    out[32] = '\0';
}

static bool verify_release_artifact(const char *app_dir, const char *rel_id, char sha_out[OHAPP_SHA_HEX_LEN + 1]) {
    if (sha_out) sha_out[0] = '\0';
    if (!rel_id || !rel_id[0] || !ohapp_valid_release_id(rel_id)) return false;
    char sha_path[PATH_MAX], bin_path[PATH_MAX];
    snprintf(sha_path, sizeof(sha_path), "%s/releases/%s/binary.sha256", app_dir, rel_id);
    snprintf(bin_path, sizeof(bin_path), "%s/releases/%s/bin/focus-timer", app_dir, rel_id);
    char expected[128];
    if (!read_file_all(sha_path, expected, sizeof(expected))) return false;
    size_t len = strlen(expected);
    while (len > 0 && (expected[len - 1] == '\n' || expected[len - 1] == '\r' || expected[len - 1] == ' ')) {
        expected[--len] = '\0';
    }
    if (!ohapp_valid_sha256(expected)) return false;
    char actual[OHAPP_SHA_HEX_LEN + 1];
    if (!ohapp_sha256_file(bin_path, actual)) return false;
    if (strcmp(expected, actual) != 0) return false;
    if (sha_out) snprintf(sha_out, OHAPP_SHA_HEX_LEN + 1, "%s", actual);
    return true;
}

static void save_state_and_json(const char *app_dir, const struct ohapp_state *st) {
    char kv_path[PATH_MAX], json_path[PATH_MAX];
    snprintf(kv_path, sizeof(kv_path), "%s/current.state", app_dir);
    snprintf(json_path, sizeof(json_path), "%s/current.json", app_dir);

    char kv[2048];
    if (!ohapp_format_state_kv(st, kv, sizeof(kv))) die("format state kv failed");
    if (!write_file_atomic(kv_path, kv, 0644)) die("write current.state failed");

    char active_sha[OHAPP_SHA_HEX_LEN + 1] = "";
    const char *active_rel = ohapp_active_release_id(st);
    if (active_rel[0]) {
        (void)verify_release_artifact(app_dir, active_rel, active_sha);
    }

    char json[4096];
    snprintf(json, sizeof(json),
             "{\n"
             "  \"schema\": 1,\n"
             "  \"project\": \"%s\",\n"
             "  \"repo\": \"%s\",\n"
             "  \"active\": \"%s\",\n"
             "  \"active_release\": \"%s\",\n"
             "  \"active_sha256\": \"%s\",\n"
             "  \"stable\": \"%s\",\n"
             "  \"candidate\": \"%s\",\n"
             "  \"previous_stable\": \"%s\",\n"
             "  \"last_error\": \"%s\",\n"
             "  \"next_seq\": %u\n"
             "}\n",
             st->project, st->repo, st->active, active_rel, active_sha,
             st->stable, st->candidate, st->previous_stable,
             st->last_error, st->next_seq);
    if (!write_file_atomic(json_path, json, 0644)) die("write current.json failed");
}

static void load_state_or_die(const char *app_dir, struct ohapp_state *st) {
    char kv_path[PATH_MAX], buf[2048];
    snprintf(kv_path, sizeof(kv_path), "%s/current.state", app_dir);
    if (!read_file_all(kv_path, buf, sizeof(buf))) die("current.state missing; run ohapp init");
    if (!ohapp_parse_state_kv(buf, st)) die("invalid current.state");
}

static void write_scene_json(const char *app_dir, const struct ohapp_state *st,
                             const char *uid_str, const char *bundle) {
    char scene_path[PATH_MAX];
    snprintf(scene_path, sizeof(scene_path), "%s/scene.json", app_dir);

    const char *active_rel = ohapp_active_release_id(st);
    char active_sha[OHAPP_SHA_HEX_LEN + 1] = "";
    char git_head[128] = "";
    char git_dirty[16] = "false";
    if (active_rel[0]) {
        (void)verify_release_artifact(app_dir, active_rel, active_sha);
        char prov_path[PATH_MAX], prov_buf[1024];
        snprintf(prov_path, sizeof(prov_path), "%s/releases/%s/provenance.kv", app_dir, active_rel);
        if (read_file_all(prov_path, prov_buf, sizeof(prov_buf))) {
            char *p = prov_buf;
            while (*p) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (strncmp(p, "git_head=", 9) == 0) snprintf(git_head, sizeof(git_head), "%s", p + 9);
                else if (strncmp(p, "git_dirty=", 10) == 0) snprintf(git_dirty, sizeof(git_dirty), "%s", p + 10);
                if (!nl) break;
                p = nl + 1;
            }
        }
    }

    char json[4096];
    snprintf(json, sizeof(json),
             "{\n"
             "  \"schema\": 1,\n"
             "  \"project\": \"%s\",\n"
             "  \"project_uid\": %s,\n"
             "  \"repo_path\": \"%s\",\n"
             "  \"bundle\": \"%s\",\n"
             "  \"ability\": \"EntryAbility\",\n"
             "  \"surface\": \"local-rfb\",\n"
             "  \"active_role\": \"%s\",\n"
             "  \"active_release\": \"%s\",\n"
             "  \"stable_release\": \"%s\",\n"
             "  \"candidate_release\": \"%s\",\n"
             "  \"previous_stable\": \"%s\",\n"
             "  \"artifact_sha256\": \"%s\",\n"
             "  \"git_head\": \"%s\",\n"
             "  \"git_dirty\": %s,\n"
             "  \"controls_path\": \"%s/preview/controls.json\",\n"
             "  \"state_path\": \"%s/state/state.json\",\n"
             "  \"socket_path\": \"%s/preview/rfb.sock\"\n"
             "}\n",
             st->project,
             (uid_str && uid_str[0]) ? uid_str : "0",
             st->repo,
             (bundle && bundle[0]) ? bundle : "com.sunfmin.preview",
             st->active, active_rel, st->stable, st->candidate, st->previous_stable,
             active_sha, git_head,
             (strcmp(git_dirty, "true") == 0) ? "true" : "false",
             app_dir, app_dir, app_dir);
    if (!write_file_atomic(scene_path, json, 0644)) die("write scene.json failed");
}

int main(int argc, char **argv) {
    if (argc < 2) die("missing subcommand");
    const char *cmd = argv[1];

    if (strcmp(cmd, "sha256") == 0 && argc == 3) {
        char hex[OHAPP_SHA_HEX_LEN + 1];
        if (!ohapp_sha256_file(argv[2], hex)) die("sha256 failed");
        printf("%s\n", hex);
        return 0;
    }

    if (strcmp(cmd, "nonce") == 0) {
        char nonce[33];
        random_hex_nonce(nonce);
        printf("%s\n", nonce);
        return 0;
    }

    if (strcmp(cmd, "init") == 0 && argc == 5) {
        const char *app_dir = argv[2];
        const char *project = argv[3];
        const char *repo = argv[4];
        if (!ohdev_valid_project_name(project)) die("invalid project name");
        char kv_path[PATH_MAX];
        snprintf(kv_path, sizeof(kv_path), "%s/current.state", app_dir);
        struct ohapp_state st;
        char buf[2048];
        if (read_file_all(kv_path, buf, sizeof(buf)) && ohapp_parse_state_kv(buf, &st)) {
            if (repo[0]) snprintf(st.repo, sizeof(st.repo), "%s", repo);
            save_state_and_json(app_dir, &st);
            return 0;
        }
        ohapp_state_init(&st, project, repo);
        save_state_and_json(app_dir, &st);
        return 0;
    }

    if (strcmp(cmd, "next-id") == 0 && argc == 4) {
        struct ohapp_state st;
        load_state_or_die(argv[2], &st);
        char hex[OHAPP_SHA_HEX_LEN + 1];
        if (!ohapp_sha256_file(argv[3], hex)) die("cannot hash binary");
        char rel_id[OHAPP_ID_MAX + 1];
        if (!ohapp_format_release_id(st.next_seq, hex, rel_id)) die("cannot format release id");
        printf("%s %s\n", rel_id, hex);
        return 0;
    }

    if (strcmp(cmd, "tx-begin") == 0 && argc == 7) {
        const char *app_dir = argv[2];
        struct ohapp_state st;
        load_state_or_die(app_dir, &st);
        struct ohapp_tx tx;
        memset(&tx, 0, sizeof(tx));
        snprintf(tx.op, sizeof(tx.op), "%s", argv[3]);
        snprintf(tx.phase, sizeof(tx.phase), "%s", argv[4]);
        snprintf(tx.prev_stable, sizeof(tx.prev_stable), "%s", st.stable);
        snprintf(tx.prev_candidate, sizeof(tx.prev_candidate), "%s", st.candidate);
        snprintf(tx.prev_active, sizeof(tx.prev_active), "%s", st.active);
        snprintf(tx.target_release, sizeof(tx.target_release), "%s", argv[5]);
        snprintf(tx.staging_dir, sizeof(tx.staging_dir), "%s", argv[6]);
        char tx_path[PATH_MAX], kv[2048];
        snprintf(tx_path, sizeof(tx_path), "%s/tx.state", app_dir);
        if (!ohapp_format_tx_kv(&tx, kv, sizeof(kv))) die("format tx failed");
        if (!write_file_atomic(tx_path, kv, 0644)) die("write tx.state failed");
        return 0;
    }

    if (strcmp(cmd, "tx-phase") == 0 && argc == 5) {
        const char *app_dir = argv[2];
        char tx_path[PATH_MAX], buf[2048];
        snprintf(tx_path, sizeof(tx_path), "%s/tx.state", app_dir);
        struct ohapp_tx tx;
        if (!read_file_all(tx_path, buf, sizeof(buf)) || !ohapp_parse_tx_kv(buf, &tx)) {
            die("tx.state missing");
        }
        snprintf(tx.phase, sizeof(tx.phase), "%s", argv[3]);
        if (argv[4][0]) snprintf(tx.target_release, sizeof(tx.target_release), "%s", argv[4]);
        char kv[2048];
        if (!ohapp_format_tx_kv(&tx, kv, sizeof(kv))) die("format tx failed");
        if (!write_file_atomic(tx_path, kv, 0644)) die("write tx.state failed");
        return 0;
    }

    if (strcmp(cmd, "tx-clear") == 0 && argc == 3) {
        char tx_path[PATH_MAX];
        snprintf(tx_path, sizeof(tx_path), "%s/tx.state", argv[2]);
        unlink(tx_path);
        return 0;
    }

    if (strcmp(cmd, "commit-release") == 0 && argc == 9) {
        // commit-release <app_dir> <rel_id> <as_candidate:0|1> <git_head> <git_dirty:true|false> <test_summary> <nonce>
        const char *app_dir = argv[2];
        const char *rel_id = argv[3];
        bool as_candidate = (strcmp(argv[4], "1") == 0);
        const char *git_head = argv[5];
        const char *git_dirty = argv[6];
        const char *test_summary = argv[7];
        const char *nonce = argv[8];

        struct ohapp_state st;
        load_state_or_die(app_dir, &st);

        char bin_path[PATH_MAX], sha_path[PATH_MAX], prov_path[PATH_MAX], man_path[PATH_MAX];
        snprintf(bin_path, sizeof(bin_path), "%s/releases/%s/bin/focus-timer", app_dir, rel_id);
        snprintf(sha_path, sizeof(sha_path), "%s/releases/%s/binary.sha256", app_dir, rel_id);
        snprintf(prov_path, sizeof(prov_path), "%s/releases/%s/provenance.kv", app_dir, rel_id);
        snprintf(man_path, sizeof(man_path), "%s/releases/%s/manifest.json", app_dir, rel_id);

        char sha_hex[OHAPP_SHA_HEX_LEN + 1];
        if (!ohapp_sha256_file(bin_path, sha_hex)) die("release binary missing");

        char sha_line[80];
        snprintf(sha_line, sizeof(sha_line), "%s\n", sha_hex);
        if (!write_file_atomic(sha_path, sha_line, 0644)) die("write binary.sha256 failed");

        char clean_head[128], clean_test[256];
        ohapp_sanitize_single_line(git_head, clean_head, sizeof(clean_head));
        ohapp_sanitize_single_line(test_summary, clean_test, sizeof(clean_test));

        char prov_buf[512];
        snprintf(prov_buf, sizeof(prov_buf), "git_head=%s\ngit_dirty=%s\n",
                 clean_head, (strcmp(git_dirty, "true") == 0) ? "true" : "false");
        if (!write_file_atomic(prov_path, prov_buf, 0644)) die("write provenance.kv failed");

        char man_buf[2048];
        snprintf(man_buf, sizeof(man_buf),
                 "{\n"
                 "  \"schema\": 1,\n"
                 "  \"release_id\": \"%s\",\n"
                 "  \"project\": \"%s\",\n"
                 "  \"repo\": \"%s\",\n"
                 "  \"binary_sha256\": \"%s\",\n"
                 "  \"git_head\": \"%s\",\n"
                 "  \"git_dirty\": %s,\n"
                 "  \"test_summary\": \"%s\",\n"
                 "  \"built_at_epoch\": %ld\n"
                 "}\n",
                 rel_id, st.project, st.repo, sha_hex, clean_head,
                 (strcmp(git_dirty, "true") == 0) ? "true" : "false",
                 clean_test, (long)time(NULL));
        if (!write_file_atomic(man_path, man_buf, 0644)) die("write manifest.json failed");

        if (!ohapp_apply_build_success(&st, rel_id, as_candidate, nonce)) {
            die("failed to apply release transition");
        }
        save_state_and_json(app_dir, &st);

        char err_file[PATH_MAX];
        snprintf(err_file, sizeof(err_file), "%s/preview/build-error.txt", app_dir);
        unlink(err_file);
        printf("%s %s\n", rel_id, sha_hex);
        return 0;
    }

    if (strcmp(cmd, "record-error") == 0 && argc == 4) {
        const char *app_dir = argv[2];
        struct ohapp_state st;
        load_state_or_die(app_dir, &st);
        ohapp_apply_build_failure(&st, argv[3]);
        save_state_and_json(app_dir, &st);
        char err_file[PATH_MAX], line[OHAPP_ERR_MAX + 2];
        snprintf(err_file, sizeof(err_file), "%s/preview/build-error.txt", app_dir);
        snprintf(line, sizeof(line), "%s\n", st.last_error);
        (void)write_file_atomic(err_file, line, 0644);
        return 0;
    }

    if (strcmp(cmd, "keep") == 0 && argc == 3) {
        const char *app_dir = argv[2];
        struct ohapp_state st;
        load_state_or_die(app_dir, &st);
        if (!st.candidate[0] || strcmp(st.active, "candidate") != 0) {
            die("no active candidate to keep");
        }
        if (!verify_release_artifact(app_dir, st.candidate, NULL)) {
            die("candidate artifact integrity check failed");
        }
        if (!ohapp_apply_keep(&st)) die("keep transition failed");
        save_state_and_json(app_dir, &st);
        char err_file[PATH_MAX];
        snprintf(err_file, sizeof(err_file), "%s/preview/build-error.txt", app_dir);
        unlink(err_file);
        printf("%s\n", st.stable);
        return 0;
    }

    if (strcmp(cmd, "rollback") == 0 && (argc == 3 || argc == 4)) {
        const char *app_dir = argv[2];
        bool to_prev = (argc == 4 && strcmp(argv[3], "previous") == 0);
        struct ohapp_state st;
        load_state_or_die(app_dir, &st);
        const char *target = to_prev ? st.previous_stable : st.stable;
        if (!verify_release_artifact(app_dir, target, NULL)) {
            die("target stable artifact integrity check failed");
        }
        if (!ohapp_apply_rollback(&st, to_prev)) die("rollback transition failed");
        save_state_and_json(app_dir, &st);
        printf("%s\n", st.stable);
        return 0;
    }

    if (strcmp(cmd, "recover") == 0 && argc == 3) {
        const char *app_dir = argv[2];
        struct ohapp_state st;
        load_state_or_die(app_dir, &st);
        char tx_path[PATH_MAX], tx_buf[2048];
        snprintf(tx_path, sizeof(tx_path), "%s/tx.state", app_dir);
        struct ohapp_tx tx;
        bool has_tx = read_file_all(tx_path, tx_buf, sizeof(tx_buf)) && ohapp_parse_tx_kv(tx_buf, &tx);

        bool stable_ok = verify_release_artifact(app_dir, st.stable, NULL);
        bool cand_ok = verify_release_artifact(app_dir, st.candidate, NULL);
        bool prev_ok = has_tx ? verify_release_artifact(app_dir, tx.prev_stable, NULL) : false;

        char reason[128];
        if (!ohapp_reconcile_recovery(&st, has_tx ? &tx : NULL, stable_ok, cand_ok, prev_ok, reason)) {
            die("unable to recover: no verified stable release");
        }
        if (has_tx) unlink(tx_path);
        save_state_and_json(app_dir, &st);
        printf("%s\n", reason);
        return 0;
    }

    if (strcmp(cmd, "write-scene") == 0 && argc == 5) {
        struct ohapp_state st;
        load_state_or_die(argv[2], &st);
        write_scene_json(argv[2], &st, argv[3], argv[4]);
        return 0;
    }

    if (strcmp(cmd, "get") == 0 && argc == 4) {
        struct ohapp_state st;
        load_state_or_die(argv[2], &st);
        const char *field = argv[3];
        if (strcmp(field, "active") == 0) printf("%s\n", st.active);
        else if (strcmp(field, "stable") == 0) printf("%s\n", st.stable);
        else if (strcmp(field, "candidate") == 0) printf("%s\n", st.candidate);
        else if (strcmp(field, "previous_stable") == 0) printf("%s\n", st.previous_stable);
        else if (strcmp(field, "active_release") == 0) printf("%s\n", ohapp_active_release_id(&st));
        else if (strcmp(field, "trial_nonce") == 0) printf("%s\n", st.trial_nonce);
        else if (strcmp(field, "repo") == 0) printf("%s\n", st.repo);
        else if (strcmp(field, "last_error") == 0) printf("%s\n", st.last_error);
        else if (strcmp(field, "next_seq") == 0) printf("%u\n", st.next_seq);
        else die("unknown field");
        return 0;
    }

    if (strcmp(cmd, "validate-action") == 0 && argc == 4) {
        struct ohapp_state st;
        load_state_or_die(argv[2], &st);
        if (strcmp(st.active, "candidate") != 0 || !ohapp_valid_nonce(st.trial_nonce)) return 1;
        char req_buf[256];
        if (!read_file_all(argv[3], req_buf, sizeof(req_buf))) return 1;
        char verb[16];
        if (!ohapp_validate_action_request(req_buf, st.trial_nonce, verb)) return 1;
        printf("%s\n", verb);
        return 0;
    }

    die("unknown subcommand or argument count");
    return 1;
}

#include "../../Guest/devspace/release_policy.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void test_sha256_vectors(void) {
    struct ohapp_sha256_ctx ctx;
    char hex[OHAPP_SHA_HEX_LEN + 1];

    // Empty string NIST vector.
    ohapp_sha256_init(&ctx);
    ohapp_sha256_final_hex(&ctx, hex);
    assert(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    assert(ohapp_valid_sha256(hex));

    // "abc" NIST vector.
    ohapp_sha256_init(&ctx);
    ohapp_sha256_update(&ctx, (const uint8_t *)"abc", 3);
    ohapp_sha256_final_hex(&ctx, hex);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    // File hashing helper.
    char tmpl[] = "/tmp/ohapp_sha_XXXXXX";
    int fd = mkstemp(tmpl);
    assert(fd >= 0);
    assert(write(fd, "abc", 3) == 3);
    close(fd);
    char fhex[OHAPP_SHA_HEX_LEN + 1];
    assert(ohapp_sha256_file(tmpl, fhex));
    assert(strcmp(fhex, hex) == 0);
    unlink(tmpl);
}

static void test_identifiers_and_action_requests(void) {
    assert(ohapp_valid_release_id("rel-0001-ba7816bf8f01"));
    assert(!ohapp_valid_release_id(""));
    assert(!ohapp_valid_release_id("../escape"));
    assert(!ohapp_valid_release_id("rel/slash"));
    assert(!ohapp_valid_release_id("RelUpper"));

    const char *nonce = "0123456789abcdef0123456789abcdef";
    assert(ohapp_valid_nonce(nonce));
    assert(!ohapp_valid_nonce("short"));
    assert(!ohapp_valid_nonce("0123456789abcdefZZZZ"));

    char verb[16];
    assert(ohapp_validate_action_request("keep 0123456789abcdef0123456789abcdef\n", nonce, verb));
    assert(strcmp(verb, "keep") == 0);
    assert(ohapp_validate_action_request("rollback 0123456789abcdef0123456789abcdef\n", nonce, verb));
    assert(strcmp(verb, "rollback") == 0);

    // Reject wrong nonce, shell injection, unknown verbs, and extra arguments.
    assert(!ohapp_validate_action_request("keep deadbeefdeadbeefdeadbeefdeadbeef\n", nonce, verb));
    assert(!ohapp_validate_action_request("rm 0123456789abcdef0123456789abcdef\n", nonce, verb));
    assert(!ohapp_validate_action_request("keep 0123456789abcdef0123456789abcdef;id\n", nonce, verb));
    assert(!ohapp_validate_action_request("keep 0123456789abcdef0123456789abcdef extra\n", nonce, verb));
}

static void test_reversible_lifecycle(void) {
    struct ohapp_state st;
    ohapp_state_init(&st, "focus-timer", "/workspace/focus-timer");

    const char *sha1 = "1111111111111111111111111111111111111111111111111111111111111111";
    const char *sha2 = "2222222222222222222222222222222222222222222222222222222222222222";
    const char *nonce = "abcdef0123456789abcdef0123456789";

    char rel1[OHAPP_ID_MAX + 1], rel2[OHAPP_ID_MAX + 1];
    assert(ohapp_format_release_id(st.next_seq, sha1, rel1));
    assert(strcmp(rel1, "rel-0001-111111111111") == 0);

    // Initial build promotes to stable.
    assert(ohapp_apply_build_success(&st, rel1, false, ""));
    assert(strcmp(st.stable, rel1) == 0);
    assert(strcmp(st.active, "stable") == 0);
    assert(strcmp(ohapp_active_release_id(&st), rel1) == 0);
    assert(st.next_seq == 2);

    // Failed candidate build records sanitized error while preserving active stable release.
    ohapp_apply_build_failure(&st, "src/ui.zig:14: error: expected ';'\n\"quoted\"");
    assert(strcmp(st.stable, rel1) == 0);
    assert(strcmp(st.active, "stable") == 0);
    assert(st.candidate[0] == '\0');
    assert(strchr(st.last_error, '\n') == NULL);
    assert(strchr(st.last_error, '"') == NULL);

    // Successful candidate trial activates candidate while retaining stable.
    assert(ohapp_format_release_id(st.next_seq, sha2, rel2));
    assert(ohapp_apply_build_success(&st, rel2, true, nonce));
    assert(strcmp(st.stable, rel1) == 0);
    assert(strcmp(st.candidate, rel2) == 0);
    assert(strcmp(st.active, "candidate") == 0);
    assert(strcmp(ohapp_active_release_id(&st), rel2) == 0);
    assert(st.last_error[0] == '\0');

    // Rollback reverts cleanly to stable.
    assert(ohapp_apply_rollback(&st, false));
    assert(strcmp(st.active, "stable") == 0);
    assert(strcmp(st.stable, rel1) == 0);
    assert(st.candidate[0] == '\0');
    assert(st.trial_nonce[0] == '\0');

    // Re-try and keep promotes candidate to stable and preserves previous_stable.
    assert(ohapp_apply_build_success(&st, rel2, true, nonce));
    assert(ohapp_apply_keep(&st));
    assert(strcmp(st.active, "stable") == 0);
    assert(strcmp(st.stable, rel2) == 0);
    assert(strcmp(st.previous_stable, rel1) == 0);
    assert(st.candidate[0] == '\0');

    // Emergency rollback --to-previous swaps back to rel1.
    assert(ohapp_apply_rollback(&st, true));
    assert(strcmp(st.stable, rel1) == 0);
    assert(strcmp(st.previous_stable, rel2) == 0);
}

static void test_interrupted_update_recovery(void) {
    struct ohapp_state st;
    struct ohapp_tx tx;
    char reason[128];

    // Case 1: Interrupted mid-try during switching phase -> restores verified stable.
    ohapp_state_init(&st, "focus-timer", "/workspace/focus-timer");
    snprintf(st.stable, sizeof(st.stable), "rel-0001-111111111111");
    snprintf(st.candidate, sizeof(st.candidate), "rel-0002-222222222222");
    snprintf(st.active, sizeof(st.active), "candidate");
    memset(&tx, 0, sizeof(tx));
    snprintf(tx.op, sizeof(tx.op), "try");
    snprintf(tx.phase, sizeof(tx.phase), "switching");
    snprintf(tx.prev_stable, sizeof(tx.prev_stable), "rel-0001-111111111111");
    snprintf(tx.target_release, sizeof(tx.target_release), "rel-0002-222222222222");

    assert(ohapp_reconcile_recovery(&st, &tx, true, false, true, reason));
    assert(strcmp(st.active, "stable") == 0);
    assert(strcmp(st.stable, "rel-0001-111111111111") == 0);
    assert(st.candidate[0] == '\0');
    assert(strstr(reason, "reverted interrupted try") != NULL);

    // Case 2: Interrupted keep AFTER new stable committed & verified -> finalizes keep.
    ohapp_state_init(&st, "focus-timer", "/workspace/focus-timer");
    snprintf(st.stable, sizeof(st.stable), "rel-0002-222222222222");
    snprintf(st.active, sizeof(st.active), "stable");
    memset(&tx, 0, sizeof(tx));
    snprintf(tx.op, sizeof(tx.op), "keep");
    snprintf(tx.phase, sizeof(tx.phase), "switching");
    snprintf(tx.prev_stable, sizeof(tx.prev_stable), "rel-0001-111111111111");
    snprintf(tx.target_release, sizeof(tx.target_release), "rel-0002-222222222222");
    assert(ohapp_reconcile_recovery(&st, &tx, true, false, true, reason));
    assert(strcmp(st.stable, "rel-0002-222222222222") == 0);
    assert(strstr(reason, "finalized committed keep") != NULL);

    // Case 3: No tx file, but candidate binary is corrupted -> falls back to stable.
    ohapp_state_init(&st, "focus-timer", "/workspace/focus-timer");
    snprintf(st.stable, sizeof(st.stable), "rel-0001-111111111111");
    snprintf(st.candidate, sizeof(st.candidate), "rel-0002-222222222222");
    snprintf(st.active, sizeof(st.active), "candidate");
    assert(ohapp_reconcile_recovery(&st, NULL, true, false, false, reason));
    assert(strcmp(st.active, "stable") == 0);
    assert(strcmp(st.stable, "rel-0001-111111111111") == 0);
    assert(st.candidate[0] == '\0');
}

static void test_kv_serialization_roundtrip(void) {
    struct ohapp_state a, b;
    ohapp_state_init(&a, "focus-timer", "/workspace/focus-timer");
    snprintf(a.stable, sizeof(a.stable), "rel-0001-111111111111");
    snprintf(a.candidate, sizeof(a.candidate), "rel-0002-222222222222");
    snprintf(a.active, sizeof(a.active), "candidate");
    snprintf(a.trial_nonce, sizeof(a.trial_nonce), "0123456789abcdef0123456789abcdef");
    a.next_seq = 3;

    char kv[2048];
    assert(ohapp_format_state_kv(&a, kv, sizeof(kv)));
    assert(ohapp_parse_state_kv(kv, &b));
    assert(strcmp(a.project, b.project) == 0);
    assert(strcmp(a.repo, b.repo) == 0);
    assert(strcmp(a.stable, b.stable) == 0);
    assert(strcmp(a.candidate, b.candidate) == 0);
    assert(strcmp(a.active, b.active) == 0);
    assert(strcmp(a.trial_nonce, b.trial_nonce) == 0);
    assert(a.next_seq == b.next_seq);

    struct ohapp_tx tx1, tx2;
    memset(&tx1, 0, sizeof(tx1));
    snprintf(tx1.op, sizeof(tx1.op), "try");
    snprintf(tx1.phase, sizeof(tx1.phase), "staging");
    snprintf(tx1.prev_stable, sizeof(tx1.prev_stable), "rel-0001-111111111111");
    snprintf(tx1.target_release, sizeof(tx1.target_release), "rel-0002-222222222222");
    assert(ohapp_format_tx_kv(&tx1, kv, sizeof(kv)));
    assert(ohapp_parse_tx_kv(kv, &tx2));
    assert(strcmp(tx1.op, tx2.op) == 0);
    assert(strcmp(tx1.phase, tx2.phase) == 0);
    assert(strcmp(tx1.prev_stable, tx2.prev_stable) == 0);
    assert(strcmp(tx1.target_release, tx2.target_release) == 0);
}

int main(void) {
    test_sha256_vectors();
    test_identifiers_and_action_requests();
    test_reversible_lifecycle();
    test_interrupted_update_recovery();
    test_kv_serialization_roundtrip();
    printf("app_release_test passed\n");
    return 0;
}

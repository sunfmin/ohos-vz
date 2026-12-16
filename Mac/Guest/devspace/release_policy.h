#ifndef OHAPP_RELEASE_POLICY_H
#define OHAPP_RELEASE_POLICY_H

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OHAPP_ID_MAX 64u
#define OHAPP_SHA_HEX_LEN 64u
#define OHAPP_PATH_MAX 256u
#define OHAPP_ERR_MAX 256u

// Compact FIPS 180-4 SHA-256 for content-addressing and artifact verification.
struct ohapp_sha256_ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
};

static inline uint32_t ohapp_rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static inline void ohapp_sha256_transform(struct ohapp_sha256_ctx *ctx, const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    uint32_t m[64];
    for (int i = 0; i < 16; ++i) {
        m[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = ohapp_rotr32(m[i - 15], 7) ^ ohapp_rotr32(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = ohapp_rotr32(m[i - 2], 17) ^ ohapp_rotr32(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = ohapp_rotr32(e, 6) ^ ohapp_rotr32(e, 11) ^ ohapp_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k[i] + m[i];
        uint32_t s0 = ohapp_rotr32(a, 2) ^ ohapp_rotr32(a, 13) ^ ohapp_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static inline void ohapp_sha256_init(struct ohapp_sha256_ctx *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
}

static inline void ohapp_sha256_update(struct ohapp_sha256_ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            ohapp_sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static inline void ohapp_sha256_final_hex(struct ohapp_sha256_ctx *ctx, char hex_out[OHAPP_SHA_HEX_LEN + 1]) {
    size_t i = ctx->datalen;
    ctx->data[i++] = 0x80u;
    if (i > 56) {
        while (i < 64) ctx->data[i++] = 0;
        ohapp_sha256_transform(ctx, ctx->data);
        i = 0;
    }
    while (i < 56) ctx->data[i++] = 0;
    ctx->bitlen += (uint64_t)ctx->datalen * 8u;
    for (int j = 0; j < 8; ++j) {
        ctx->data[63 - j] = (uint8_t)((ctx->bitlen >> (j * 8)) & 0xffu);
    }
    ohapp_sha256_transform(ctx, ctx->data);
    static const char digits[] = "0123456789abcdef";
    for (int w = 0; w < 8; ++w) {
        uint32_t v = ctx->state[w];
        for (int b = 0; b < 4; ++b) {
            uint8_t byte = (uint8_t)((v >> ((3 - b) * 8)) & 0xffu);
            hex_out[w * 8 + b * 2] = digits[byte >> 4];
            hex_out[w * 8 + b * 2 + 1] = digits[byte & 0x0fu];
        }
    }
    hex_out[OHAPP_SHA_HEX_LEN] = '\0';
}

static inline bool ohapp_sha256_file(const char *path, char hex_out[OHAPP_SHA_HEX_LEN + 1]) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    struct ohapp_sha256_ctx ctx;
    ohapp_sha256_init(&ctx);
    uint8_t buf[8192];
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n > 0) ohapp_sha256_update(&ctx, buf, n);
        if (n < sizeof(buf)) {
            if (ferror(f)) {
                fclose(f);
                return false;
            }
            break;
        }
    }
    fclose(f);
    ohapp_sha256_final_hex(&ctx, hex_out);
    return true;
}

static inline bool ohapp_valid_release_id(const char *id) {
    if (!id || !id[0]) return false;
    size_t len = strlen(id);
    if (len == 0 || len > OHAPP_ID_MAX) return false;
    unsigned char first = (unsigned char)id[0];
    if (!(islower(first) || isdigit(first))) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)id[i];
        if (!(islower(c) || isdigit(c) || c == '-' || c == '_' || c == '.')) return false;
        if (c == '.' && i + 1 < len && id[i + 1] == '.') return false;
    }
    return true;
}

static inline bool ohapp_valid_sha256(const char *hex) {
    if (!hex || strlen(hex) != OHAPP_SHA_HEX_LEN) return false;
    for (size_t i = 0; i < OHAPP_SHA_HEX_LEN; ++i) {
        char c = hex[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static inline bool ohapp_valid_nonce(const char *nonce) {
    if (!nonce) return false;
    size_t len = strlen(nonce);
    if (len < 16 || len > 64) return false;
    for (size_t i = 0; i < len; ++i) {
        char c = nonce[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static inline void ohapp_sanitize_single_line(const char *in, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (!in) {
        out[0] = '\0';
        return;
    }
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < out_sz; ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            if (j > 0 && out[j - 1] != ' ') out[j++] = ' ';
        } else if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') {
            out[j++] = (char)c;
        }
    }
    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = '\0';
}

// Validates a touchscreen candidate action request: strictly "<keep|rollback> <nonce>\n".
// Rejects arbitrary commands, extra tokens, or mismatched nonces.
static inline bool ohapp_validate_action_request(const char *text, const char *expected_nonce,
                                                 char action_out[16]) {
    if (!text || !expected_nonce || !action_out || !ohapp_valid_nonce(expected_nonce)) return false;
    char buf[128];
    size_t len = strlen(text);
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r')) len--;
    if (len == 0 || len >= sizeof(buf)) return false;
    memcpy(buf, text, len);
    buf[len] = '\0';
    char *sp = strchr(buf, ' ');
    if (!sp || strchr(sp + 1, ' ') != NULL) return false;
    *sp = '\0';
    const char *verb = buf;
    const char *nonce = sp + 1;
    if (strcmp(verb, "keep") != 0 && strcmp(verb, "rollback") != 0) return false;
    if (strcmp(nonce, expected_nonce) != 0) return false;
    snprintf(action_out, 16, "%s", verb);
    return true;
}

struct ohapp_state {
    char project[OHAPP_ID_MAX + 1];
    char repo[OHAPP_PATH_MAX];
    char stable[OHAPP_ID_MAX + 1];
    char candidate[OHAPP_ID_MAX + 1];
    char previous_stable[OHAPP_ID_MAX + 1];
    char active[16]; // "", "stable", "candidate"
    char trial_nonce[OHAPP_ID_MAX + 1];
    char last_error[OHAPP_ERR_MAX];
    uint32_t next_seq;
};

struct ohapp_tx {
    char op[16];     // "build", "try", "keep", "rollback"
    char phase[16];  // "building", "staging", "switching"
    char prev_stable[OHAPP_ID_MAX + 1];
    char prev_candidate[OHAPP_ID_MAX + 1];
    char prev_active[16];
    char target_release[OHAPP_ID_MAX + 1];
    char staging_dir[OHAPP_PATH_MAX];
};

static inline void ohapp_state_init(struct ohapp_state *st, const char *project, const char *repo) {
    memset(st, 0, sizeof(*st));
    if (project) snprintf(st->project, sizeof(st->project), "%s", project);
    if (repo) snprintf(st->repo, sizeof(st->repo), "%s", repo);
    st->next_seq = 1;
}

static inline bool ohapp_format_release_id(uint32_t seq, const char *sha_hex, char out[OHAPP_ID_MAX + 1]) {
    if (!ohapp_valid_sha256(sha_hex) || !out) return false;
    int n = snprintf(out, OHAPP_ID_MAX + 1, "rel-%04u-%.12s", seq, sha_hex);
    return n > 0 && (size_t)n <= OHAPP_ID_MAX && ohapp_valid_release_id(out);
}

static inline bool ohapp_apply_build_success(struct ohapp_state *st, const char *release_id,
                                             bool as_candidate, const char *trial_nonce) {
    if (!st || !ohapp_valid_release_id(release_id)) return false;
    if (as_candidate) {
        if (!st->stable[0] || !ohapp_valid_nonce(trial_nonce)) return false;
        snprintf(st->candidate, sizeof(st->candidate), "%s", release_id);
        snprintf(st->active, sizeof(st->active), "candidate");
        snprintf(st->trial_nonce, sizeof(st->trial_nonce), "%s", trial_nonce);
    } else {
        if (st->stable[0] && strcmp(st->stable, release_id) != 0) {
            snprintf(st->previous_stable, sizeof(st->previous_stable), "%s", st->stable);
        }
        snprintf(st->stable, sizeof(st->stable), "%s", release_id);
        snprintf(st->active, sizeof(st->active), "stable");
        st->candidate[0] = '\0';
        st->trial_nonce[0] = '\0';
    }
    st->last_error[0] = '\0';
    st->next_seq += 1;
    return true;
}

static inline void ohapp_apply_build_failure(struct ohapp_state *st, const char *err_msg) {
    if (!st) return;
    ohapp_sanitize_single_line(err_msg && err_msg[0] ? err_msg : "build failed",
                               st->last_error, sizeof(st->last_error));
}

static inline bool ohapp_apply_keep(struct ohapp_state *st) {
    if (!st || !st->candidate[0] || strcmp(st->active, "candidate") != 0) return false;
    if (st->stable[0]) {
        snprintf(st->previous_stable, sizeof(st->previous_stable), "%s", st->stable);
    }
    snprintf(st->stable, sizeof(st->stable), "%s", st->candidate);
    st->candidate[0] = '\0';
    st->trial_nonce[0] = '\0';
    snprintf(st->active, sizeof(st->active), "stable");
    st->last_error[0] = '\0';
    return true;
}

static inline bool ohapp_apply_rollback(struct ohapp_state *st, bool to_previous) {
    if (!st) return false;
    if (to_previous) {
        if (!st->previous_stable[0]) return false;
        char old_stable[OHAPP_ID_MAX + 1];
        snprintf(old_stable, sizeof(old_stable), "%s", st->stable);
        snprintf(st->stable, sizeof(st->stable), "%s", st->previous_stable);
        snprintf(st->previous_stable, sizeof(st->previous_stable), "%s", old_stable);
        st->candidate[0] = '\0';
        st->trial_nonce[0] = '\0';
        snprintf(st->active, sizeof(st->active), "stable");
        return true;
    }
    if (!st->stable[0]) return false;
    st->candidate[0] = '\0';
    st->trial_nonce[0] = '\0';
    snprintf(st->active, sizeof(st->active), "stable");
    return true;
}

// Reconciles an interrupted transaction (tx != NULL) or invalid active pointer.
// Always prefers a verified stable release and never alters user data or git workspace.
static inline bool ohapp_reconcile_recovery(struct ohapp_state *st, const struct ohapp_tx *tx,
                                            bool stable_valid, bool candidate_valid,
                                            bool prev_stable_valid, char reason_out[128]) {
    if (!st) return false;
    if (reason_out) reason_out[0] = '\0';

    if (tx) {
        if (strcmp(tx->op, "keep") == 0 && tx->target_release[0] &&
            strcmp(st->stable, tx->target_release) == 0 && stable_valid) {
            st->candidate[0] = '\0';
            st->trial_nonce[0] = '\0';
            snprintf(st->active, sizeof(st->active), "stable");
            if (reason_out) snprintf(reason_out, 128, "finalized committed keep");
            return true;
        }
        if (tx->prev_stable[0] && prev_stable_valid) {
            snprintf(st->stable, sizeof(st->stable), "%s", tx->prev_stable);
            st->candidate[0] = '\0';
            st->trial_nonce[0] = '\0';
            snprintf(st->active, sizeof(st->active), "stable");
            if (reason_out) snprintf(reason_out, 128, "reverted interrupted %s (%s) to stable %s",
                                     tx->op, tx->phase, st->stable);
            return true;
        }
        if (stable_valid && st->stable[0]) {
            st->candidate[0] = '\0';
            st->trial_nonce[0] = '\0';
            snprintf(st->active, sizeof(st->active), "stable");
            if (reason_out) snprintf(reason_out, 128, "aborted interrupted %s, kept verified stable %s",
                                     tx->op, st->stable);
            return true;
        }
        return false;
    }

    if (strcmp(st->active, "candidate") == 0 && !candidate_valid) {
        if (!stable_valid || !st->stable[0]) return false;
        st->candidate[0] = '\0';
        st->trial_nonce[0] = '\0';
        snprintf(st->active, sizeof(st->active), "stable");
        if (reason_out) snprintf(reason_out, 128, "candidate invalid, fell back to stable %s", st->stable);
        return true;
    }
    if (strcmp(st->active, "stable") == 0 && !stable_valid) {
        return false;
    }
    if (reason_out) snprintf(reason_out, 128, "clean");
    return true;
}

static inline const char *ohapp_active_release_id(const struct ohapp_state *st) {
    if (!st) return "";
    if (strcmp(st->active, "candidate") == 0 && st->candidate[0]) return st->candidate;
    if (st->stable[0]) return st->stable;
    return "";
}

static inline bool ohapp_parse_state_kv(const char *text, struct ohapp_state *st) {
    if (!text || !st) return false;
    memset(st, 0, sizeof(*st));
    st->next_seq = 1;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ')) len--;
        if (len > 0 && p[0] != '#') {
            char line[384];
            if (len >= sizeof(line)) return false;
            memcpy(line, p, len);
            line[len] = '\0';
            char *eq = strchr(line, '=');
            if (!eq) return false;
            *eq = '\0';
            const char *k = line;
            const char *v = eq + 1;
            if (strcmp(k, "project") == 0) snprintf(st->project, sizeof(st->project), "%s", v);
            else if (strcmp(k, "repo") == 0) snprintf(st->repo, sizeof(st->repo), "%s", v);
            else if (strcmp(k, "stable") == 0) snprintf(st->stable, sizeof(st->stable), "%s", v);
            else if (strcmp(k, "candidate") == 0) snprintf(st->candidate, sizeof(st->candidate), "%s", v);
            else if (strcmp(k, "previous_stable") == 0) snprintf(st->previous_stable, sizeof(st->previous_stable), "%s", v);
            else if (strcmp(k, "active") == 0) snprintf(st->active, sizeof(st->active), "%s", v);
            else if (strcmp(k, "trial_nonce") == 0) snprintf(st->trial_nonce, sizeof(st->trial_nonce), "%s", v);
            else if (strcmp(k, "last_error") == 0) ohapp_sanitize_single_line(v, st->last_error, sizeof(st->last_error));
            else if (strcmp(k, "next_seq") == 0) st->next_seq = (uint32_t)strtoul(v, NULL, 10);
        }
        p = nl ? nl + 1 : p + strlen(p);
    }
    if (st->next_seq == 0) st->next_seq = 1;
    return st->project[0] != '\0';
}

static inline bool ohapp_format_state_kv(const struct ohapp_state *st, char *out, size_t out_sz) {
    if (!st || !out || out_sz == 0) return false;
    int n = snprintf(out, out_sz,
                     "project=%s\n"
                     "repo=%s\n"
                     "stable=%s\n"
                     "candidate=%s\n"
                     "previous_stable=%s\n"
                     "active=%s\n"
                     "trial_nonce=%s\n"
                     "last_error=%s\n"
                     "next_seq=%u\n",
                     st->project, st->repo, st->stable, st->candidate,
                     st->previous_stable, st->active, st->trial_nonce,
                     st->last_error, st->next_seq);
    return n > 0 && (size_t)n < out_sz;
}

static inline bool ohapp_parse_tx_kv(const char *text, struct ohapp_tx *tx) {
    if (!text || !tx) return false;
    memset(tx, 0, sizeof(*tx));
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ')) len--;
        if (len > 0 && p[0] != '#') {
            char line[384];
            if (len >= sizeof(line)) return false;
            memcpy(line, p, len);
            line[len] = '\0';
            char *eq = strchr(line, '=');
            if (!eq) return false;
            *eq = '\0';
            const char *k = line;
            const char *v = eq + 1;
            if (strcmp(k, "op") == 0) snprintf(tx->op, sizeof(tx->op), "%s", v);
            else if (strcmp(k, "phase") == 0) snprintf(tx->phase, sizeof(tx->phase), "%s", v);
            else if (strcmp(k, "prev_stable") == 0) snprintf(tx->prev_stable, sizeof(tx->prev_stable), "%s", v);
            else if (strcmp(k, "prev_candidate") == 0) snprintf(tx->prev_candidate, sizeof(tx->prev_candidate), "%s", v);
            else if (strcmp(k, "prev_active") == 0) snprintf(tx->prev_active, sizeof(tx->prev_active), "%s", v);
            else if (strcmp(k, "target_release") == 0) snprintf(tx->target_release, sizeof(tx->target_release), "%s", v);
            else if (strcmp(k, "staging_dir") == 0) snprintf(tx->staging_dir, sizeof(tx->staging_dir), "%s", v);
        }
        p = nl ? nl + 1 : p + strlen(p);
    }
    return tx->op[0] != '\0';
}

static inline bool ohapp_format_tx_kv(const struct ohapp_tx *tx, char *out, size_t out_sz) {
    if (!tx || !out || out_sz == 0) return false;
    int n = snprintf(out, out_sz,
                     "op=%s\n"
                     "phase=%s\n"
                     "prev_stable=%s\n"
                     "prev_candidate=%s\n"
                     "prev_active=%s\n"
                     "target_release=%s\n"
                     "staging_dir=%s\n",
                     tx->op, tx->phase, tx->prev_stable, tx->prev_candidate,
                     tx->prev_active, tx->target_release, tx->staging_dir);
    return n > 0 && (size_t)n < out_sz;
}

#endif

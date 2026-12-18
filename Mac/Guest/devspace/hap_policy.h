#ifndef OHHAP_POLICY_H
#define OHHAP_POLICY_H

#include "release_policy.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OHHAP_BUNDLE_MAX 128u
#define OHHAP_VERNAME_MAX 64u
#define OHHAP_ABILITY_MAX 128u
#define OHHAP_ICON_MAX 64u
#define OHHAP_REASON_MAX 320u

// Protected bundles that must never be replaced or uninstalled by local app dev workflows.
// Matches Mac/Packages/OpenHarmonyKit/Sources/OpenHarmonyKit/HAP.swift:26-28 and extends
// protection to the on-device preview and agent studio shells.
static const char *const OHHAP_PROTECTED_BUNDLES[] = {
    "com.sunfmin.desktop",
    "com.sunfmin.ghostty",
    "com.sunfmin.preview",
    "com.sunfmin.agent",
    "com.sunfmin.agent.candidate",
};

#define OHHAP_DESKTOP_CANDIDATE_BUNDLE "com.sunfmin.agent.candidate"

#define OHHAP_PROTECTED_COUNT (sizeof(OHHAP_PROTECTED_BUNDLES) / sizeof(OHHAP_PROTECTED_BUNDLES[0]))

static inline bool ohhap_valid_bundle_name(const char *name) {
    if (!name || !name[0]) return false;
    size_t len = strlen(name);
    if (len == 0 || len > OHHAP_BUNDLE_MAX) return false;
    if (!isalpha((unsigned char)name[0])) return false;
    bool seg_start = false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c == '.') {
            if (seg_start || i + 1 >= len) return false;
            seg_start = true;
            continue;
        }
        if (seg_start) {
            if (!(isalnum(c) || c == '_')) return false;
            seg_start = false;
        } else {
            if (!(isalnum(c) || c == '_')) return false;
        }
    }
    return !seg_start;
}

static inline bool ohhap_is_protected_bundle(const char *bundle) {
    if (!bundle || !bundle[0]) return true;
    for (size_t i = 0; i < OHHAP_PROTECTED_COUNT; ++i) {
        if (strcmp(bundle, OHHAP_PROTECTED_BUNDLES[i]) == 0) return true;
    }
    return false;
}

static inline bool ohhap_json_find_key_in_span(const char *start, const char *end,
                                               const char *key, const char **val_out) {
    if (!start || !end || end <= start || !key || !val_out) return false;
    size_t klen = strlen(key);
    int target_brace = (*start == '[') ? 1 : 1;
    int target_bracket = (*start == '[') ? 1 : 0;
    int brace_depth = 0;
    int bracket_depth = 0;
    const char *p = start;
    while (p < end) {
        if (*p == '{') { brace_depth++; p++; continue; }
        if (*p == '}') { brace_depth--; p++; continue; }
        if (*p == '[') { bracket_depth++; p++; continue; }
        if (*p == ']') { bracket_depth--; p++; continue; }
        if (*p == '"') {
            const char *ks = p + 1;
            const char *ke = ks;
            while (ke < end && *ke != '"') {
                if (*ke == '\\' && ke + 1 < end) ke += 2;
                else ke++;
            }
            if (ke >= end) return false;
            if (brace_depth == target_brace && bracket_depth == target_bracket &&
                (size_t)(ke - ks) == klen && memcmp(ks, key, klen) == 0) {
                const char *q = ke + 1;
                while (q < end && isspace((unsigned char)*q)) q++;
                if (q < end && *q == ':') {
                    q++;
                    while (q < end && isspace((unsigned char)*q)) q++;
                    if (q < end) {
                        *val_out = q;
                        return true;
                    }
                }
            }
            p = ke + 1;
        } else {
            p++;
        }
    }
    return false;
}

static inline bool ohhap_json_object_span(const char *start, const char *end,
                                          const char *key,
                                          const char **obj_start, const char **obj_end) {
    const char *v = NULL;
    if (!ohhap_json_find_key_in_span(start, end, key, &v) || *v != '{') return false;
    int depth = 0;
    bool in_str = false;
    for (const char *p = v; p < end; ++p) {
        if (in_str) {
            if (*p == '\\' && p + 1 < end) { p++; continue; }
            if (*p == '"') in_str = false;
            continue;
        }
        if (*p == '"') { in_str = true; continue; }
        if (*p == '{') depth++;
        else if (*p == '}') {
            depth--;
            if (depth == 0) {
                *obj_start = v;
                *obj_end = p + 1;
                return true;
            }
        }
    }
    return false;
}

static inline bool ohhap_json_array_span(const char *start, const char *end,
                                         const char *key,
                                         const char **arr_start, const char **arr_end) {
    const char *v = NULL;
    if (!ohhap_json_find_key_in_span(start, end, key, &v) || *v != '[') return false;
    int depth = 0;
    bool in_str = false;
    for (const char *p = v; p < end; ++p) {
        if (in_str) {
            if (*p == '\\' && p + 1 < end) { p++; continue; }
            if (*p == '"') in_str = false;
            continue;
        }
        if (*p == '"') { in_str = true; continue; }
        if (*p == '[') depth++;
        else if (*p == ']') {
            depth--;
            if (depth == 0) {
                *arr_start = v;
                *arr_end = p + 1;
                return true;
            }
        }
    }
    return false;
}

static inline bool ohhap_json_string(const char *start, const char *end,
                                     const char *key, char *out, size_t out_sz) {
    const char *v = NULL;
    if (!ohhap_json_find_key_in_span(start, end, key, &v) || *v != '"') return false;
    const char *p = v + 1;
    size_t j = 0;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
            p++;
            char c = *p;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            if (j + 1 < out_sz) out[j++] = c;
            p++;
        } else {
            if (j + 1 < out_sz) out[j++] = *p;
            p++;
        }
    }
    if (p >= end || *p != '"') return false;
    out[j] = '\0';
    return true;
}

static inline bool ohhap_json_uint64(const char *start, const char *end,
                                     const char *key, uint64_t *out) {
    const char *v = NULL;
    if (!ohhap_json_find_key_in_span(start, end, key, &v)) return false;
    if (!isdigit((unsigned char)*v)) return false;
    uint64_t acc = 0;
    const char *p = v;
    while (p < end && isdigit((unsigned char)*p)) {
        acc = acc * 10u + (uint64_t)(*p - '0');
        p++;
    }
    *out = acc;
    return true;
}

static inline bool ohhap_json_bool(const char *start, const char *end,
                                   const char *key, bool *out) {
    const char *v = NULL;
    if (!ohhap_json_find_key_in_span(start, end, key, &v)) return false;
    if ((size_t)(end - v) >= 4 && memcmp(v, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if ((size_t)(end - v) >= 5 && memcmp(v, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

struct ohhap_manifest {
    char bundle[OHHAP_BUNDLE_MAX + 1];
    uint64_t version_code;
    char version_name[OHHAP_VERNAME_MAX];
    char main_ability[OHHAP_ABILITY_MAX];
    bool has_service_extension;
};

static inline bool ohhap_parse_module_json(const char *json, struct ohhap_manifest *out,
                                           char reason[OHHAP_REASON_MAX]) {
    if (reason) reason[0] = '\0';
    if (!json || !out) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "缺少有效的 module.json 清单。");
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char *end = json + strlen(json);
    const char *app_s = NULL, *app_e = NULL;
    const char *mod_s = NULL, *mod_e = NULL;
    if (!ohhap_json_object_span(json, end, "app", &app_s, &app_e) ||
        !ohhap_json_object_span(json, end, "module", &mod_s, &mod_e)) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "请选择包含 module.json 的单个主模块 HAP（entry）。");
        return false;
    }

    char mod_type[32] = {0};
    if (!ohhap_json_string(app_s, app_e, "bundleName", out->bundle, sizeof(out->bundle)) ||
        !ohhap_valid_bundle_name(out->bundle) ||
        !ohhap_json_string(mod_s, mod_e, "type", mod_type, sizeof(mod_type)) ||
        strcmp(mod_type, "entry") != 0) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "请选择包含 module.json 的单个主模块 HAP（entry）。");
        return false;
    }

    if (ohhap_is_protected_bundle(out->bundle)) {
        if (reason) {
            snprintf(reason, OHHAP_REASON_MAX,
                     "受保护包 %s 由系统或虚拟机管理，禁止在常规本地开发流程中替换。", out->bundle);
        }
        return false;
    }

    (void)ohhap_json_uint64(app_s, app_e, "versionCode", &out->version_code);
    if (!ohhap_json_string(app_s, app_e, "versionName", out->version_name, sizeof(out->version_name))) {
        snprintf(out->version_name, sizeof(out->version_name), "0.0.0");
    }
    if (!ohhap_json_string(mod_s, mod_e, "mainElement", out->main_ability, sizeof(out->main_ability))) {
        (void)ohhap_json_string(mod_s, mod_e, "mainAbility", out->main_ability, sizeof(out->main_ability));
    }

    const char *ext_s = NULL, *ext_e = NULL;
    if (ohhap_json_array_span(mod_s, mod_e, "extensionAbilities", &ext_s, &ext_e)) {
        char ext_type[32] = {0};
        if (ohhap_json_string(ext_s, ext_e, "type", ext_type, sizeof(ext_type)) &&
            strcmp(ext_type, "service") == 0) {
            out->has_service_extension = true;
        }
    }
    return true;
}

// Strict validator for the separate authorized Dev Desktop candidate channel.
// ONLY permits the dedicated candidate bundle (com.sunfmin.agent.candidate) and
// hard-rejects stable desktop, Adaptive Home, Ghostty, preview, or any other app.
static inline bool ohhap_parse_desktop_candidate_manifest(const char *json,
                                                          struct ohhap_manifest *out,
                                                          char reason[OHHAP_REASON_MAX]) {
    if (reason) reason[0] = '\0';
    if (!json || !out) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "缺少有效的候选桌面 module.json 清单。");
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char *end = json + strlen(json);
    const char *app_s = NULL, *app_e = NULL;
    const char *mod_s = NULL, *mod_e = NULL;
    if (!ohhap_json_object_span(json, end, "app", &app_s, &app_e) ||
        !ohhap_json_object_span(json, end, "module", &mod_s, &mod_e)) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "候选桌面包缺少合法的 module.json 清单。");
        return false;
    }

    char mod_type[32] = {0};
    if (!ohhap_json_string(app_s, app_e, "bundleName", out->bundle, sizeof(out->bundle)) ||
        !ohhap_valid_bundle_name(out->bundle) ||
        !ohhap_json_string(mod_s, mod_e, "type", mod_type, sizeof(mod_type)) ||
        strcmp(mod_type, "entry") != 0) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "候选桌面必须是主模块 HAP（entry）。");
        return false;
    }

    if (strcmp(out->bundle, OHHAP_DESKTOP_CANDIDATE_BUNDLE) != 0) {
        if (reason) {
            snprintf(reason, OHHAP_REASON_MAX,
                     "候选桌面通道仅允许包名 %s，已拦截对 %s 的替换。",
                     OHHAP_DESKTOP_CANDIDATE_BUNDLE, out->bundle);
        }
        return false;
    }

    (void)ohhap_json_uint64(app_s, app_e, "versionCode", &out->version_code);
    if (!ohhap_json_string(app_s, app_e, "versionName", out->version_name, sizeof(out->version_name))) {
        snprintf(out->version_name, sizeof(out->version_name), "0.0.0");
    }
    if (!ohhap_json_string(mod_s, mod_e, "mainElement", out->main_ability, sizeof(out->main_ability))) {
        (void)ohhap_json_string(mod_s, mod_e, "mainAbility", out->main_ability, sizeof(out->main_ability));
    }
    if (!out->main_ability[0]) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "候选桌面缺少主 Ability 入口。");
        return false;
    }

    const char *ext_s = NULL, *ext_e = NULL;
    if (ohhap_json_array_span(mod_s, mod_e, "extensionAbilities", &ext_s, &ext_e)) {
        char ext_type[32] = {0};
        if (ohhap_json_string(ext_s, ext_e, "type", ext_type, sizeof(ext_type)) &&
            strcmp(ext_type, "service") == 0) {
            out->has_service_extension = true;
        }
    }
    return true;
}

static inline bool ohhap_check_bm_install(const char *output, bool has_service_ext,
                                          char reason[OHHAP_REASON_MAX]) {
    if (reason) reason[0] = '\0';
    if (!output) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "设备包管理服务没有确认安装结果。");
        return false;
    }
    if (strstr(output, "install bundle successfully.") != NULL) {
        return true;
    }
    if (strstr(output, "9568344") != NULL && has_service_ext) {
        if (reason) {
            snprintf(reason, OHHAP_REASON_MAX,
                     "系统拒绝应用配置（9568344）。此包声明了后台服务，请检查镜像是否授予 allowAppUsePrivilegeExtension。");
        }
        return false;
    }
    if (strstr(output, "9568329") != NULL || strstr(output, "signature") != NULL ||
        strstr(output, "verify") != NULL) {
        if (reason) {
            snprintf(reason, OHHAP_REASON_MAX,
                     "系统包管理签名校验未通过，现有已安装版本未被替换：%.*s", 160, output);
        }
        return false;
    }
    char clean[220];
    ohapp_sanitize_single_line(output, clean, sizeof(clean));
    if (!clean[0]) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "设备没有确认安装结果。");
    } else if (reason) {
        snprintf(reason, OHHAP_REASON_MAX, "安装失败 · %s", clean);
    }
    return false;
}

static inline bool ohhap_check_signature_policy(bool require_signed, bool sig_verified,
                                                const char *expected_signer_sha256,
                                                const char *actual_signer_sha256,
                                                char reason[OHHAP_REASON_MAX]) {
    if (reason) reason[0] = '\0';
    if (!require_signed) return true;
    if (!sig_verified || !ohapp_valid_sha256(actual_signer_sha256)) {
        if (reason) {
            snprintf(reason, OHHAP_REASON_MAX,
                     "HAP 未通过签名校验（缺少有效签名块或证书链损坏），拒绝安装并保留现有版本。");
        }
        return false;
    }
    if (expected_signer_sha256 && expected_signer_sha256[0] &&
        strcmp(expected_signer_sha256, "none") != 0) {
        if (!ohapp_valid_sha256(expected_signer_sha256) ||
            strcmp(expected_signer_sha256, actual_signer_sha256) != 0) {
            if (reason) {
                snprintf(reason, OHHAP_REASON_MAX,
                         "签名证书指纹不符（已安装 %.12s...，新包 %.12s...），拒绝替换现有版本。",
                         expected_signer_sha256, actual_signer_sha256);
            }
            return false;
        }
    }
    return true;
}

struct ohhap_device_info {
    char bundle[OHHAP_BUNDLE_MAX + 1];
    bool is_preinstall;
    uint64_t version_code;
    char version_name[OHHAP_VERNAME_MAX];
    uint64_t uid;
    char app_id[192];
    char fingerprint[128];
    char main_ability[OHHAP_ABILITY_MAX];
    char icon_name[OHHAP_ICON_MAX];
    bool has_visible_entry;
};

static inline bool ohhap_extract_media_icon(const char *icon_path, char out[OHHAP_ICON_MAX]) {
    out[0] = '\0';
    if (!icon_path || strncmp(icon_path, "$media:", 7) != 0) return false;
    const char *name = icon_path + 7;
    size_t len = strlen(name);
    if (len == 0 || len >= OHHAP_ICON_MAX) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '_')) return false;
    }
    memcpy(out, name, len + 1);
    return true;
}

static inline bool ohhap_parse_bm_dump(const char *dump_text, const char *expected_bundle,
                                       struct ohhap_device_info *out,
                                       char reason[OHHAP_REASON_MAX]) {
    if (reason) reason[0] = '\0';
    if (!dump_text || !expected_bundle || !out) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "无法核对已安装的应用。");
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char *brace = strchr(dump_text, '{');
    if (!brace) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "无法核对已安装的应用。");
        return false;
    }
    const char *end = brace + strlen(brace);
    const char *app_s = NULL, *app_e = NULL;
    if (!ohhap_json_object_span(brace, end, "applicationInfo", &app_s, &app_e) ||
        !ohhap_json_string(app_s, app_e, "bundleName", out->bundle, sizeof(out->bundle)) ||
        strcmp(out->bundle, expected_bundle) != 0) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "无法核对已安装的应用。");
        return false;
    }
    bool preinstall = false;
    if (!ohhap_json_bool(brace, end, "isPreInstallApp", &preinstall)) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "无法核对已安装应用的预装属性。");
        return false;
    }
    out->is_preinstall = preinstall;
    if (preinstall) {
        if (reason) snprintf(reason, OHHAP_REASON_MAX, "无法替换系统预装应用 %s。", expected_bundle);
        return false;
    }
    (void)ohhap_json_uint64(brace, end, "versionCode", &out->version_code);
    (void)ohhap_json_string(brace, end, "versionName", out->version_name, sizeof(out->version_name));
    (void)ohhap_json_uint64(app_s, app_e, "uid", &out->uid);
    (void)ohhap_json_string(brace, end, "appId", out->app_id, sizeof(out->app_id));
    (void)ohhap_json_string(app_s, app_e, "fingerprint", out->fingerprint, sizeof(out->fingerprint));
    const char *sig_s = NULL, *sig_e = NULL;
    if (ohhap_json_object_span(brace, end, "signatureInfo", &sig_s, &sig_e)) {
        if (!out->fingerprint[0]) {
            (void)ohhap_json_string(sig_s, sig_e, "fingerprint", out->fingerprint, sizeof(out->fingerprint));
        }
        if (!out->app_id[0]) {
            (void)ohhap_json_string(sig_s, sig_e, "appId", out->app_id, sizeof(out->app_id));
        }
    }

    const char *mods_s = NULL, *mods_e = NULL;
    if (ohhap_json_array_span(brace, end, "hapModuleInfos", &mods_s, &mods_e)) {
        char main_ab[OHHAP_ABILITY_MAX] = {0};
        if (ohhap_json_string(mods_s, mods_e, "mainAbility", main_ab, sizeof(main_ab)) && main_ab[0]) {
            bool visible = false, enabled = false;
            const char *ab_s = NULL, *ab_e = NULL;
            if (ohhap_json_array_span(mods_s, mods_e, "abilityInfos", &ab_s, &ab_e)) {
                (void)ohhap_json_bool(ab_s, ab_e, "visible", &visible);
                (void)ohhap_json_bool(ab_s, ab_e, "enabled", &enabled);
                if (visible && enabled) {
                    out->has_visible_entry = true;
                    snprintf(out->main_ability, sizeof(out->main_ability), "%s", main_ab);
                    char icon_path[128] = {0};
                    if (!ohhap_json_string(ab_s, ab_e, "iconPath", icon_path, sizeof(icon_path)) || !icon_path[0]) {
                        (void)ohhap_json_string(app_s, app_e, "iconPath", icon_path, sizeof(icon_path));
                    }
                    (void)ohhap_extract_media_icon(icon_path, out->icon_name);
                }
            }
        }
    }
    return true;
}

static inline bool ohhap_format_tile_filename(const char *bundle, char out[OHHAP_BUNDLE_MAX + 8]) {
    if (!ohhap_valid_bundle_name(bundle) || ohhap_is_protected_bundle(bundle) || !out) return false;
    int n = snprintf(out, OHHAP_BUNDLE_MAX + 8, "%s.tile", bundle);
    return n > 0 && (size_t)n < OHHAP_BUNDLE_MAX + 8;
}

#endif

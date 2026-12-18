#include "../../Guest/devspace/hap_policy.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_bundle_validation_and_protection(void) {
    assert(ohhap_valid_bundle_name("com.sunfmin.ohoslab"));
    assert(ohhap_valid_bundle_name("org.example.app_1"));
    assert(!ohhap_valid_bundle_name(""));
    assert(!ohhap_valid_bundle_name("123.bad"));
    assert(!ohhap_valid_bundle_name("com..bad"));
    assert(!ohhap_valid_bundle_name("com.bad."));
    assert(!ohhap_valid_bundle_name("com.bad-dash"));
    assert(!ohhap_valid_bundle_name("com.bad/path"));

    assert(ohhap_is_protected_bundle("com.sunfmin.desktop"));
    assert(ohhap_is_protected_bundle("com.sunfmin.ghostty"));
    assert(ohhap_is_protected_bundle("com.sunfmin.preview"));
    assert(ohhap_is_protected_bundle("com.sunfmin.agent"));
    assert(ohhap_is_protected_bundle("com.sunfmin.agent.candidate"));
    assert(!ohhap_is_protected_bundle("com.sunfmin.ohoslab"));
}

static void test_manifest_validation(void) {
    struct ohhap_manifest m;
    char reason[OHHAP_REASON_MAX];

    const char *good =
        "{"
        "  \"app\": {\"bundleName\": \"com.sunfmin.ohoslab\", \"versionCode\": 1000001, \"versionName\": \"1.0.1\"},"
        "  \"module\": {\"name\": \"entry\", \"type\": \"entry\", \"mainElement\": \"EntryAbility\"}"
        "}";
    assert(ohhap_parse_module_json(good, &m, reason));
    assert(strcmp(m.bundle, "com.sunfmin.ohoslab") == 0);
    assert(m.version_code == 1000001);
    assert(strcmp(m.version_name, "1.0.1") == 0);
    assert(strcmp(m.main_ability, "EntryAbility") == 0);
    assert(!m.has_service_extension);

    const char *protected_desktop =
        "{\"app\":{\"bundleName\":\"com.sunfmin.desktop\",\"versionCode\":2},\"module\":{\"type\":\"entry\"}}";
    assert(!ohhap_parse_module_json(protected_desktop, &m, reason));
    assert(strstr(reason, "com.sunfmin.desktop") != NULL);

    const char *protected_ghostty =
        "{\"app\":{\"bundleName\":\"com.sunfmin.ghostty\",\"versionCode\":2},\"module\":{\"type\":\"entry\"}}";
    assert(!ohhap_parse_module_json(protected_ghostty, &m, reason));
    assert(strstr(reason, "com.sunfmin.ghostty") != NULL);

    const char *non_entry =
        "{\"app\":{\"bundleName\":\"com.sunfmin.ohoslab\"},\"module\":{\"type\":\"feature\"}}";
    assert(!ohhap_parse_module_json(non_entry, &m, reason));

    const char *corrupt = "{not valid json";
    assert(!ohhap_parse_module_json(corrupt, &m, reason));

    const char *with_service =
        "{\"app\":{\"bundleName\":\"com.test.svc\"},\"module\":{\"type\":\"entry\",\"extensionAbilities\":[{\"type\":\"service\"}]}}";
    assert(ohhap_parse_module_json(with_service, &m, reason));
    assert(m.has_service_extension);

    // Ordinary HAP workflow must also reject candidate desktop bundle.
    const char *ordinary_cand =
        "{\"app\":{\"bundleName\":\"com.sunfmin.agent.candidate\",\"versionCode\":2000001},\"module\":{\"type\":\"entry\",\"mainElement\":\"EntryAbility\"}}";
    assert(!ohhap_parse_module_json(ordinary_cand, &m, reason));

    // Separate desktop candidate validator ONLY permits com.sunfmin.agent.candidate.
    assert(ohhap_parse_desktop_candidate_manifest(ordinary_cand, &m, reason));
    assert(strcmp(m.bundle, "com.sunfmin.agent.candidate") == 0);
    assert(!ohhap_parse_desktop_candidate_manifest(protected_desktop, &m, reason));
    assert(!ohhap_parse_desktop_candidate_manifest(protected_ghostty, &m, reason));
    const char *stable_agent =
        "{\"app\":{\"bundleName\":\"com.sunfmin.agent\",\"versionCode\":1},\"module\":{\"type\":\"entry\",\"mainElement\":\"EntryAbility\"}}";
    assert(!ohhap_parse_desktop_candidate_manifest(stable_agent, &m, reason));
}

static void test_signature_and_bm_policies(void) {
    char reason[OHHAP_REASON_MAX];
    const char *fp1 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const char *fp2 = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

    // Unsigned or invalid signature must be rejected.
    assert(!ohhap_check_signature_policy(true, false, "none", fp1, reason));
    assert(reason[0] != '\0');
    assert(!ohhap_check_signature_policy(true, true, "none", "badsha", reason));

    // Fresh signed install and same-signer update must pass.
    assert(ohhap_check_signature_policy(true, true, "none", fp1, reason));
    assert(ohhap_check_signature_policy(true, true, fp1, fp1, reason));

    // Mismatched signer must be rejected without replacing existing app.
    assert(!ohhap_check_signature_policy(true, true, fp1, fp2, reason));
    assert(strstr(reason, "0123456789ab") != NULL);

    // bm install checks
    assert(ohhap_check_bm_install("install bundle successfully.\n", false, reason));
    assert(!ohhap_check_bm_install("error: failed to install bundle. code:9568344", true, reason));
    assert(strstr(reason, "9568344") != NULL);
    assert(!ohhap_check_bm_install("error: verify signature failed", false, reason));
    assert(strstr(reason, "签名校验") != NULL);
    assert(!ohhap_check_bm_install("", false, reason));
}

static void test_bm_dump_and_tile_policy(void) {
    struct ohhap_device_info info;
    char reason[OHHAP_REASON_MAX];

    const char *dump_ok =
        "com.sunfmin.ohoslab:\n"
        "{\n"
        "  \"appId\": \"com.sunfmin.ohoslab_ABCDEF\",\n"
        "  \"isPreInstallApp\": false,\n"
        "  \"versionCode\": 1000002,\n"
        "  \"versionName\": \"1.0.2\",\n"
        "  \"applicationInfo\": {\n"
        "    \"appQuickFix\": {\"bundleName\": \"\", \"versionCode\": 0},\n"
        "    \"bundleName\": \"com.sunfmin.ohoslab\",\n"
        "    \"uid\": 20010055,\n"
        "    \"fingerprint\": \"AABBCCDD\",\n"
        "    \"iconPath\": \"$media:app_icon\"\n"
        "  },\n"
        "  \"hapModuleInfos\": [{\n"
        "    \"moduleType\": 1,\n"
        "    \"mainAbility\": \"EntryAbility\",\n"
        "    \"abilityInfos\": [{\n"
        "      \"name\": \"EntryAbility\",\n"
        "      \"visible\": true,\n"
        "      \"enabled\": true,\n"
        "      \"iconPath\": \"$media:app_icon\"\n"
        "    }]\n"
        "  }]\n"
        "}\n";
    assert(ohhap_parse_bm_dump(dump_ok, "com.sunfmin.ohoslab", &info, reason));
    assert(!info.is_preinstall);
    assert(info.version_code == 1000002);
    assert(strcmp(info.version_name, "1.0.2") == 0);
    assert(info.uid == 20010055);
    assert(strcmp(info.app_id, "com.sunfmin.ohoslab_ABCDEF") == 0);
    assert(strcmp(info.fingerprint, "AABBCCDD") == 0);
    assert(info.has_visible_entry);
    assert(strcmp(info.main_ability, "EntryAbility") == 0);
    assert(strcmp(info.icon_name, "app_icon") == 0);

    // Preinstalled app must be rejected.
    const char *dump_preinstall =
        "{\"isPreInstallApp\": true, \"applicationInfo\": {\"bundleName\": \"com.ohos.settings\"}}";
    assert(!ohhap_parse_bm_dump(dump_preinstall, "com.ohos.settings", &info, reason));
    assert(strstr(reason, "预装") != NULL);

    // Mismatched bundle name in dump must be rejected.
    assert(!ohhap_parse_bm_dump(dump_ok, "com.other.app", &info, reason));

    // Single tile filename policy.
    char tile[OHHAP_BUNDLE_MAX + 8];
    assert(ohhap_format_tile_filename("com.sunfmin.ohoslab", tile));
    assert(strcmp(tile, "com.sunfmin.ohoslab.tile") == 0);
    assert(!ohhap_format_tile_filename("com.sunfmin.desktop", tile));
    assert(!ohhap_format_tile_filename("com.sunfmin.ghostty", tile));
    assert(!ohhap_format_tile_filename("../escape", tile));
}

static void test_interrupted_install_recovery_policy(void) {
    struct ohapp_state st;
    ohapp_state_init(&st, "native-arkui", "/workspace/native-arkui");
    assert(ohapp_apply_build_success(&st, "rel-0001-aaaaaaaaaaaa", false, ""));
    assert(strcmp(st.stable, "rel-0001-aaaaaaaaaaaa") == 0);

    struct ohapp_tx tx;
    memset(&tx, 0, sizeof(tx));
    snprintf(tx.op, sizeof(tx.op), "try");
    snprintf(tx.phase, sizeof(tx.phase), "installing");
    snprintf(tx.prev_stable, sizeof(tx.prev_stable), "rel-0001-aaaaaaaaaaaa");
    snprintf(tx.target_release, sizeof(tx.target_release), "rel-0002-bbbbbbbbbbbb");

    char reason[128];
    assert(ohapp_reconcile_recovery(&st, &tx, true, false, true, reason));
    assert(strcmp(st.active, "stable") == 0);
    assert(strcmp(st.stable, "rel-0001-aaaaaaaaaaaa") == 0);
    assert(st.candidate[0] == '\0');
}

int main(void) {
    test_bundle_validation_and_protection();
    test_manifest_validation();
    test_signature_and_bm_policies();
    test_bm_dump_and_tile_policy();
    test_interrupted_install_recovery_policy();
    printf("hap_policy_test passed\n");
    return 0;
}

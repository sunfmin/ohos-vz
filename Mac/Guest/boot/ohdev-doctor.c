// Reusable OpenHarmony on-device dependency self-check (`ohdev-doctor`).
// Works on both simulator (VZ/QEMU) and physical ARM64 OpenHarmony hardware,
// explicitly separating simulator vs hardware results and auditing host control channels.
#include "doctor_checks.h"

static void print_json(const struct ohdev_doctor_report *r) {
    printf("{\n");
    printf("  \"ok\": %s,\n", r->ok ? "true" : "false");
    printf("  \"platform\": {\n");
    printf("    \"arch\": \"%s\",\n", r->arch);
    printf("    \"kernel\": \"%s\",\n", r->kernel_release);
    printf("    \"hardware\": \"%s\",\n", r->hardware);
    printf("    \"environment\": \"%s\"\n", r->environment);
    printf("  },\n");
    printf("  \"boot\": {\n");
    printf("    \"vendor_init_cfg\": %s,\n", r->vendor_init_cfg_ok ? "true" : "false");
    printf("    \"vendor_boot_bin\": %s,\n", r->vendor_boot_bin_ok ? "true" : "false");
    printf("    \"bootd_installed\": %s,\n", r->bootd_installed ? "true" : "false");
    printf("    \"boot_state_present\": %s,\n", r->boot_state_present ? "true" : "false");
    printf("    \"autonomous_mode\": %s\n", r->autonomous_mode ? "true" : "false");
    printf("  },\n");
    printf("  \"workspace\": {\n");
    printf("    \"ohdev_enter\": %s,\n", r->dev_enter_ok ? "true" : "false");
    printf("    \"zig\": %s,\n", r->zig_ok ? "true" : "false");
    printf("    \"git\": %s,\n", r->git_ok ? "true" : "false");
    printf("    \"ohapp\": %s,\n", r->ohapp_ok ? "true" : "false");
    printf("    \"sources\": %s,\n", r->sources_ok ? "true" : "false");
    printf("    \"project_count\": %d,\n", r->project_count);
    printf("    \"bad_project_perms\": %d,\n", r->bad_project_perms);
    printf("    \"offline_dev_ready\": %s\n", r->offline_dev_ready ? "true" : "false");
    printf("  },\n");
    printf("  \"services\": {\n");
    printf("    \"agentd_bin\": %s,\n", r->agentd_bin_ok ? "true" : "false");
    printf("    \"agent_ctrl_sock\": %s,\n", r->agent_ctrl_sock_ok ? "true" : "false");
    printf("    \"agent_app_sock\": %s,\n", r->agent_app_sock_ok ? "true" : "false");
    printf("    \"preview_agent_sock\": %s,\n", r->preview_agent_sock_ok ? "true" : "false");
    printf("    \"preview_rfb_sock\": %s,\n", r->preview_rfb_sock_ok ? "true" : "false");
    printf("    \"ghostty_rfb_sock\": %s\n", r->ghostty_rfb_sock_ok ? "true" : "false");
    printf("  },\n");
    printf("  \"bsp_io\": {\n");
    printf("    \"dri_card0\": %s,\n", r->dri_card_ok ? "true" : "false");
    printf("    \"uinput\": %s,\n", r->uinput_ok ? "true" : "false");
    printf("    \"evdev_count\": %d,\n", r->evdev_count);
    printf("    \"physical_input_found\": %s,\n", r->physical_input_found ? "true" : "false");
    printf("    \"ohvz_uinput_found\": %s\n", r->ohvz_uinput_found ? "true" : "false");
    printf("  },\n");
    printf("  \"host_channels\": {\n");
    printf("    \"hdcd_running\": %s,\n", r->hdcd_running ? "true" : "false");
    printf("    \"ohvz_desktop_running\": %s,\n", r->ohvz_desktop_running ? "true" : "false");
    printf("    \"ohvz_input_fifo\": %s,\n", r->ohvz_input_fifo_present ? "true" : "false");
    printf("    \"ohvz_keys_fifo\": %s,\n", r->ohvz_keys_fifo_present ? "true" : "false");
    printf("    \"revtun_running\": %s,\n", r->revtun_running ? "true" : "false");
    printf("    \"host_proxy_present\": %s,\n", r->host_proxy_present ? "true" : "false");
    printf("    \"hvc1_bridge_running\": %s,\n", r->hvc1_bridge_running ? "true" : "false");
    printf("    \"autonomous_clean\": %s\n", r->autonomous_clean ? "true" : "false");
    printf("  },\n");
    printf("  \"network\": {\n");
    printf("    \"online\": %s,\n", r->network_online ? "true" : "false");
    printf("    \"mode\": \"%s\",\n", r->network_mode);
    printf("    \"interface\": \"%s\",\n", r->network_iface);
    printf("    \"gateway\": \"%s\",\n", r->network_gateway);
    printf("    \"dns_configured\": %s,\n", r->dns_configured ? "true" : "false");
    printf("    \"ca_bundle\": %s\n", r->ca_bundle_ok ? "true" : "false");
    printf("  }\n");
    printf("}\n");
}

static void print_text(const struct ohdev_doctor_report *r) {
    printf("ohdev-doctor (%s / %s / hardware=%s / kernel=%s)\n",
           r->environment, r->arch, r->hardware, r->kernel_release);
    printf("  [boot]      init_cfg=%s vendor_boot=%s bootd=%s autonomous=%s\n",
           r->vendor_init_cfg_ok ? "ok" : "MISSING",
           r->vendor_boot_bin_ok ? "ok" : "MISSING",
           r->bootd_installed ? "ok" : "MISSING",
           r->autonomous_mode ? "on" : "off");
    printf("  [workspace] enter=%s zig=%s git=%s ohapp=%s projects=%d (bad_perms=%d) offline_ready=%s\n",
           r->dev_enter_ok ? "ok" : "MISSING",
           r->zig_ok ? "ok" : "MISSING",
           r->git_ok ? "ok" : "MISSING",
           r->ohapp_ok ? "ok" : "MISSING",
           r->project_count, r->bad_project_perms,
           r->offline_dev_ready ? "yes" : "no");
    printf("  [services]  agent_ctrl=%s agent_app=%s preview_agent=%s preview_rfb=%s ghostty_rfb=%s\n",
           r->agent_ctrl_sock_ok ? "ok" : "down",
           r->agent_app_sock_ok ? "ok" : "down",
           r->preview_agent_sock_ok ? "ok" : "down",
           r->preview_rfb_sock_ok ? "ok" : "down",
           r->ghostty_rfb_sock_ok ? "ok" : "down");
    printf("  [bsp_io]    dri=%s evdev=%d physical_input=%s uinput=%s\n",
           r->dri_card_ok ? "ok" : "missing",
           r->evdev_count,
           r->physical_input_found ? "yes" : "no",
           r->uinput_ok ? "ok" : "missing");
    printf("  [host_ch]   clean=%s (hdcd=%d ohvz_desktop=%d revtun=%d proxy=%d hvc1_bridge=%d)\n",
           r->autonomous_clean ? "yes" : "NO",
           r->hdcd_running ? 1 : 0,
           r->ohvz_desktop_running ? 1 : 0,
           r->revtun_running ? 1 : 0,
           r->host_proxy_present ? 1 : 0,
           r->hvc1_bridge_running ? 1 : 0);
    printf("  [network]   online=%s mode=%s iface=%s gw=%s dns=%s ca=%s\n",
           r->network_online ? "yes" : "no",
           r->network_mode,
           r->network_iface[0] ? r->network_iface : "-",
           r->network_gateway[0] ? r->network_gateway : "-",
           r->dns_configured ? "ok" : "missing",
           r->ca_bundle_ok ? "ok" : "missing");
    printf("  [result]    %s\n", r->ok ? "PASS" : "FAIL");
}

int main(int argc, char **argv) {
    bool json_out = false;
    bool require_autonomous = false;
    bool allow_offline = false;
    const char *root = "/";

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0) {
            json_out = true;
        } else if (strcmp(argv[i], "--require-autonomous") == 0) {
            require_autonomous = true;
        } else if (strcmp(argv[i], "--allow-offline") == 0) {
            allow_offline = true;
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            root = argv[++i];
        } else {
            fprintf(stderr,
                    "Usage: ohdev-doctor [--json] [--require-autonomous] [--allow-offline] [--root DIR]\n");
            return 2;
        }
    }

    struct ohdev_doctor_report rep;
    ohdev_doc_collect(root, require_autonomous, allow_offline, &rep);
    if (json_out) {
        print_json(&rep);
    } else {
        print_text(&rep);
    }
    return rep.ok ? 0 : 1;
}

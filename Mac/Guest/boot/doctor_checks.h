#ifndef OHDEV_DOCTOR_CHECKS_H
#define OHDEV_DOCTOR_CHECKS_H

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

struct ohdev_route_info {
    bool online;
    char iface[64];
    char gateway[32];
};

struct ohdev_doctor_report {
    // Platform & BSP separation (simulator vs physical hardware)
    char arch[64];
    char kernel_release[128];
    char hardware[64];
    char environment[32];  // "simulator" | "hardware"

    // Boot & lifecycle
    bool vendor_init_cfg_ok;
    bool vendor_boot_bin_ok;
    bool bootd_installed;
    bool boot_state_present;
    bool autonomous_mode;

    // Isolation & dev workspace
    bool dev_null_ok;
    bool dev_urandom_ok;
    bool dev_ptmx_ok;
    bool dev_enter_ok;
    bool zig_ok;
    bool git_ok;
    bool ohapp_ok;
    bool sources_ok;
    bool projects_ok;
    int project_count;
    int bad_project_perms;

    // Services & sockets
    bool agentd_bin_ok;
    bool agent_ctrl_sock_ok;
    bool agent_app_sock_ok;
    bool preview_agent_sock_ok;
    bool preview_rfb_sock_ok;
    bool ghostty_rfb_sock_ok;

    // BSP I/O boundary
    bool dri_card_ok;
    bool uinput_ok;
    int evdev_count;
    bool physical_input_found;
    bool ohvz_uinput_found;

    // Host control channel audit (autonomous independence)
    bool hdcd_running;
    bool ohvz_desktop_running;
    bool ohvz_input_fifo_present;
    bool ohvz_keys_fifo_present;
    bool revtun_running;
    bool host_proxy_present;
    bool hvc1_bridge_running;
    bool autonomous_clean;

    // Native networking & offline readiness
    bool network_online;
    char network_mode[16];  // "direct" | "proxy" | "offline"
    char network_iface[64];
    char network_gateway[32];
    bool dns_configured;
    bool ca_bundle_ok;
    bool offline_dev_ready;

    // Overall summary
    bool ok;
};

static inline void ohdev_doc_join(char *out, size_t out_sz, const char *root, const char *rel) {
    if (!root || strcmp(root, "/") == 0 || root[0] == '\0') {
        snprintf(out, out_sz, "%s", rel);
    } else {
        size_t rlen = strlen(root);
        while (rlen > 1 && root[rlen - 1] == '/') rlen--;
        snprintf(out, out_sz, "%.*s%s", (int)rlen, root, rel);
    }
}

static inline bool ohdev_doc_read_file(const char *path, char *buf, size_t buf_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(buf, 1, buf_sz - 1, f);
    fclose(f);
    buf[n] = '\0';
    return true;
}

static inline bool ohdev_doc_path_exists(const char *root, const char *rel) {
    char p[PATH_MAX];
    ohdev_doc_join(p, sizeof(p), root, rel);
    struct stat st;
    return lstat(p, &st) == 0;
}

static inline bool ohdev_doc_is_exec(const char *root, const char *rel) {
    char p[PATH_MAX];
    ohdev_doc_join(p, sizeof(p), root, rel);
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
}

static inline bool ohdev_doc_is_socket(const char *root, const char *rel) {
    char p[PATH_MAX];
    ohdev_doc_join(p, sizeof(p), root, rel);
    struct stat st;
    return stat(p, &st) == 0 && S_ISSOCK(st.st_mode);
}

static inline bool ohdev_doc_is_dir(const char *root, const char *rel) {
    char p[PATH_MAX];
    ohdev_doc_join(p, sizeof(p), root, rel);
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static inline bool ohdev_doc_parse_hex_ipv4_le(const char *hex, char *out, size_t out_sz) {
    if (!hex || strlen(hex) != 8) return false;
    for (int i = 0; i < 8; ++i) {
        if (!isxdigit((unsigned char)hex[i])) return false;
    }
    unsigned long val = strtoul(hex, NULL, 16);
    if (val == 0) return false;
    unsigned int b1 = (unsigned int)(val & 0xFF);
    unsigned int b2 = (unsigned int)((val >> 8) & 0xFF);
    unsigned int b3 = (unsigned int)((val >> 16) & 0xFF);
    unsigned int b4 = (unsigned int)((val >> 24) & 0xFF);
    snprintf(out, out_sz, "%u.%u.%u.%u", b1, b2, b3, b4);
    return true;
}

// Parse Linux /proc/net/route text to find active non-loopback default gateway.
static inline struct ohdev_route_info ohdev_doc_parse_route_table(const char *route_text,
                                                                  const char *root) {
    struct ohdev_route_info info;
    memset(&info, 0, sizeof(info));
    if (!route_text) return info;

    const char *p = route_text;
    bool first = true;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? (nl + 1) : (p + len);

        if (first) {
            first = false;
            continue;
        }
        char iface[64] = "", dest[32] = "", gw[32] = "", flags_s[32] = "";
        if (sscanf(line, "%63s %31s %31s %31s", iface, dest, gw, flags_s) != 4) continue;
        if (strcmp(iface, "lo") == 0) continue;
        if (strcmp(dest, "00000000") != 0) continue;
        unsigned long flags = strtoul(flags_s, NULL, 16);
        if ((flags & 0x1UL) == 0) continue;  // RTF_UP

        // If sysfs operstate exists, skip explicitly down links.
        if (root) {
            char op_rel[160], op_path[PATH_MAX], op_buf[32];
            snprintf(op_rel, sizeof(op_rel), "/sys/class/net/%s/operstate", iface);
            ohdev_doc_join(op_path, sizeof(op_path), root, op_rel);
            if (ohdev_doc_read_file(op_path, op_buf, sizeof(op_buf))) {
                if (strncmp(op_buf, "down", 4) == 0) continue;
            }
        }

        char gw_ip[32] = "";
        if (ohdev_doc_parse_hex_ipv4_le(gw, gw_ip, sizeof(gw_ip))) {
            info.online = true;
            snprintf(info.iface, sizeof(info.iface), "%s", iface);
            snprintf(info.gateway, sizeof(info.gateway), "%s", gw_ip);
            return info;
        }
    }
    return info;
}

static inline bool ohdev_doc_resolv_has_nameserver(const char *text) {
    if (!text) return false;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[256];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? (nl + 1) : (p + len);

        char key[32] = "", val[64] = "";
        if (sscanf(line, "%31s %63s", key, val) == 2 && strcmp(key, "nameserver") == 0) {
            if (isdigit((unsigned char)val[0]) || strchr(val, ':') != NULL) return true;
        }
    }
    return false;
}

static inline void ohdev_doc_parse_hardware(const char *cmdline, char *out, size_t out_sz) {
    snprintf(out, out_sz, "%s", "unknown");
    if (!cmdline) return;
    const char *key = "ohos.boot.hardware=";
    const char *pos = strstr(cmdline, key);
    if (!pos) return;
    pos += strlen(key);
    size_t i = 0;
    while (pos[i] && !isspace((unsigned char)pos[i]) && i + 1 < out_sz) {
        out[i] = pos[i];
        i++;
    }
    if (i > 0) out[i] = '\0';
}

static inline void ohdev_doc_scan_proc_comms(const char *root, struct ohdev_doctor_report *rep) {
    char proc_path[PATH_MAX];
    ohdev_doc_join(proc_path, sizeof(proc_path), root, "/proc");
    DIR *d = opendir(proc_path);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0])) continue;
        char comm_rel[128], comm_path[PATH_MAX], comm[128];
        snprintf(comm_rel, sizeof(comm_rel), "/proc/%s/comm", ent->d_name);
        ohdev_doc_join(comm_path, sizeof(comm_path), root, comm_rel);
        if (!ohdev_doc_read_file(comm_path, comm, sizeof(comm))) continue;
        size_t n = strlen(comm);
        while (n > 0 && (comm[n - 1] == '\n' || comm[n - 1] == '\r')) comm[--n] = '\0';
        if (strcmp(comm, "hdcd") == 0) rep->hdcd_running = true;
        else if (strcmp(comm, "ohvz-desktop") == 0) rep->ohvz_desktop_running = true;
        else if (strcmp(comm, "revtun") == 0) rep->revtun_running = true;
        else if (strcmp(comm, "bridge") == 0) rep->hvc1_bridge_running = true;
    }
    closedir(d);
}

static inline void ohdev_doc_scan_inputs(const char *root, struct ohdev_doctor_report *rep) {
    char dev_in[PATH_MAX];
    ohdev_doc_join(dev_in, sizeof(dev_in), root, "/dev/input");
    DIR *d = opendir(dev_in);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "event", 5) == 0 && isdigit((unsigned char)ent->d_name[5])) {
                rep->evdev_count++;
            }
        }
        closedir(d);
    }
    char devs_path[PATH_MAX];
    ohdev_doc_join(devs_path, sizeof(devs_path), root, "/proc/bus/input/devices");
    char buf[8192];
    if (ohdev_doc_read_file(devs_path, buf, sizeof(buf))) {
        if (strstr(buf, "OHVZ Touchscreen") != NULL) {
            rep->ohvz_uinput_found = true;
        }
        const char *p = buf;
        while ((p = strstr(p, "N: Name=\"")) != NULL) {
            p += 9;
            const char *end = strchr(p, '"');
            if (!end) break;
            size_t len = (size_t)(end - p);
            if (len > 0 &&
                !(len == 9 && strncmp(p, "gpio-keys", 9) == 0) &&
                !(len == 16 && strncmp(p, "OHVZ Touchscreen", 16) == 0)) {
                rep->physical_input_found = true;
            }
            p = end + 1;
        }
    }
}

static inline void ohdev_doc_scan_projects(const char *root, struct ohdev_doctor_report *rep) {
    char pdir[PATH_MAX];
    ohdev_doc_join(pdir, sizeof(pdir), root, "/data/dev/projects");
    DIR *d = opendir(pdir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        char meta_path[PATH_MAX], ws_path[PATH_MAX];
        snprintf(meta_path, sizeof(meta_path), "%s/%s/meta", pdir, ent->d_name);
        snprintf(ws_path, sizeof(ws_path), "%s/%s/workspace", pdir, ent->d_name);
        struct stat mst, wst;
        if (stat(meta_path, &mst) != 0 || !S_ISREG(mst.st_mode)) continue;
        rep->project_count++;
        if (stat(ws_path, &wst) != 0 || !S_ISDIR(wst.st_mode) || ((wst.st_mode & 07777) != 0700)) {
            rep->bad_project_perms++;
        }
    }
    closedir(d);
    rep->projects_ok = (rep->project_count > 0 && rep->bad_project_perms == 0);
}

static inline void ohdev_doc_collect(const char *root, bool require_autonomous,
                                     bool allow_offline, struct ohdev_doctor_report *rep) {
    memset(rep, 0, sizeof(*rep));
    if (!root || !root[0]) root = "/";

    struct utsname u;
    if (uname(&u) == 0) {
        snprintf(rep->arch, sizeof(rep->arch), "%s", u.machine);
        snprintf(rep->kernel_release, sizeof(rep->kernel_release), "%s", u.release);
    } else {
        snprintf(rep->arch, sizeof(rep->arch), "unknown");
        snprintf(rep->kernel_release, sizeof(rep->kernel_release), "unknown");
    }

    char cmdline_path[PATH_MAX], cmdline[2048] = "";
    ohdev_doc_join(cmdline_path, sizeof(cmdline_path), root, "/proc/cmdline");
    ohdev_doc_read_file(cmdline_path, cmdline, sizeof(cmdline));
    ohdev_doc_parse_hardware(cmdline, rep->hardware, sizeof(rep->hardware));

    bool has_virtio = ohdev_doc_is_dir(root, "/sys/bus/virtio/drivers");
    if (strcmp(rep->hardware, "emulator") == 0 || has_virtio) {
        snprintf(rep->environment, sizeof(rep->environment), "simulator");
    } else {
        snprintf(rep->environment, sizeof(rep->environment), "hardware");
    }

    // Boot & lifecycle
    rep->vendor_init_cfg_ok = ohdev_doc_path_exists(root, "/vendor/etc/init/ohdev_boot.cfg");
    rep->vendor_boot_bin_ok = ohdev_doc_is_exec(root, "/vendor/bin/ohdev-boot");
    rep->bootd_installed = ohdev_doc_is_exec(root, "/data/dev/runtime/bin/ohdev-bootd");
    rep->boot_state_present = ohdev_doc_path_exists(root, "/data/dev/agent/boot-state.json");
    rep->autonomous_mode = ohdev_doc_path_exists(root, "/data/dev/runtime/autonomous.mode");

    // Isolation & dev runtime
    rep->dev_null_ok = ohdev_doc_path_exists(root, "/dev/null");
    rep->dev_urandom_ok = ohdev_doc_path_exists(root, "/dev/urandom");
    rep->dev_ptmx_ok = ohdev_doc_path_exists(root, "/dev/ptmx");
    rep->dev_enter_ok = ohdev_doc_is_exec(root, "/data/dev/runtime/bin/ohdev-enter");
    rep->zig_ok = ohdev_doc_is_exec(root, "/data/dev/runtime/zig/zig");
    rep->git_ok = ohdev_doc_is_exec(root, "/data/dev/runtime/tools/usr/bin/git");
    rep->ohapp_ok = ohdev_doc_is_exec(root, "/data/dev/runtime/bin/ohapp");
    rep->sources_ok = ohdev_doc_is_dir(root, "/data/dev/sources/focus-timer.git");
    ohdev_doc_scan_projects(root, rep);

    // Services & sockets
    rep->agentd_bin_ok = ohdev_doc_is_exec(root, "/data/dev/runtime/agent/bin/ohagentd");
    rep->agent_ctrl_sock_ok = ohdev_doc_is_socket(root, "/data/dev/agent/control.sock");
    rep->agent_app_sock_ok = ohdev_doc_is_socket(
        root, "/data/app/el2/100/base/com.sunfmin.agent/haps/entry/files/agent.sock");
    rep->preview_agent_sock_ok = ohdev_doc_is_socket(
        root, "/data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/agent.sock");
    rep->preview_rfb_sock_ok = ohdev_doc_is_socket(
        root, "/data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/rfb.sock");
    rep->ghostty_rfb_sock_ok = ohdev_doc_is_socket(
        root, "/data/app/el2/100/base/com.sunfmin.ghostty/haps/entry/files/rfb.sock");

    // BSP I/O boundary
    rep->dri_card_ok = ohdev_doc_path_exists(root, "/dev/dri/card0");
    rep->uinput_ok = ohdev_doc_path_exists(root, "/dev/uinput");
    ohdev_doc_scan_inputs(root, rep);

    // Host control channels
    ohdev_doc_scan_proc_comms(root, rep);
    rep->ohvz_input_fifo_present = ohdev_doc_path_exists(root, "/dev/ohvz-input");
    rep->ohvz_keys_fifo_present = ohdev_doc_path_exists(root, "/dev/ohvz-monitor/keys");
    rep->host_proxy_present = ohdev_doc_path_exists(root, "/data/dev/auth/codex/proxy");
    rep->autonomous_clean = !rep->hdcd_running &&
                            !rep->ohvz_desktop_running &&
                            !rep->ohvz_input_fifo_present &&
                            !rep->ohvz_keys_fifo_present &&
                            !rep->revtun_running &&
                            !rep->host_proxy_present &&
                            !rep->hvc1_bridge_running;

    // Network & offline readiness
    char route_path[PATH_MAX], route_buf[8192] = "";
    ohdev_doc_join(route_path, sizeof(route_path), root, "/proc/net/route");
    if (ohdev_doc_read_file(route_path, route_buf, sizeof(route_buf))) {
        struct ohdev_route_info rinfo = ohdev_doc_parse_route_table(route_buf, root);
        rep->network_online = rinfo.online;
        snprintf(rep->network_iface, sizeof(rep->network_iface), "%s", rinfo.iface);
        snprintf(rep->network_gateway, sizeof(rep->network_gateway), "%s", rinfo.gateway);
    }
    if (!rep->network_online) {
        snprintf(rep->network_mode, sizeof(rep->network_mode), "offline");
    } else if (rep->host_proxy_present) {
        snprintf(rep->network_mode, sizeof(rep->network_mode), "proxy");
    } else {
        snprintf(rep->network_mode, sizeof(rep->network_mode), "direct");
    }

    char resolv_path[PATH_MAX], resolv_buf[4096] = "";
    ohdev_doc_join(resolv_path, sizeof(resolv_path), root, "/data/dev/runtime/resolv.conf");
    if (ohdev_doc_read_file(resolv_path, resolv_buf, sizeof(resolv_buf))) {
        rep->dns_configured = ohdev_doc_resolv_has_nameserver(resolv_buf);
    }
    if (!rep->dns_configured) {
        ohdev_doc_join(resolv_path, sizeof(resolv_path), root, "/etc/resolv.conf");
        if (ohdev_doc_read_file(resolv_path, resolv_buf, sizeof(resolv_buf))) {
            rep->dns_configured = ohdev_doc_resolv_has_nameserver(resolv_buf);
        }
    }
    rep->ca_bundle_ok = ohdev_doc_path_exists(root, "/etc/ssl/certs/cacert.pem") ||
                        ohdev_doc_path_exists(root, "/data/tools/ghostty/etc/ssl/cert.pem") ||
                        ohdev_doc_path_exists(root, "/data/dev/runtime/base/etc/ssl/cert.pem");

    rep->offline_dev_ready = rep->dev_enter_ok && rep->zig_ok && rep->git_ok &&
                             rep->ohapp_ok && rep->projects_ok && rep->agentd_bin_ok &&
                             rep->agent_ctrl_sock_ok;

    bool boot_ok = rep->vendor_init_cfg_ok && rep->vendor_boot_bin_ok && rep->bootd_installed;
    bool iso_ok = rep->dev_null_ok && rep->dev_urandom_ok && rep->dev_ptmx_ok;
    bool net_ok = allow_offline || (rep->network_online && rep->dns_configured && rep->ca_bundle_ok);
    bool auto_ok = !require_autonomous || (rep->autonomous_mode && rep->autonomous_clean);
    rep->ok = boot_ok && iso_ok && rep->offline_dev_ready && net_ok && auto_ok;
}

#endif

#include "../../Guest/boot/doctor_checks.h"

#include <assert.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

static void mkdir_p(const char *path, mode_t mode) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, mode);
    chmod(tmp, mode);
}

static void write_file(const char *path, const char *content, mode_t mode) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir_p(dir, 0755);
    }
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, mode);
    assert(fd >= 0);
    if (content && content[0]) {
        ssize_t n = write(fd, content, strlen(content));
        assert(n == (ssize_t)strlen(content));
    }
    fchmod(fd, mode);
    close(fd);
}

static int make_sock(const char *path) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir_p(dir, 0755);
    }
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    assert(strlen(path) < sizeof(addr.sun_path));
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    assert(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    return fd;
}

static void rm_rf(const char *path) {
    char cmd[PATH_MAX + 32];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    (void)system(cmd);
}

static void populate_base_fixture(const char *root, bool simulator, bool online, int *sock_fds) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/proc/cmdline", root);
    write_file(p, simulator
                      ? "ip=dhcp console=hvc0 ohos.boot.hardware=emulator\n"
                      : "console=ttyFIQ0 ohos.boot.hardware=rk3588\n",
               0644);
    if (simulator) {
        snprintf(p, sizeof(p), "%s/sys/bus/virtio/drivers", root);
        mkdir_p(p, 0755);
    }
    snprintf(p, sizeof(p), "%s/vendor/etc/init/ohdev_boot.cfg", root);
    write_file(p, "{\"jobs\":[],\"services\":[]}\n", 0644);
    snprintf(p, sizeof(p), "%s/vendor/bin/ohdev-boot", root);
    write_file(p, "#!/bin/sh\n", 0755);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/bin/ohdev-bootd", root);
    write_file(p, "#!/bin/sh\n", 0755);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/autonomous.mode", root);
    write_file(p, "autonomous\n", 0644);
    snprintf(p, sizeof(p), "%s/data/dev/agent/boot-state.json", root);
    write_file(p, "{\"autonomous_mode\":true}\n", 0644);

    snprintf(p, sizeof(p), "%s/dev/null", root);
    write_file(p, "", 0666);
    snprintf(p, sizeof(p), "%s/dev/urandom", root);
    write_file(p, "", 0666);
    snprintf(p, sizeof(p), "%s/dev/ptmx", root);
    write_file(p, "", 0666);
    snprintf(p, sizeof(p), "%s/dev/dri/card0", root);
    write_file(p, "", 0666);
    snprintf(p, sizeof(p), "%s/dev/uinput", root);
    write_file(p, "", 0660);
    snprintf(p, sizeof(p), "%s/dev/input/event0", root);
    write_file(p, "", 0660);
    if (!simulator) {
        snprintf(p, sizeof(p), "%s/dev/input/event1", root);
        write_file(p, "", 0660);
        snprintf(p, sizeof(p), "%s/proc/bus/input/devices", root);
        write_file(p,
                   "I: Bus=0018 Vendor=0001 Product=0002 Version=0100\n"
                   "N: Name=\"goodix-ts\"\n"
                   "N: Name=\"USB HID Keyboard\"\n",
                   0644);
    } else {
        snprintf(p, sizeof(p), "%s/proc/bus/input/devices", root);
        write_file(p, "N: Name=\"gpio-keys\"\n", 0644);
    }

    snprintf(p, sizeof(p), "%s/data/dev/runtime/bin/ohdev-enter", root);
    write_file(p, "#!/bin/sh\n", 0755);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/zig/zig", root);
    write_file(p, "#!/bin/sh\n", 0755);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/tools/usr/bin/git", root);
    write_file(p, "#!/bin/sh\n", 0755);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/bin/ohapp", root);
    write_file(p, "#!/bin/sh\n", 0755);
    snprintf(p, sizeof(p), "%s/data/dev/sources/focus-timer.git", root);
    mkdir_p(p, 0755);
    snprintf(p, sizeof(p), "%s/data/dev/projects/focus-timer/meta", root);
    write_file(p, "name=focus-timer\nuid=50002\ngid=50002\n", 0644);
    snprintf(p, sizeof(p), "%s/data/dev/projects/focus-timer/workspace", root);
    mkdir_p(p, 0700);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/agent/bin/ohagentd", root);
    write_file(p, "#!/bin/sh\n", 0755);

    snprintf(p, sizeof(p), "%s/data/dev/agent/control.sock", root);
    sock_fds[0] = make_sock(p);
    snprintf(p, sizeof(p), "%s/data/app/el2/100/base/com.sunfmin.agent/haps/entry/files/agent.sock", root);
    sock_fds[1] = make_sock(p);
    snprintf(p, sizeof(p), "%s/data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/agent.sock", root);
    sock_fds[2] = make_sock(p);
    snprintf(p, sizeof(p), "%s/data/app/el2/100/base/com.sunfmin.preview/haps/entry/files/rfb.sock", root);
    sock_fds[3] = make_sock(p);
    snprintf(p, sizeof(p), "%s/data/app/el2/100/base/com.sunfmin.ghostty/haps/entry/files/rfb.sock", root);
    sock_fds[4] = make_sock(p);

    snprintf(p, sizeof(p), "%s/etc/ssl/certs/cacert.pem", root);
    write_file(p, "-----BEGIN CERTIFICATE-----\n", 0644);
    snprintf(p, sizeof(p), "%s/data/dev/runtime/resolv.conf", root);
    write_file(p, "nameserver 192.168.64.1\nnameserver 8.8.8.8\n", 0644);

    snprintf(p, sizeof(p), "%s/proc/net/route", root);
    if (online) {
        write_file(p,
                   "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n"
                   "eth0\t00000000\t0140A8C0\t0003\t0\t0\t0\t00000000\t0\t0\t0\n",
                   0644);
        snprintf(p, sizeof(p), "%s/sys/class/net/eth0/operstate", root);
        write_file(p, "up\n", 0644);
    } else {
        write_file(p,
                   "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n",
                   0644);
    }
}

static void test_route_and_hardware_parsers(void) {
    char ip[32];
    assert(ohdev_doc_parse_hex_ipv4_le("0140A8C0", ip, sizeof(ip)));
    assert(strcmp(ip, "192.168.64.1") == 0);
    assert(!ohdev_doc_parse_hex_ipv4_le("00000000", ip, sizeof(ip)));
    assert(!ohdev_doc_parse_hex_ipv4_le("ZZZZZZZZ", ip, sizeof(ip)));

    struct ohdev_route_info r = ohdev_doc_parse_route_table(
        "Iface\tDestination\tGateway\tFlags\n"
        "lo\t00000000\t0100007F\t0003\n"
        "wlan0\t00000000\t0101A8C0\t0003\n",
        NULL);
    assert(r.online);
    assert(strcmp(r.iface, "wlan0") == 0);
    assert(strcmp(r.gateway, "192.168.1.1") == 0);

    char hw[64];
    ohdev_doc_parse_hardware("console=hvc0 ohos.boot.hardware=emulator panic=5", hw, sizeof(hw));
    assert(strcmp(hw, "emulator") == 0);
    ohdev_doc_parse_hardware("console=ttyS0 ohos.boot.hardware=rk3588", hw, sizeof(hw));
    assert(strcmp(hw, "rk3588") == 0);
}

static void test_autonomous_simulator_and_hardware_fixtures(void) {
    char tmpl[] = "/tmp/ohdev-doc-XXXXXX";
    char *root = mkdtemp(tmpl);
    assert(root != NULL);
    int socks[5] = {-1, -1, -1, -1, -1};
    populate_base_fixture(root, true, true, socks);

    struct ohdev_doctor_report rep;
    ohdev_doc_collect(root, true, false, &rep);
    assert(rep.ok);
    assert(strcmp(rep.environment, "simulator") == 0);
    assert(strcmp(rep.hardware, "emulator") == 0);
    assert(rep.autonomous_mode);
    assert(rep.autonomous_clean);
    assert(rep.network_online);
    assert(strcmp(rep.network_mode, "direct") == 0);
    assert(strcmp(rep.network_gateway, "192.168.64.1") == 0);
    assert(rep.offline_dev_ready);
    assert(!rep.physical_input_found);

    // Adding hdcd or host proxy MUST fail --require-autonomous audit!
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/proc/253/comm", root);
    write_file(p, "hdcd\n", 0644);
    ohdev_doc_collect(root, true, false, &rep);
    assert(rep.hdcd_running);
    assert(!rep.autonomous_clean);
    assert(!rep.ok);

    // Removing hdcd and adding host proxy also fails autonomous audit and switches mode to proxy.
    unlink(p);
    snprintf(p, sizeof(p), "%s/data/dev/auth/codex/proxy", root);
    write_file(p, "http://127.0.0.1:18080\n", 0600);
    ohdev_doc_collect(root, true, false, &rep);
    assert(rep.host_proxy_present);
    assert(strcmp(rep.network_mode, "proxy") == 0);
    assert(!rep.autonomous_clean);
    assert(!rep.ok);
    unlink(p);

    // Offline link (operstate=down) fails default check, passes --allow-offline, keeps offline_dev_ready=true!
    snprintf(p, sizeof(p), "%s/sys/class/net/eth0/operstate", root);
    write_file(p, "down\n", 0644);
    ohdev_doc_collect(root, true, false, &rep);
    assert(!rep.network_online);
    assert(strcmp(rep.network_mode, "offline") == 0);
    assert(rep.offline_dev_ready);
    assert(!rep.ok);
    ohdev_doc_collect(root, true, true, &rep);
    assert(rep.ok);

    for (int i = 0; i < 5; ++i) close(socks[i]);
    rm_rf(root);

    // Physical ARM64 hardware fixture separates environment="hardware" and detects physical evdev.
    char tmpl2[] = "/tmp/ohdev-hw-XXXXXX";
    char *hw_root = mkdtemp(tmpl2);
    assert(hw_root != NULL);
    int socks2[5] = {-1, -1, -1, -1, -1};
    populate_base_fixture(hw_root, false, true, socks2);
    ohdev_doc_collect(hw_root, true, false, &rep);
    assert(rep.ok);
    assert(strcmp(rep.environment, "hardware") == 0);
    assert(strcmp(rep.hardware, "rk3588") == 0);
    assert(rep.physical_input_found);
    assert(rep.evdev_count == 2);
    for (int i = 0; i < 5; ++i) close(socks2[i]);
    rm_rf(hw_root);
}

int main(void) {
    test_route_and_hardware_parsers();
    test_autonomous_simulator_and_hardware_fixtures();
    puts("autonomous boot doctor & BSP separation checks passed");
    return 0;
}

#ifndef OHDEV_SERVICE_POLICY_H
#define OHDEV_SERVICE_POLICY_H

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define OHSVC_PORT_MIN 1024
#define OHSVC_PORT_MAX 65535

static inline bool ohsvc_valid_port(int port) {
    return port >= OHSVC_PORT_MIN && port <= OHSVC_PORT_MAX;
}

static inline bool ohsvc_is_loopback_host(const char *host) {
    if (!host || !host[0]) return false;
    return strcmp(host, "127.0.0.1") == 0 ||
           strcmp(host, "::1") == 0 ||
           strcmp(host, "localhost") == 0;
}

static inline bool ohsvc_port_in_list(int port, const int *list, size_t count) {
    if (!list) return false;
    for (size_t i = 0; i < count; ++i) {
        if (list[i] == port) return true;
    }
    return false;
}

// Probe whether 127.0.0.1:<port> has no active listener right now.
// SO_REUSEADDR allows immediate restart over TIME_WAIT sockets while still
// returning EADDRINUSE whenever any active TCP_LISTEN socket owns the port.
static inline bool ohsvc_loopback_port_free(int port) {
    if (!ohsvc_valid_port(port)) return false;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return rc == 0;
}

// Choose an available loopback port starting from preferred_port, skipping any
// ports in reserved_ports and any ports already bound on 127.0.0.1.
static inline int ohsvc_pick_free_loopback_port(int preferred_port,
                                                int max_scan,
                                                const int *reserved_ports,
                                                size_t reserved_count,
                                                bool *conflict_resolved_out) {
    if (conflict_resolved_out) *conflict_resolved_out = false;
    int start = ohsvc_valid_port(preferred_port) ? preferred_port : 3000;
    if (max_scan <= 0) max_scan = 200;
    for (int offset = 0; offset < max_scan; ++offset) {
        int cand = start + offset;
        if (!ohsvc_valid_port(cand)) break;
        if (ohsvc_port_in_list(cand, reserved_ports, reserved_count)) continue;
        if (ohsvc_loopback_port_free(cand)) {
            if (conflict_resolved_out) *conflict_resolved_out = (cand != start);
            return cand;
        }
    }
    return -1;
}

// Parse Linux /proc/<pid>/net/tcp or /proc/<pid>/net/tcp6 contents and find a
// TCP_LISTEN (state 0A) local port. Prefers `preferred_port` if listening.
static inline int ohsvc_parse_proc_net_tcp_listening_port(const char *proc_text,
                                                          int preferred_port) {
    if (!proc_text) return 0;
    int first_found = 0;
    const char *p = proc_text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len > 0 && len < sizeof(line)) {
            memcpy(line, p, len);
            line[len] = '\0';
            // Format: sl local_address rem_address st ...
            // Example: 0: 0100007F:0BB8 00000000:0000 0A ...
            char sl[32], local_addr[128], rem_addr[128], st[16];
            if (sscanf(line, "%31s %127s %127s %15s", sl, local_addr, rem_addr, st) == 4) {
                if (strcasecmp(st, "0A") == 0) {
                    const char *colon = strchr(local_addr, ':');
                    if (colon && colon[1]) {
                        unsigned long port_ul = strtoul(colon + 1, NULL, 16);
                        if (port_ul >= 1 && port_ul <= 65535) {
                            int port = (int)port_ul;
                            if (port == preferred_port) return port;
                            if (first_found == 0) first_found = port;
                        }
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return first_found;
}

// Check if any listening socket in /proc/net/tcp or tcp6 is bound to 0.0.0.0 or ::
// on the given port (returns true if externally exposed, false if loopback-only or absent).
static inline bool ohsvc_port_exposed_externally(const char *proc_text, int target_port) {
    if (!proc_text || !ohsvc_valid_port(target_port)) return false;
    const char *p = proc_text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len > 0 && len < sizeof(line)) {
            memcpy(line, p, len);
            line[len] = '\0';
            char sl[32], local_addr[128], rem_addr[128], st[16];
            if (sscanf(line, "%31s %127s %127s %15s", sl, local_addr, rem_addr, st) == 4) {
                if (strcasecmp(st, "0A") == 0) {
                    char *colon = strchr(local_addr, ':');
                    if (colon && colon[1]) {
                        *colon = '\0';
                        unsigned long port_ul = strtoul(colon + 1, NULL, 16);
                        if ((int)port_ul == target_port) {
                            // IPv4 loopback is 0100007F (little-endian 127.0.0.1);
                            // IPv6 loopback is 00000000000000000000000001000000.
                            bool is_lo4 = (strcasecmp(local_addr, "0100007F") == 0);
                            bool is_lo6 = (strcasecmp(local_addr, "00000000000000000000000001000000") == 0);
                            if (!is_lo4 && !is_lo6) return true;
                        }
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

#endif

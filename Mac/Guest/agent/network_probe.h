#ifndef OHAGENT_NETWORK_PROBE_H
#define OHAGENT_NETWORK_PROBE_H

#include "json.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>

namespace ohagent {

struct NetworkStatus {
    bool online = false;
    std::string mode = "offline";  // direct | proxy | offline
    std::string iface;
    std::string gateway;
    bool dns_configured = false;
    bool proxy_present = false;
    std::string summary_zh;

    Json to_json() const {
        Json j = Json::object();
        j["online"] = online;
        j["mode"] = mode;
        j["interface"] = iface;
        j["gateway"] = gateway;
        j["dns_configured"] = dns_configured;
        j["proxy_present"] = proxy_present;
        j["summary_zh"] = summary_zh;
        return j;
    }
};

class NetworkProbe {
public:
    static bool parse_hex_ipv4_le(const std::string& hex, std::string& out) {
        if (hex.size() != 8) return false;
        for (char c : hex) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        }
        unsigned long v = std::strtoul(hex.c_str(), nullptr, 16);
        if (v == 0) return false;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lu.%lu.%lu.%lu",
                      v & 0xFFUL, (v >> 8) & 0xFFUL, (v >> 16) & 0xFFUL, (v >> 24) & 0xFFUL);
        out = buf;
        return true;
    }

    static bool resolv_has_nameserver(const std::string& path) {
        std::ifstream in(path);
        if (!in) return false;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream iss(line);
            std::string k, v;
            if (iss >> k >> v && k == "nameserver" && !v.empty()) {
                if (std::isdigit(static_cast<unsigned char>(v[0])) || v.find(':') != std::string::npos) {
                    return true;
                }
            }
        }
        return false;
    }

    static bool file_exists(const std::string& path) {
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

    static bool parse_default_route_from_text(const std::string& route_text,
                                              const std::string& sys_net_root,
                                              std::string& iface_out,
                                              std::string& gw_out) {
        std::istringstream iss(route_text);
        std::string line;
        bool first = true;
        while (std::getline(iss, line)) {
            if (first) {
                first = false;
                continue;
            }
            std::istringstream ls(line);
            std::string iface, dest, gw, flags_s;
            if (!(ls >> iface >> dest >> gw >> flags_s)) continue;
            if (iface == "lo" || dest != "00000000") continue;
            unsigned long flags = std::strtoul(flags_s.c_str(), nullptr, 16);
            if ((flags & 0x1UL) == 0) continue;  // RTF_UP

            if (!sys_net_root.empty()) {
                std::ifstream op(sys_net_root + "/" + iface + "/operstate");
                std::string st;
                if (op && std::getline(op, st)) {
                    if (st.rfind("down", 0) == 0) continue;
                }
            }
            std::string gw_ip;
            if (parse_hex_ipv4_le(gw, gw_ip)) {
                iface_out = iface;
                gw_out = gw_ip;
                return true;
            }
        }
        return false;
    }

    static NetworkStatus probe(const std::string& dev_root,
                               const std::string& auth_dir,
                               bool direct_exec) {
        NetworkStatus st;
        st.proxy_present = !auth_dir.empty() && file_exists(auth_dir + "/proxy");

        // Deterministic offline/online override is strictly limited to host unit tests (direct_exec).
        if (direct_exec) {
            const char* ov = std::getenv("OHAGENT_NETWORK_OVERRIDE");
            if (ov && std::strcmp(ov, "offline") == 0) {
                st.online = false;
                st.mode = "offline";
                st.dns_configured = false;
                st.summary_zh = "当前处于离线模式（无可用网络）；本机查看改动、编辑、编译与缓存测试仍可用。";
                return st;
            }
            st.online = true;
            st.mode = st.proxy_present ? "proxy" : "direct";
            st.iface = "test0";
            st.gateway = "127.0.0.1";
            st.dns_configured = true;
            st.summary_zh = st.proxy_present ? "测试网络在线（代理）" : "本机网络在线（直连）";
            return st;
        }

        std::string route_text;
        {
            std::ifstream rf("/proc/net/route");
            if (rf) {
                std::ostringstream ss;
                ss << rf.rdbuf();
                route_text = ss.str();
            }
        }

        st.online = parse_default_route_from_text(route_text, "/sys/class/net", st.iface, st.gateway);
        st.dns_configured = resolv_has_nameserver(dev_root + "/runtime/resolv.conf") ||
                            resolv_has_nameserver("/etc/resolv.conf");

        if (!st.online) {
            st.mode = "offline";
            st.summary_zh = "当前处于离线模式（无可用网络）；本机查看改动、编辑、编译与缓存测试仍可用。";
        } else if (st.proxy_present) {
            st.mode = "proxy";
            st.summary_zh = "本机网络在线 (" + st.iface + "，已配置代理)";
        } else {
            st.mode = "direct";
            st.summary_zh = "本机网络在线 (" + st.iface + " 直连)";
        }
        return st;
    }
};

}  // namespace ohagent

#endif

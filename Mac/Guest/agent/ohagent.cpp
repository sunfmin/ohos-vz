#include "json.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

int call_daemon(const std::string& sock_path, const std::string& req_json, std::string& resp_out) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (sock_path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::strcpy(addr.sun_path, sock_path.c_str());
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    std::string line = req_json + "\n";
    const char* p = line.data();
    size_t left = line.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            return -1;
        }
        p += n;
        left -= static_cast<size_t>(n);
    }
    resp_out.clear();
    char buf[4096];
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        resp_out.append(buf, static_cast<size_t>(n));
        if (resp_out.find('\n') != std::string::npos) break;
    }
    ::close(fd);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string sock = "/data/dev/agent/control.sock";
    int idx = 1;
    if (idx + 1 < argc && std::strcmp(argv[idx], "--socket") == 0) {
        sock = argv[idx + 1];
        idx += 2;
    }
    if (idx >= argc) {
        std::fprintf(stderr, "Usage: ohagent [--socket PATH] <json-request | - >\n");
        return 2;
    }
    std::string req;
    if (std::strcmp(argv[idx], "-") == 0) {
        std::getline(std::cin, req);
    } else {
        req = argv[idx];
    }
    std::string resp;
    if (call_daemon(sock, req, resp) != 0) {
        std::fprintf(stderr, "ohagent: failed to reach daemon at %s\n", sock.c_str());
        return 1;
    }
    std::fwrite(resp.data(), 1, resp.size(), stdout);
    return 0;
}

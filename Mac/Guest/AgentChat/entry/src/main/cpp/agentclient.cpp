#include <napi/native_api.h>
#include <hilog/log.h>
#include <cerrno>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

std::string get_utf8(napi_env env, napi_value v) {
    size_t len = 0;
    if (napi_get_value_string_utf8(env, v, nullptr, 0, &len) != napi_ok) return "";
    std::string out(len, '\0');
    size_t copied = 0;
    if (napi_get_value_string_utf8(env, v, out.data(), len + 1, &copied) != napi_ok) return "";
    out.resize(copied);
    return out;
}

int connect_unix(const std::string& path, int timeout_sec) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    timeval tv{timeout_sec, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::strcpy(addr.sun_path, path.c_str());
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

napi_value request_fn(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string sock_path = (argc >= 1) ? get_utf8(env, args[0]) : "";
    std::string payload = (argc >= 2) ? get_utf8(env, args[1]) : "";

    std::string response;
    int fd = connect_unix(sock_path, 25);
    if (fd < 0) {
        response = "{\"ok\":false,\"error_code\":\"daemon_unreachable\","
                   "\"error\":\"设备侧代理服务未连接，请确认 ohagentd 已启动\"}";
    } else {
        std::string line = payload + "\n";
        const char* p = line.data();
        size_t left = line.size();
        bool write_ok = true;
        while (left > 0) {
            ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                write_ok = false;
                break;
            }
            p += n;
            left -= static_cast<size_t>(n);
        }
        if (write_ok) {
            char buf[4096];
            for (;;) {
                ssize_t n = ::read(fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                response.append(buf, static_cast<size_t>(n));
                size_t nl = response.find('\n');
                if (nl != std::string::npos) {
                    response.resize(nl);
                    break;
                }
                if (response.size() > 2 * 1024 * 1024) break;
            }
        }
        ::close(fd);
        if (response.empty()) {
            response = "{\"ok\":false,\"error_code\":\"empty_response\","
                       "\"error\":\"设备侧代理服务未返回响应\"}";
        }
    }

    napi_value out;
    napi_create_string_utf8(env, response.data(), response.size(), &out);
    return out;
}

napi_value connected_fn(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string sock_path = (argc >= 1) ? get_utf8(env, args[0]) : "";
    int fd = connect_unix(sock_path, 1);
    bool ok = (fd >= 0);
    if (fd >= 0) ::close(fd);
    napi_value out;
    napi_get_boolean(env, ok, &out);
    return out;
}

napi_value init(napi_env env, napi_value exports) {
    napi_value req_v, conn_v;
    napi_create_function(env, "request", NAPI_AUTO_LENGTH, request_fn, nullptr, &req_v);
    napi_create_function(env, "connected", NAPI_AUTO_LENGTH, connected_fn, nullptr, &conn_v);
    napi_set_named_property(env, exports, "request", req_v);
    napi_set_named_property(env, exports, "connected", conn_v);
    return exports;
}

napi_module module = {1, 0, nullptr, init, "agentclient", nullptr, {0}};
__attribute__((constructor)) void registerModule() { napi_module_register(&module); }

}  // namespace

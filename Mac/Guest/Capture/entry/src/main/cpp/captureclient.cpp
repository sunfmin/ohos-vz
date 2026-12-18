#include <napi/native_api.h>
#include <hilog/log.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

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
    int fd = connect_unix(sock_path, 35);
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

void put_le16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

void put_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

napi_value write_pcm_wav_fn(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value args[4];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool ok = false;
    if (argc >= 4) {
        std::string out_path = get_utf8(env, args[0]);
        void* pcm_data = nullptr;
        size_t pcm_len = 0;
        int32_t sample_rate = 44100;
        int32_t channels = 2;
        if (napi_get_arraybuffer_info(env, args[1], &pcm_data, &pcm_len) == napi_ok &&
            napi_get_value_int32(env, args[2], &sample_rate) == napi_ok &&
            napi_get_value_int32(env, args[3], &channels) == napi_ok &&
            !out_path.empty() && sample_rate > 0 && channels >= 1 && channels <= 2) {
            uint8_t hdr[44];
            std::memcpy(hdr, "RIFF", 4);
            put_le32(hdr + 4, static_cast<uint32_t>(36 + pcm_len));
            std::memcpy(hdr + 8, "WAVE", 4);
            std::memcpy(hdr + 12, "fmt ", 4);
            put_le32(hdr + 16, 16);
            put_le16(hdr + 20, 1);  // PCM
            put_le16(hdr + 22, static_cast<uint16_t>(channels));
            put_le32(hdr + 24, static_cast<uint32_t>(sample_rate));
            put_le32(hdr + 28, static_cast<uint32_t>(sample_rate * channels * 2));
            put_le16(hdr + 32, static_cast<uint16_t>(channels * 2));
            put_le16(hdr + 34, 16);
            std::memcpy(hdr + 36, "data", 4);
            put_le32(hdr + 40, static_cast<uint32_t>(pcm_len));

            int fd = ::open(out_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
            if (fd >= 0) {
                bool w_ok = (::write(fd, hdr, sizeof(hdr)) == static_cast<ssize_t>(sizeof(hdr)));
                if (w_ok && pcm_data && pcm_len > 0) {
                    const uint8_t* p = static_cast<const uint8_t*>(pcm_data);
                    size_t left = pcm_len;
                    while (left > 0) {
                        ssize_t n = ::write(fd, p, left);
                        if (n < 0 && errno == EINTR) continue;
                        if (n <= 0) {
                            w_ok = false;
                            break;
                        }
                        p += n;
                        left -= static_cast<size_t>(n);
                    }
                }
                ::fchmod(fd, 0600);
                ::fsync(fd);
                ::close(fd);
                ok = w_ok;
            }
        }
    }
    napi_value out;
    napi_get_boolean(env, ok, &out);
    return out;
}

napi_value unlink_file_fn(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string path = (argc >= 1) ? get_utf8(env, args[0]) : "";
    bool ok = !path.empty() && (::unlink(path.c_str()) == 0);
    napi_value out;
    napi_get_boolean(env, ok, &out);
    return out;
}

napi_value init(napi_env env, napi_value exports) {
    napi_value req_v, conn_v, wav_v, unlink_v;
    napi_create_function(env, "request", NAPI_AUTO_LENGTH, request_fn, nullptr, &req_v);
    napi_create_function(env, "connected", NAPI_AUTO_LENGTH, connected_fn, nullptr, &conn_v);
    napi_create_function(env, "writePcmWav", NAPI_AUTO_LENGTH, write_pcm_wav_fn, nullptr, &wav_v);
    napi_create_function(env, "unlinkFile", NAPI_AUTO_LENGTH, unlink_file_fn, nullptr, &unlink_v);
    napi_set_named_property(env, exports, "request", req_v);
    napi_set_named_property(env, exports, "connected", conn_v);
    napi_set_named_property(env, exports, "writePcmWav", wav_v);
    napi_set_named_property(env, exports, "unlinkFile", unlink_v);
    return exports;
}

napi_module module = {1, 0, nullptr, init, "captureclient", nullptr, {0}};
__attribute__((constructor)) void registerModule() { napi_module_register(&module); }

}  // namespace

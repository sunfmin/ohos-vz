#include <sys/time.h>
#include "rfb.h"
#include <napi/native_api.h>
#include <native_window/external_window.h>
#include <native_buffer/native_buffer.h>
#include <hilog/log.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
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

// Embedded live RFB preview renderer (connects to filesDir/preview.sock relayed by ohagentd).
struct RfbSocket {
    int fd;
    explicit RfbSocket(const std::string& path) : fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (fd >= 0 && path.size() < sizeof(addr.sun_path)) {
            std::strcpy(addr.sun_path, path.c_str());
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) return;
        }
        if (fd >= 0) ::close(fd);
        throw std::runtime_error("preview socket connect");
    }
    RfbSocket(const RfbSocket&) = delete;
    ~RfbSocket() { ::close(fd); }
};

class PreviewSurface {
    OHNativeWindow* window = nullptr;
    unsigned width = 0, height = 0;
public:
    explicit PreviewSurface(uint64_t id) {
        if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(id, &window) || !window)
            throw std::runtime_error("preview surface");
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_USAGE,
            uint64_t(NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA | NATIVEBUFFER_USAGE_HW_TEXTURE));
    }
    ~PreviewSurface() { OH_NativeWindow_DestroyNativeWindow(window); }
    void show(const Display& display) {
        if (display.width() != width || display.height() != height) {
            width = display.width();
            height = display.height();
            OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, width, height);
        }
        OHNativeWindowBuffer* target = nullptr;
        int fence = -1;
        if (OH_NativeWindow_NativeWindowRequestBuffer(window, &target, &fence)) return;
        bool available = true;
        if (fence >= 0) {
            pollfd wait{fence, POLLIN, 0};
            available = poll(&wait, 1, 80) > 0;
            ::close(fence);
        }
        BufferHandle* handle = OH_NativeWindow_GetBufferHandleFromNative(target);
        OH_NativeBuffer* buffer = nullptr;
        void* data = nullptr;
        if (!available || !handle || handle->stride < int(width * 4) ||
            uint64_t(handle->stride) * height > uint64_t(handle->size) ||
            OH_NativeBuffer_FromNativeWindowBuffer(target, &buffer) || OH_NativeBuffer_Map(buffer, &data)) {
            OH_NativeWindow_NativeWindowAbortBuffer(window, target);
            throw std::runtime_error("preview surface buffer");
        }
        for (unsigned y = 0; y < height; ++y)
            memcpy(static_cast<uint8_t*>(data) + y * handle->stride, display.data() + y * width, width * 4);
        OH_NativeBuffer_Unmap(buffer);
        if (OH_NativeWindow_NativeWindowFlushBuffer(window, target, -1, Region{}))
            throw std::runtime_error("preview surface flush");
    }
};

struct PreviewEvent { int type, x, y, button; };

class PreviewPage {
    int channel[2] = {-1, -1};
    std::thread worker;
    std::atomic<bool> stopped{false};
    std::string files;
    uint64_t id;
    unsigned width = 0, height = 0;

    void run() {
        RfbSocket rfb(files + "/preview.sock");
        timeval timeout{2, 0};
        ::setsockopt(rfb.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        ::setsockopt(rfb.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        Display d(rfb.fd);
        d.start();
        PreviewSurface surface(id);
        while (!stopped) {
            pollfd fds[] = {{channel[0], POLLIN, 0}, {rfb.fd, POLLIN, 0}};
            int n = ::poll(fds, 2, 250);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) throw std::runtime_error("preview poll");
            if (fds[0].revents) {
                PreviewEvent e;
                while (::recv(channel[0], &e, sizeof(e), MSG_DONTWAIT) == sizeof(e)) {
                    if (e.type == 0) return;
                    if (e.type == 1) {
                        width = static_cast<unsigned>(e.x > 0 ? e.x : 0);
                        height = static_cast<unsigned>(e.y > 0 ? e.y : 0);
                    } else if (e.type == 2 && width && height) {
                        d.pointer(e.x * int(d.width()) / int(width),
                                  e.y * int(d.height()) / int(height),
                                  e.button != 0 ? 1u : 0u);
                    }
                }
            }
            if (fds[1].revents && d.receive()) {
                fbWidth.store(d.width());
                fbHeight.store(d.height());
                surface.show(d);
                ready = true;
            }
            d.resize(width, height);
        }
    }

public:
    std::atomic<bool> ready{false};
    std::atomic<unsigned> fbWidth{0};
    std::atomic<unsigned> fbHeight{0};
    PreviewPage(uint64_t surfaceId, std::string dir) : files(std::move(dir)), id(surfaceId) {
        if (::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, channel)) return;
        worker = std::thread([this] {
            while (!stopped) {
                try { run(); }
                catch (const std::exception& e) {
                    ready = false;
                    OH_LOG_Print(LOG_APP, LOG_WARN, 0x0001, "AgentPreview", "%{public}s (%{public}d)", e.what(), errno);
                    if (!stopped) ::usleep(250000);
                }
            }
        });
    }
    void notify(const PreviewEvent& e) {
        if (channel[1] >= 0) ::send(channel[1], &e, sizeof(e), MSG_DONTWAIT | MSG_NOSIGNAL);
    }
    ~PreviewPage() {
        stopped = true;
        notify({0, 0, 0, 0});
        if (worker.joinable()) worker.join();
        for (int fd : channel) if (fd >= 0) ::close(fd);
    }
};

std::unique_ptr<PreviewPage> g_preview;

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

napi_value preview_call(napi_env env, napi_callback_info info) {
    size_t count = 3;
    napi_value args[3], value;
    void* tag = nullptr;
    napi_get_cb_info(env, info, &count, args, nullptr, &tag);
    napi_get_undefined(env, &value);
    auto action = reinterpret_cast<uintptr_t>(tag);
    if (action == 0 && count == 2) {
        std::string id = get_utf8(env, args[0]);
        std::string dir = get_utf8(env, args[1]);
        g_preview.reset();
        g_preview = std::make_unique<PreviewPage>(std::strtoull(id.c_str(), nullptr, 10), dir);
    } else if (action == 3) {
        g_preview.reset();
    } else if (action == 4) {
        napi_get_boolean(env, g_preview && g_preview->ready.load(), &value);
    } else if (action == 5) {
        unsigned w = g_preview ? g_preview->fbWidth.load() : 0;
        unsigned h = g_preview ? g_preview->fbHeight.load() : 0;
        char buf[48];
        int n = std::snprintf(buf, sizeof(buf), "%ux%u", w, h);
        napi_create_string_utf8(env, buf, n > 0 ? size_t(n) : 0, &value);
    } else if (g_preview && count >= 2) {
        PreviewEvent event{int(action), 0, 0, 0};
        napi_get_value_int32(env, args[0], &event.x);
        napi_get_value_int32(env, args[1], &event.y);
        if (count == 3) napi_get_value_int32(env, args[2], &event.button);
        g_preview->notify(event);
    }
    return value;
}

napi_value init(napi_env env, napi_value exports) {
    napi_value req_v, conn_v;
    napi_create_function(env, "request", NAPI_AUTO_LENGTH, request_fn, nullptr, &req_v);
    napi_create_function(env, "connected", NAPI_AUTO_LENGTH, connected_fn, nullptr, &conn_v);
    napi_set_named_property(env, exports, "request", req_v);
    napi_set_named_property(env, exports, "connected", conn_v);

    const char* pnames[] = {"previewOpen", "previewSize", "previewTouch", "previewClose",
                            "previewConnected", "previewFrameSize"};
    for (size_t i = 0; i < 6; ++i) {
        napi_value fn;
        napi_create_function(env, pnames[i], NAPI_AUTO_LENGTH, preview_call, reinterpret_cast<void*>(i), &fn);
        napi_set_named_property(env, exports, pnames[i], fn);
    }
    return exports;
}

napi_module module = {1, 0, nullptr, init, "agentclient", nullptr, {0}};
__attribute__((constructor)) void registerModule() { napi_module_register(&module); }

}  // namespace

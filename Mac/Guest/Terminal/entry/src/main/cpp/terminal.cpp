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
#include <string>
#include <thread>
#include <memory>
#include <sys/un.h>
#include <poll.h>

namespace {
struct Socket {
    int fd;
    Socket(const std::string& path) : fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (path.size() < sizeof(addr.sun_path)) {
            std::strcpy(addr.sun_path, path.c_str());
            if (!connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) return;
        }
        if (fd >= 0) ::close(fd);
        throw std::runtime_error("socket connect");
    }
    static int try_connect(const std::string& path) {
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s < 0) return -1;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (path.size() < sizeof(addr.sun_path)) {
            std::strcpy(addr.sun_path, path.c_str());
            if (!connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) return s;
        }
        ::close(s);
        return -1;
    }
    Socket(const Socket&) = delete;
    ~Socket() { ::close(fd); }
};

// Own the surface for exactly one visible page. CPU buffers let the emulator
// composite the terminal without an OpenGL driver or ArkTS bitmap conversions.
class Surface {
    OHNativeWindow* window = nullptr;
    unsigned width = 0, height = 0;
public:
    explicit Surface(uint64_t id) {
        if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(id,&window) || !window)
            throw std::runtime_error("surface");
        OH_NativeWindow_NativeWindowHandleOpt(window,SET_FORMAT,NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
        OH_NativeWindow_NativeWindowHandleOpt(window,SET_USAGE,
            uint64_t(NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA | NATIVEBUFFER_USAGE_HW_TEXTURE));
    }
    ~Surface() { OH_NativeWindow_DestroyNativeWindow(window); }
    void show(const Display& display) {
        if (display.width()!=width || display.height()!=height) {
            width=display.width(); height=display.height();
            OH_NativeWindow_NativeWindowHandleOpt(window,SET_BUFFER_GEOMETRY,width,height);
        }
        OHNativeWindowBuffer* target = nullptr;
        int fence = -1;
        if (OH_NativeWindow_NativeWindowRequestBuffer(window,&target,&fence)) return;
        bool available = true;
        if (fence>=0) {
            pollfd wait{fence,POLLIN,0};
            available = poll(&wait,1,80)>0;
            ::close(fence);
        }
        BufferHandle* handle=OH_NativeWindow_GetBufferHandleFromNative(target);
        OH_NativeBuffer* buffer=nullptr;
        void* data=nullptr;
        if (!available || !handle || handle->stride<int(width*4) ||
            uint64_t(handle->stride)*height > uint64_t(handle->size) ||
            OH_NativeBuffer_FromNativeWindowBuffer(target,&buffer) || OH_NativeBuffer_Map(buffer,&data)) {
            OH_NativeWindow_NativeWindowAbortBuffer(window,target);
            throw std::runtime_error("surface buffer");
        }
        for (unsigned y=0; y<height; ++y)
            memcpy(static_cast<uint8_t*>(data)+y*handle->stride, display.data()+y*width, width*4);
        OH_NativeBuffer_Unmap(buffer);
        if (OH_NativeWindow_NativeWindowFlushBuffer(window,target,-1,Region{}))
            throw std::runtime_error("surface flush");
    }
};

struct Event { int type, x, y, button; };
class Page {
    int channel[2] = {-1,-1};
    std::thread worker;
    std::atomic<bool> stopped{false};
    std::string files;
    uint64_t id;
    unsigned width=0, height=0;

    void run() {
        Socket rfb(files+"/rfb.sock");
        timeval timeout{2,0};
        setsockopt(rfb.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
        setsockopt(rfb.fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
        Display d(rfb.fd);
        d.start();
        Surface surface(id);
        // Optional Mac VM bridge socket (events.sock over /dev/hvc1).
        // On autonomous OpenHarmony devices without a host serial bridge, RFB, touch,
        // IME, and hardware keyboard input run without events.sock.
        int events_fd = Socket::try_connect(files+"/events.sock");
        int probe_ticks = 0;
        std::string input;
        bool pressed=false;
        auto close_events = [&]() {
            if (events_fd >= 0) {
                ::close(events_fd);
                events_fd = -1;
            }
            input.clear();
        };
        try {
            while (!stopped) {
                if (events_fd < 0 && ++probe_ticks >= 4) {
                    probe_ticks = 0;
                    events_fd = Socket::try_connect(files+"/events.sock");
                }
                pollfd fds[3]={{channel[0],POLLIN,0},{rfb.fd,POLLIN,0},{events_fd,POLLIN,0}};
                nfds_t nfds = events_fd >= 0 ? 3 : 2;
                int n=poll(fds,nfds,250);
                if (n<0 && errno==EINTR) continue;
                if (n<0) throw std::runtime_error("poll");
                if (fds[0].revents) {
                    Event e;
                    while (recv(channel[0],&e,sizeof(e),MSG_DONTWAIT)==sizeof(e)) {
                        if (e.type==0) { close_events(); return; }
                        if (e.type==1) {
                            width=e.x; height=e.y;
                        } else if (e.type==2 && width && height) {
                            pressed=e.button!=0;
                            d.pointer(e.x*int(d.width())/int(width), e.y*int(d.height())/int(height), pressed);
                        } else if (e.type==3) d.press(e.x,e.y);
                    }
                }
                if (events_fd >= 0 && fds[2].revents) {
                    char buffer[2048];
                    ssize_t got=read(events_fd,buffer,sizeof(buffer));
                    if (got<=0) {
                        close_events();
                    } else {
                        input.append(buffer,got);
                        size_t i;
                        while ((i=input.find('\n'))!=std::string::npos) {
                            unsigned sym,mods;
                            int steps;
                            if (sscanf(input.c_str(),"K %u %u",&sym,&mods)==2) d.press(sym,mods);
                            if (sscanf(input.c_str(),"W %d",&steps)==1) {
                                for (int j=0; j<std::abs(std::clamp(steps,-12,12)); ++j) {
                                    d.pointer(d.width()/2,d.height()/2,steps>0 ? 8 : 16);
                                    d.pointer(d.width()/2,d.height()/2,pressed);
                                }
                            }
                            input.erase(0,i+1);
                        }
                        if (input.size()>128) close_events();
                    }
                }
                if (fds[1].revents && d.receive()) {
                    surface.show(d);
                    ready=true;
                }
                d.resize(width,height);
            }
        } catch (...) {
            close_events();
            throw;
        }
        close_events();
    }
public:
    std::atomic<bool> ready{false};
    Page(uint64_t surfaceId,std::string dir) : files(std::move(dir)), id(surfaceId) {
        if (socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, channel)) return;
        worker=std::thread([this] {
            while (!stopped) {
                try { run(); }
                catch (const std::exception& e) {
                    ready=false;
                    OH_LOG_Print(LOG_APP,LOG_WARN,0x0001,"Terminal","%{public}s (%{public}d)",e.what(),errno);
                    if (!stopped) usleep(250000);
                }
            }
        });
    }
    void notify(const Event& e) { send(channel[1],&e,sizeof(e),MSG_DONTWAIT|MSG_NOSIGNAL); }
    ~Page() {
        stopped=true;
        notify({0,0,0,0});
        if (worker.joinable()) worker.join();
        for (int fd : channel) if (fd>=0) ::close(fd);
    }
};

std::unique_ptr<Page> page;

napi_value call(napi_env env,napi_callback_info info) {
    size_t count=3;
    napi_value args[3],value;
    void* tag=nullptr;
    napi_get_cb_info(env,info,&count,args,nullptr,&tag);
    napi_get_undefined(env,&value);
    auto action=reinterpret_cast<uintptr_t>(tag);
    if (!action && count==2) {
        char dir[256]={},id[40]={};
        size_t size;
        napi_get_value_string_utf8(env,args[0],id,sizeof(id),&size);
        napi_get_value_string_utf8(env,args[1],dir,sizeof(dir),&size);
        page.reset();
        page=std::make_unique<Page>(strtoull(id,nullptr,10),dir);
    } else if (action==4) page.reset();
    else if (action==5) napi_get_boolean(env,page && page->ready.load(),&value);
    else if (page && count>=2) {
        Event event{int(action),0,0,0};
        napi_get_value_int32(env,args[0],&event.x);
        napi_get_value_int32(env,args[1],&event.y);
        if (count==3) napi_get_value_int32(env,args[2],&event.button);
        page->notify(event);
    }
    return value;
}
napi_value init(napi_env env,napi_value exports) {
    const char* names[]={"open","size","touch","key","close","connected"};
    for (size_t i=0;i<6;++i) {
        napi_value fn;
        napi_create_function(env,names[i],NAPI_AUTO_LENGTH,call,reinterpret_cast<void*>(i),&fn);
        napi_set_named_property(env,exports,names[i],fn);
    }
    return exports;
}
napi_module module={1,0,nullptr,init,"terminal",nullptr,{0}};
__attribute__((constructor)) void registerModule() { napi_module_register(&module); }
}

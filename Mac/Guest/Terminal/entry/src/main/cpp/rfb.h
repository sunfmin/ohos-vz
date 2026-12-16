#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>

// Local TigerVNC RFB 3.8. Only raw pixels, cursor suppression and desktop
// resizing are negotiated. No screenshot files, timer or network listener.
class Display {
    int fd;
    unsigned w = 0, h = 0;
    bool extended = false, resizing = false;
    uint32_t screen = 0, flags = 0;
    std::vector<uint32_t> pixels;

    void sendBytes(std::initializer_list<unsigned> values) {
        uint8_t buf[64];
        size_t n = values.size();
        if (n > sizeof(buf)) throw std::runtime_error("packet");
        std::copy(values.begin(), values.end(), buf);
        if (send(fd, buf, n, MSG_NOSIGNAL) != static_cast<ssize_t>(n)) throw std::runtime_error("send");
    }
    void readAll(void* ptr, size_t count) {
        auto p = static_cast<uint8_t*>(ptr);
        while (count) {
            auto n = recv(fd, p, count, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("read");
            count -= n;
            p += n;
        }
    }
    uint32_t number(unsigned bytes) {
        uint8_t data[4];
        readAll(data, bytes);
        uint32_t n=0;
        for (unsigned i=0; i<bytes; ++i) n=(n<<8)|data[i];
        return n;
    }
    void skip(size_t size) {
        if (size > 4*1024*1024) throw std::runtime_error("too large");
        uint8_t temp[4096];
        while (size) {
            auto n = std::min(sizeof(temp),size);
            readAll(temp,n);
            size -= n;
        }
    }
    void geometry(unsigned width, unsigned height) {
        if (!width || !height || width>4096 || height>4096) throw std::runtime_error("geometry");
        if (w != width || h != height) {
            w=width; h=height;
            pixels.assign(w*h,0xff211d19);
        }
    }
    void request(bool incremental) {
        sendBytes({3,incremental,0,0,0,0,w>>8,w,h>>8,h});
    }
    void key(uint32_t sym, bool down) {
        sendBytes({4,down,0,0,sym>>24,sym>>16,sym>>8,sym});
    }
public:
    explicit Display(int socket) : fd(socket) {}
    void start() {
        char hello[12];
        readAll(hello,sizeof(hello));
        if (memcmp(hello,"RFB 003.008\n",12) || send(fd,hello,12,MSG_NOSIGNAL)!=12)
            throw std::runtime_error("version");
        unsigned choices = number(1);
        bool local = false;
        while (choices--) local |= number(1) == 1;
        if (!local) throw std::runtime_error("socket");
        sendBytes({1});
        if (number(4)) throw std::runtime_error("handshake");
        sendBytes({1});
        unsigned width = number(2);
        geometry(width,number(2));
        skip(16);
        skip(number(4));
        sendBytes({0,0,0,0,32,24,0,1,0,255,0,255,0,255,0,8,16,0,0,0});
        sendBytes({2,0,0,4, 0,0,0,0, 255,255,254,204, 255,255,255,33, 255,255,255,17});
        request(false);
    }
    void resize(unsigned width, unsigned height) {
        if (!extended || resizing || !width || !height || width>4096 || height>4096 ||
            (width==w && height==h)) return;
        sendBytes({251,0,width>>8,width,height>>8,height,1,0,
            screen>>24,screen>>16,screen>>8,screen,0,0,0,0,width>>8,width,height>>8,height,
            flags>>24,flags>>16,flags>>8,flags});
        resizing = true;
    }
    bool receive() {
        unsigned message = number(1);
        if (message==2) return false;
        if (message==3) { skip(3); skip(number(4)); return false; }
        if (message!=0) throw std::runtime_error("message");
        skip(1);
        unsigned count = number(2);
        bool damage=false, full=false;
        while (count--) {
            unsigned x=number(2), y=number(2), width=number(2), height=number(2);
            int32_t encoding = static_cast<int32_t>(number(4));
            if (encoding==-308) {
                unsigned n=number(1);
                skip(3);
                if (!n || n>16 || (x==1 && y!=0)) throw std::runtime_error("desktop size");
                screen=number(4);
                skip(8);
                flags=number(4);
                skip(16*(n-1));
                extended=true;
                resizing=false;
                full |= width!=w || height!=h;
                geometry(width,height);
            } else if (encoding==-223) {
                geometry(width,height);
                full=true;
            } else if (encoding==-239) {
                if (width>512 || height>512) throw std::runtime_error("cursor");
                skip((4*width+(width+7)/8)*height);
            } else if (encoding==0 && x+width<=w && y+height<=h) {
                for (unsigned i=0; i<height; ++i) {
                    auto row = &pixels[(y+i)*w+x];
                    readAll(row,4*width);
                    for (unsigned j=0; j<width; ++j) row[j] |= 0xff000000;
                }
                damage=true;
            } else throw std::runtime_error("rectangle");
        }
        request(!full);
        return damage;
    }
    void press(uint32_t sym, unsigned modifiers) {
        if (modifiers&1) key(0xffe3,true);
        if (modifiers&2) key(0xffe1,true);
        if (modifiers&4) key(0xffe9,true);
        key(sym,true);
        key(sym,false);
        if (modifiers&4) key(0xffe9,false);
        if (modifiers&2) key(0xffe1,false);
        if (modifiers&1) key(0xffe3,false);
    }
    void pointer(int px, int py, unsigned mask) {
        unsigned x=std::clamp(px,0,int(w)-1), y=std::clamp(py,0,int(h)-1);
        sendBytes({5,mask,x>>8,x,y>>8,y});
    }
    unsigned width() const { return w; }
    unsigned height() const { return h; }
    const uint32_t *data() const { return pixels.data(); }
};

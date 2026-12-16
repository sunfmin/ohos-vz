#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#include "../../Guest/Terminal/entry/src/main/cpp/rfb.h"

namespace {

void writeAll(int fd, const void* data, size_t size) {
    auto p = static_cast<const uint8_t*>(data);
    while (size > 0) {
        ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
        assert(n > 0);
        p += n;
        size -= static_cast<size_t>(n);
    }
}

void writeBytes(int fd, std::initializer_list<uint8_t> bytes) {
    std::vector<uint8_t> buf(bytes);
    writeAll(fd, buf.data(), buf.size());
}

std::vector<uint8_t> readExact(int fd, size_t size) {
    std::vector<uint8_t> buf(size);
    size_t got = 0;
    while (got < size) {
        ssize_t n = recv(fd, buf.data() + got, size - got, 0);
        assert(n > 0);
        got += static_cast<size_t>(n);
    }
    return buf;
}

struct SocketPair {
    int client = -1;
    int server = -1;
    SocketPair() {
        int fds[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
        client = fds[0];
        server = fds[1];
    }
    ~SocketPair() {
        if (client >= 0) close(client);
        if (server >= 0) close(server);
    }
};

void sendHandshake(int server, uint16_t width, uint16_t height, const std::string& name) {
    writeAll(server, "RFB 003.008\n", 12);
    writeBytes(server, {2, 2, 1}); // Two security types including None (1)
    writeBytes(server, {0, 0, 0, 0}); // SecurityResult OK
    writeBytes(server, {
        static_cast<uint8_t>(width >> 8), static_cast<uint8_t>(width & 0xff),
        static_cast<uint8_t>(height >> 8), static_cast<uint8_t>(height & 0xff),
    });
    uint8_t pixelFormat[16] = {};
    writeAll(server, pixelFormat, sizeof(pixelFormat));
    uint32_t len = static_cast<uint32_t>(name.size());
    writeBytes(server, {
        static_cast<uint8_t>(len >> 24), static_cast<uint8_t>(len >> 16),
        static_cast<uint8_t>(len >> 8), static_cast<uint8_t>(len & 0xff),
    });
    writeAll(server, name.data(), name.size());
}

void verifyHandshakeClientMessages(int server, uint16_t width, uint16_t height) {
    auto ver = readExact(server, 12);
    assert(std::memcmp(ver.data(), "RFB 003.008\n", 12) == 0);
    auto sec = readExact(server, 1);
    assert(sec[0] == 1);
    auto shared = readExact(server, 1);
    assert(shared[0] == 1);
    auto fmt = readExact(server, 20);
    assert(fmt[0] == 0 && fmt[4] == 32 && fmt[5] == 24);
    auto enc = readExact(server, 20);
    assert(enc[0] == 2 && enc[3] == 4);
    auto req = readExact(server, 10);
    assert(req[0] == 3 && req[1] == 0);
    assert(((req[6] << 8) | req[7]) == width);
    assert(((req[8] << 8) | req[9]) == height);
}

void testHandshakeRawPixelsResizeAndInput() {
    SocketPair sp;
    sendHandshake(sp.server, 4, 2, "Ghostty");
    Display d(sp.client);
    d.start();
    assert(d.width() == 4 && d.height() == 2);
    verifyHandshakeClientMessages(sp.server, 4, 2);

    // Raw 2x1 rectangle at (1, 1): alpha byte must be forced to 0xff.
    writeBytes(sp.server, {
        0, 0, 0, 1,           // FramebufferUpdate, 1 rect
        0, 1, 0, 1,           // x=1, y=1
        0, 2, 0, 1,           // w=2, h=1
        0, 0, 0, 0,           // Raw encoding
        0x11, 0x22, 0x33, 0x00,
        0x44, 0x55, 0x66, 0x10,
    });
    assert(d.receive() == true);
    assert(d.data()[1 * 4 + 1] == 0xff332211u);
    assert(d.data()[1 * 4 + 2] == 0xff665544u);
    auto incReq = readExact(sp.server, 10);
    assert(incReq[0] == 3 && incReq[1] == 1); // Incremental update request

    // ExtendedDesktopSize (-308 = 0xfffffecc) enables resize and updates geometry.
    writeBytes(sp.server, {
        0, 0, 0, 1,
        0, 0, 0, 0,
        0, 8, 0, 6,           // new size 8x6
        0xff, 0xff, 0xfe, 0xcc,
        1, 0, 0, 0,           // 1 screen + padding
        0x12, 0x34, 0x56, 0x78, // screen id
        0, 0, 0, 0, 0, 0, 0, 0, // x,y,w,h ignored
        0x00, 0x00, 0x00, 0x05, // flags
    });
    assert(d.receive() == false);
    assert(d.width() == 8 && d.height() == 6);
    auto fullReq = readExact(sp.server, 10);
    assert(fullReq[0] == 3 && fullReq[1] == 0); // Full update after geometry change

    // Resize sends SetDesktopSize (251) once, then ignores duplicates while in flight.
    d.resize(10, 12);
    d.resize(20, 24);
    auto setSize = readExact(sp.server, 24);
    assert(setSize[0] == 251);
    assert(((setSize[2] << 8) | setSize[3]) == 10);
    assert(((setSize[4] << 8) | setSize[5]) == 12);
    assert(setSize[6] == 1);
    assert(setSize[8] == 0x12 && setSize[11] == 0x78);
    assert(setSize[23] == 0x05);

    // Key press with Ctrl+Shift+Alt wraps the key sym in modifier down/up order.
    d.press('a', 1 | 2 | 4);
    auto keys = readExact(sp.server, 8 * 8);
    auto symAt = [&](size_t idx) -> std::pair<bool, uint32_t> {
        size_t off = idx * 8;
        assert(keys[off] == 4);
        uint32_t sym = (uint32_t(keys[off + 4]) << 24) | (uint32_t(keys[off + 5]) << 16) |
                       (uint32_t(keys[off + 6]) << 8) | uint32_t(keys[off + 7]);
        return {keys[off + 1] != 0, sym};
    };
    assert(symAt(0) == std::make_pair(true, 0xffe3u));
    assert(symAt(1) == std::make_pair(true, 0xffe1u));
    assert(symAt(2) == std::make_pair(true, 0xffe9u));
    assert(symAt(3) == std::make_pair(true, uint32_t('a')));
    assert(symAt(4) == std::make_pair(false, uint32_t('a')));
    assert(symAt(5) == std::make_pair(false, 0xffe9u));
    assert(symAt(6) == std::make_pair(false, 0xffe1u));
    assert(symAt(7) == std::make_pair(false, 0xffe3u));

    // Pointer clamps out-of-range coordinates to [0, w-1] x [0, h-1].
    d.pointer(-50, 999, 1);
    auto ptr = readExact(sp.server, 6);
    assert(ptr[0] == 5 && ptr[1] == 1);
    assert(((ptr[2] << 8) | ptr[3]) == 0);
    assert(((ptr[4] << 8) | ptr[5]) == 5);
}

void testNonVisualMessagesAndRejections() {
    {
        SocketPair sp;
        sendHandshake(sp.server, 4, 4, "Ghostty");
        Display d(sp.client);
        d.start();
        verifyHandshakeClientMessages(sp.server, 4, 4);

        // Bell (2) and ServerCutText (3) return false without requesting update.
        writeBytes(sp.server, {2});
        assert(d.receive() == false);
        writeBytes(sp.server, {3, 0, 0, 0, 0, 0, 0, 2, 'o', 'k'});
        assert(d.receive() == false);

        // Cursor pseudo-encoding (-239 = 0xffffff11) is skipped safely.
        writeBytes(sp.server, {
            0, 0, 0, 1,
            0, 0, 0, 0,
            0, 1, 0, 1,
            0xff, 0xff, 0xff, 0x11,
            0, 0, 0, 0, 0, // 4*1 + 1 byte mask
        });
        assert(d.receive() == false);
        (void)readExact(sp.server, 10);

        // Out-of-bounds raw rectangle must throw.
        writeBytes(sp.server, {
            0, 0, 0, 1,
            0, 3, 0, 0,
            0, 2, 0, 1, // x+w = 5 > 4
            0, 0, 0, 0,
        });
        bool threw = false;
        try {
            (void)d.receive();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        assert(threw);
    }

    // Reject unsupported RFB protocol version.
    {
        SocketPair sp;
        writeAll(sp.server, "RFB 003.003\n", 12);
        Display d(sp.client);
        bool threw = false;
        try {
            d.start();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        assert(threw);
    }

    // Reject missing None (1) security type.
    {
        SocketPair sp;
        writeAll(sp.server, "RFB 003.008\n", 12);
        writeBytes(sp.server, {1, 2}); // Only VNCAuth (2), not None (1)
        Display d(sp.client);
        bool threw = false;
        try {
            d.start();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        assert(threw);
    }
}

} // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    testHandshakeRawPixelsResizeAndInput();
    testNonVisualMessagesAndRejections();
    std::puts("guest rfb tests passed");
    return 0;
}

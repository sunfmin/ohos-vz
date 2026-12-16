// Virtual HDI adapter for the pinned Oniro arm64 image. Its audio manager
// looks up card enumeration in the capture library first, even for playback.
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct Port { uint32_t direction, id; char *name; };
struct Adapter { char *name; struct Port *ports; uint32_t count; };

// The HAP-facing audio service owns this AudioHwRenderParam. Only the fields
// used here are named. The image builder checks the entire vendor ABI.
struct Params {
    uint8_t mute, reserved[3];
    float volume;
    uint8_t controls[96];
    int32_t minimum, maximum;
    uint8_t routing[17888 - 112];
    uint32_t format, rate, channels;
    uint8_t attributes[18080 - 17900];
    union {
        struct { const int16_t *pcm; uint64_t frames, bytes; };
        struct { uint8_t lock[40]; int16_t *buffer; uint64_t recorded, size; } input;
    };
};
_Static_assert(offsetof(struct Params, pcm) == 18080, "Oniro HDI layout");
_Static_assert(offsetof(struct Params, input.buffer) == 18120, "Oniro HDI capture layout");

struct Stream { int fd; int64_t next; unsigned silent; };
static atomic_int muted, level = 100;

int AudioGetAllCardInfo(struct Adapter **list, int *count) {
    if (!list || !count) return -1;
    struct Port *out = calloc(2, sizeof *out);
    if (!out) return -1;
    out->direction = 1;
    out->name = strdup("AOP");
    out[1].direction = 2;
    out[1].name = strdup("AIP");
    char *name = strdup("primary");
    if (!*list) *list = calloc(1, sizeof **list);
    if (!*list || !name || !out->name || !out[1].name) {
        free(out->name);
        free(out[1].name);
        free(out);
        free(name);
        return -1;
    }
    **list = (struct Adapter){ name, out, 2 };
    *count = 1;
    return 0;
}

struct Stream *AudioBindService(const char *name) {
    if (!name) return NULL;
    struct Stream *s = calloc(1, sizeof *s);
    if (s) s->fd = -1;
    return s;
}

void AudioCloseService(struct Stream *s) {
    if (s && s->fd >= 0) close(s->fd);
    free(s);
}

static int port(const char *device, int mode) {
    int fd = open(device, mode | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct termios tty;
    if (!tcgetattr(fd, &tty)) {
        cfmakeraw(&tty);
        if (!tcsetattr(fd, TCSANOW, &tty)) return fd;
    }
    close(fd);
    return -1;
}

static void pace(struct Stream *s, int frames) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t now = t.tv_sec * 1000000000LL + t.tv_nsec;
    if (s->next < now - 20000000) s->next = now;
    s->next += frames * 1000000000LL / 44100;
    t.tv_sec = s->next / 1000000000;
    t.tv_nsec = s->next % 1000000000;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR) {}
}

static int play(struct Stream *s, struct Params *p) {
    if (p->format != 2 || p->rate != 44100 || p->channels != 2 ||
        !p->pcm || p->frames != 256 || p->bytes != 1024) return -1;

    // A slow or suspended host must never stall the guest mixer. Packet
    // boundaries let the receiver recover from a partial nonblocking write.
    struct { char head[4]; int16_t samples[512]; char tail[4]; } packet = {"OHVA", {0}, "AVHO"};
    int gain = muted ? 0 : level;
    int nonzero = 0;
    for (unsigned i = 0; i < 512; ++i) {
        packet.samples[i] = (int16_t)(p->pcm[i] * gain / 100);
        nonzero |= packet.samples[i];
    }
    if (nonzero) s->silent = 0;
    if (s->silent < 6) {
        if (!nonzero) ++s->silent;
        if (s->fd < 0) s->fd = port("/dev/hvc2", O_WRONLY);
        if (s->fd >= 0 && write(s->fd, &packet, sizeof packet) < 0 && errno != EAGAIN) {
            close(s->fd);
            s->fd = -1;
        }
    }
    pace(s, 256);
    return 0;
}

int AudioInterfaceLibModeRender(struct Stream *s, struct Params *p, int command) {
    if (!s || !p) return -1;
    switch (command) {
        case 3: return play(s, p); // PCM write
        case 5: s->next = 0; break;
        case 13: case 15: return -1; // No memory-mapped playback.
        case 101: p->volume = (float)level; break;
        case 102: if (p->volume >= 0 && p->volume <= 100) level = (int)p->volume; break;
        case 106: p->mute = muted; break;
        case 107: muted = p->mute != 0; break;
        case 115: p->minimum = 0; p->maximum = 100; break;
        default: break;
    }
    return 0;
}

int AudioInterfaceLibModeCapture(struct Stream *s, struct Params *p, int command) {
    if (!s || !p) return -1;
    if (command == 8 || command == 20) { // Stop or close
        if (s->fd >= 0) {
            write(s->fd, "S", 1);
            close(s->fd);
            s->fd = -1;
        }
        s->next = 0;
    }
    if (command == 115) { p->minimum = 0; p->maximum = 100; }
    if (command == 14 || command == 16) return -1;
    if (command != 4) return 0;
    if (p->format != 2 || p->rate != 44100 || p->channels != 2 || !p->input.buffer) return -1;
    if (s->fd < 0) {
        s->fd = port("/dev/hvc3", O_RDWR);
        if (s->fd >= 0) tcflush(s->fd, TCIFLUSH);
    }
    // A read is a short-lived request, never permission to open the host mic.
    // No input (including a closed Mac switch) produces paced digital silence.
    int16_t mono[512] = {0};
    if (s->fd >= 0) {
        write(s->fd, "R", 1);
        if (read(s->fd, mono, sizeof mono) < 0 && errno != EAGAIN && errno != EINTR) {
            close(s->fd);
            s->fd = -1;
        }
    }
    for (int i = 0; i < 512; ++i)
        p->input.buffer[2*i] = p->input.buffer[2*i + 1] = mono[i];
    p->input.recorded = 512;
    p->input.size = 2048;
    pace(s, 512);
    return 0;
}

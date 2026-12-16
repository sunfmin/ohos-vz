#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __APPLE__
#ifndef TIMER_ABSTIME
#define TIMER_ABSTIME 1
#endif
static int clock_nanosleep(clockid_t clock_id, int flags,
                           const struct timespec *request,
                           struct timespec *remain) {
    (void)clock_id;
    (void)flags;
    (void)request;
    (void)remain;
    return 0;
}
#endif

#include "../../Guest/Audio/adapter.c"

static void test_card_info(void) {
    struct Adapter *list = NULL;
    int count = 0;
    assert(AudioGetAllCardInfo(NULL, &count) == -1);
    assert(AudioGetAllCardInfo(&list, NULL) == -1);
    assert(AudioGetAllCardInfo(&list, &count) == 0);
    assert(count == 1);
    assert(list != NULL);
    assert(strcmp(list->name, "primary") == 0);
    assert(list->count == 2);
    assert(list->ports[0].direction == 1 && strcmp(list->ports[0].name, "AOP") == 0);
    assert(list->ports[1].direction == 2 && strcmp(list->ports[1].name, "AIP") == 0);
    free(list->ports[0].name);
    free(list->ports[1].name);
    free(list->ports);
    free(list->name);
    free(list);
}

static void test_render_controls_and_validation(void) {
    assert(AudioBindService(NULL) == NULL);
    struct Stream *s = AudioBindService("primary");
    assert(s != NULL && s->fd == -1);

    struct Params *p = calloc(1, sizeof *p);
    assert(p != NULL);
    assert(AudioInterfaceLibModeRender(NULL, p, 101) == -1);
    assert(AudioInterfaceLibModeRender(s, NULL, 101) == -1);
    assert(AudioInterfaceLibModeRender(s, p, 13) == -1);
    assert(AudioInterfaceLibModeRender(s, p, 15) == -1);

    assert(AudioInterfaceLibModeRender(s, p, 115) == 0);
    assert(p->minimum == 0 && p->maximum == 100);

    p->volume = 42.0f;
    assert(AudioInterfaceLibModeRender(s, p, 102) == 0);
    p->volume = 0.0f;
    assert(AudioInterfaceLibModeRender(s, p, 101) == 0);
    assert(p->volume == 42.0f);

    // Out-of-range volumes must be ignored.
    p->volume = 150.0f;
    assert(AudioInterfaceLibModeRender(s, p, 102) == 0);
    assert(AudioInterfaceLibModeRender(s, p, 101) == 0);
    assert(p->volume == 42.0f);

    p->mute = 1;
    assert(AudioInterfaceLibModeRender(s, p, 107) == 0);
    p->mute = 0;
    assert(AudioInterfaceLibModeRender(s, p, 106) == 0);
    assert(p->mute == 1);

    // Invalid PCM format/frame counts must fail.
    int16_t pcm[512] = {100, -100};
    p->format = 2;
    p->rate = 44100;
    p->channels = 2;
    p->pcm = pcm;
    p->frames = 128;
    p->bytes = 1024;
    assert(AudioInterfaceLibModeRender(s, p, 3) == -1);

    // Valid PCM frame succeeds offline even without /dev/hvc2.
    p->frames = 256;
    assert(AudioInterfaceLibModeRender(s, p, 3) == 0);

    free(p);
    AudioCloseService(s);
}

static void test_capture_validation_and_offline_silence(void) {
    struct Stream *s = AudioBindService("primary");
    assert(s != NULL);
    struct Params *p = calloc(1, sizeof *p);
    assert(p != NULL);

    assert(AudioInterfaceLibModeCapture(s, p, 14) == -1);
    assert(AudioInterfaceLibModeCapture(s, p, 16) == -1);
    assert(AudioInterfaceLibModeCapture(s, p, 115) == 0);
    assert(p->minimum == 0 && p->maximum == 100);

    // Missing buffer or wrong format must fail.
    p->format = 2;
    p->rate = 44100;
    p->channels = 2;
    p->input.buffer = NULL;
    assert(AudioInterfaceLibModeCapture(s, p, 4) == -1);

    int16_t buf[1024];
    for (int i = 0; i < 1024; ++i) buf[i] = 777;
    p->input.buffer = buf;
    assert(AudioInterfaceLibModeCapture(s, p, 4) == 0);
    assert(p->input.recorded == 512);
    assert(p->input.size == 2048);
    for (int i = 0; i < 1024; ++i) assert(buf[i] == 0);

    assert(AudioInterfaceLibModeCapture(s, p, 8) == 0);
    free(p);
    AudioCloseService(s);
}

int main(void) {
    test_card_info();
    test_render_controls_and_validation();
    test_capture_validation_and_offline_silence();
    puts("guest audio adapter tests passed");
    return 0;
}

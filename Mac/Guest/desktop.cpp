// Bridge the Mac's serial stream to a single contact on the guest touchscreen.
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <time.h>

namespace OHOS::MMI {
class InputManager {
public:
    static InputManager* GetInstance();
    int SetPointerVisible(bool visible, int priority);
    int SetPointerLocation(int x, int y, int displayId);
};
}

static int logicalWidth, logicalHeight;
static void move(int x, int y) {
    if (!logicalWidth || !logicalHeight || x < 0 || x >= 32768 || y < 0 || y >= 32768) return;
    auto* input = OHOS::MMI::InputManager::GetInstance();
    if (!input) return;
    const int px = x * logicalWidth / 32768, py = y * logicalHeight / 32768;
    if (input->SetPointerLocation(px, py, 0) == 0) return;
    // This emulator can retire its mouse after idle time or a mode switch.
    // Bound retries if MMI is temporarily unavailable.
    static time_t retryAfter;
    const time_t now = time(nullptr);
    if (now < retryAfter) return;
    retryAfter = now + 2;
    if (system("uinput -M -m 1 1 >/dev/null") == 0) {
        input->SetPointerVisible(false, 0);
        input->SetPointerLocation(px, py, 0);
    }
}

static int fd, down, id;
static void emit(unsigned short type, unsigned short code, int value) {
    struct input_event e = {.type = type, .code = code, .value = value};
    gettimeofday(&e.time, NULL);
    if (write(fd, &e, sizeof(e)) != sizeof(e)) { perror("event"); exit(1); }
}
static void axis(struct uinput_user_dev *dev, int code, int max) {
    ioctl(fd, UI_SET_ABSBIT, code);
    dev->absmax[code] = max;
}
static void contact(int x, int y, int pressed) {
    if (pressed) {
        if (!down) { emit(EV_KEY, BTN_TOUCH, 1); emit(EV_KEY, BTN_TOOL_FINGER, 1); }
        emit(EV_ABS, ABS_MT_SLOT, 0);
        if (!down) emit(EV_ABS, ABS_MT_TRACKING_ID, ++id & 65535);
        emit(EV_ABS, ABS_MT_POSITION_X, x);
        emit(EV_ABS, ABS_MT_POSITION_Y, y);
        emit(EV_ABS, ABS_X, x);
        emit(EV_ABS, ABS_Y, y);
    } else if (down) {
        emit(EV_ABS, ABS_MT_SLOT, 0);
        emit(EV_ABS, ABS_MT_TRACKING_ID, -1);
        emit(EV_KEY, BTN_TOUCH, 0);
        emit(EV_KEY, BTN_TOOL_FINGER, 0);
    }
    emit(EV_SYN, SYN_REPORT, 0);
    down = pressed;
}
// The development image exports this platform API from libdm.z.so. Link against
// the matching guest library, not a desktop SDK stub.
namespace OHOS::Rosen {
class ScreenManagerAdapter {
public:
    static ScreenManagerAdapter& GetInstance();
    int SetResolution(unsigned long screenId, unsigned width, unsigned height, float density);
};
}

static void resize(int width, int height, int density) {
    if (density < 100 || density > 200) return;
    if (width < 1 || width > 4096 || height < 1 || height > 4096) return;
    auto& screen = OHOS::Rosen::ScreenManagerAdapter::GetInstance();
    int result = screen.SetResolution(0, width, height, density / 100.0f);
    if (!result) { logicalWidth = width; logicalHeight = height; }
    printf("display %d %d %d %d\n", width, height, density, result);
    fflush(stdout);
}

static bool is_dev_desktop_enabled(void) {
    if (access("/data/dev/agent/dev-desktop.disabled", F_OK) == 0) return false;
    FILE* f = fopen("/data/dev/agent/dev-desktop.mode", "r");
    if (!f) return false;
    char buf[16] = {};
    bool enabled = (fgets(buf, sizeof(buf), f) != nullptr) && strncmp(buf, "dev", 3) == 0;
    fclose(f);
    return enabled;
}

static bool is_candidate_desktop_active(void) {
    if (access("/data/dev/agent/desktop-candidate.disabled", F_OK) == 0) return false;
    if (access("/data/dev/agent/desktop-tx.state", F_OK) == 0) return false;
    FILE* f = fopen("/data/dev/agent/desktop-active.bundle", "r");
    if (!f) return false;
    char buf[64] = {};
    bool active = (fgets(buf, sizeof(buf), f) != nullptr) &&
                  strncmp(buf, "com.sunfmin.agent.candidate", 27) == 0;
    fclose(f);
    return active;
}

static void go_home(void) {
    if (is_dev_desktop_enabled()) {
        if (is_candidate_desktop_active()) {
            if (system("aa start -a EntryAbility -b com.sunfmin.agent.candidate -u 100 --ps entry home | grep -q 'start ability successfully'") == 0) {
                return;
            }
            // Independent automatic fallback if candidate launch fails: never trap on broken candidate.
            system("/data/tools/ohdesktop recover --reason launch_failed >/dev/null 2>&1 || true");
        }
        if (system("aa start -a EntryAbility -b com.sunfmin.agent -u 100 --ps entry home | grep -q 'start ability successfully'") == 0) {
            return;
        }
    }
    system("aa start -a EntryAbility -b com.sunfmin.desktop -u 100 | grep -q 'start ability successfully' || uitest uiInput keyEvent Home");
}

int main(void) {
    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { perror("uinput"); return 1; }
    struct uinput_user_dev dev = {
        .name = "OHVZ Touchscreen",
        .id = {.bustype = BUS_USB, .vendor = 0x1af4, .product = 0x1052, .version = 1}
    };
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_FINGER);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    axis(&dev, ABS_MT_SLOT, 9);
    axis(&dev, ABS_MT_TRACKING_ID, 65535);
    axis(&dev, ABS_MT_POSITION_X, 32767);
    axis(&dev, ABS_MT_POSITION_Y, 32767);
    axis(&dev, ABS_X, 32767);
    axis(&dev, ABS_Y, 32767);
    if (write(fd, &dev, sizeof(dev)) != sizeof(dev) || ioctl(fd, UI_DEV_CREATE) < 0) {
        perror("UI_DEV_CREATE"); return 1;
    }
    int queue = open("/dev/ohvz-input", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (queue < 0) { perror("input"); return 1; }
    FILE* stream = fdopen(queue, "r");
    if (!stream) { perror("fdopen"); return 1; }
    // Initialize the emulator mouse before MMI accepts absolute locations.
    if (system("uinput -M -m 1 1 >/dev/null") != 0) return 1;
    // AppKit draws the arrow immediately. Suppress the duplicate in the scanout.
    auto* input = OHOS::MMI::InputManager::GetInstance();
    if (input) input->SetPointerVisible(false, 0);
    puts("OHVZ_TOUCH_READY");
    fflush(stdout);
    char line[128];
    while (fgets(line, sizeof(line), stream)) {
        int x, y, density = 100;
        if (sscanf(line, "P %d %d", &x, &y) == 2 && x >= 0 && x <= 32767 && y >= 0 && y <= 32767) {
            contact(x, y, 1);
        } else if (sscanf(line, "M %d %d", &x, &y) == 2) {
            move(x, y);
        } else if (line[0] == 'U') {
            contact(0, 0, 0);
        } else if (sscanf(line, "R %d %d %d", &x, &y, &density) >= 2) {
            contact(0, 0, 0);
            resize(x, y, density);
        } else if (line[0] == 'H') {
            go_home();
        } else if (line[0] == 'G') {
            system("aa start -a EntryAbility -b com.sunfmin.ghostty -u 100");
        } else if (line[0] == 'C') {
            system("/data/tools/ohcapture trigger --source shortcut >/dev/null 2>&1 &");
        } else if (line[0] == 'Q') break;
    }
    contact(0, 0, 0);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    fclose(stream);
    return 0;
}

// Minimal static ARM64 OpenHarmony init launcher for autonomous dev services.
// Installed at /vendor/bin/ohdev-boot and invoked once on bootevent.boot.completed=true.
// Exits 0 quietly when the /data/dev runtime is absent or uninstalled.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *kBootd = "/data/dev/runtime/bin/ohdev-bootd";

int main(void) {
    struct stat st;
    if (lstat(kBootd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0) {
        return 0;
    }
    if (access(kBootd, X_OK) != 0) {
        return 0;
    }
    setenv("PATH", "/system/bin:/vendor/bin:/bin:/sbin", 1);
    const char *sh = (access("/system/bin/sh", X_OK) == 0) ? "/system/bin/sh" : "/bin/sh";
    execl(sh, "sh", kBootd, "supervise", (char *)NULL);
    fprintf(stderr, "ohdev-boot: exec %s %s failed: %d\n", sh, kBootd, errno);
    return 1;
}

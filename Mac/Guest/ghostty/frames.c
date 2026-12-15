#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdint.h>
#include <time.h>
extern void *XOpenDisplay(const char *);
extern unsigned long XDefaultRootWindow(void *);
extern int XDefaultScreen(void *);
extern void *XDefaultVisual(void *,int);
extern unsigned long XDefaultColormap(void *,int);
extern void imlib_context_set_display(void *);
extern void imlib_context_set_drawable(unsigned long);
extern void imlib_context_set_visual(void *);
extern void imlib_context_set_colormap(unsigned long);
extern void imlib_context_set_image(void *);
extern void *imlib_create_image_from_drawable(unsigned long,int,int,int,int,char);
extern uint32_t *imlib_image_get_data_for_reading_only(void);
extern void imlib_free_image(void);
extern void imlib_save_image(const char *);
#define DIR "/oh/data/app/el2/100/base/com.sunfmin.ghostty/haps/entry/files"
static void input(void) {
    char b[8193];
    int fd = open("key", O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    int n = read(fd, b, sizeof(b)-1);
    close(fd);
    unlink("key");
    if (n < 1) return;
    b[n] = 0;
    if (b[0] == ':') {
        FILE *f = popen("xclip -in -selection clipboard -loops 1 >/dev/null 2>&1", "w");
        if (!f) return;
        fwrite(b+1,1,n-1,f);
        pclose(f);
        usleep(40000);
        system("xdotool key --clearmodifiers ctrl+shift+v");
        usleep(240000);
        system("xdotool key Return");
    } else {
        const char *keys[]={"Escape","Tab","Up","Down","Left","Right","Return","BackSpace","ctrl+c","ctrl+l",0};
        for(int i=0; keys[i];++i) if(!strcmp(keys[i],b)){
            char cmd[80];
            snprintf(cmd,sizeof(cmd),"xdotool key %s",keys[i]);
            system(cmd);
            break;
        }
    }
}
static void publish(uid_t uid) {
    imlib_save_image("/root/view.png");
    FILE *f=fopen("/root/view.png","rb");
    if (!f) return;
    char tmp[]=".view-XXXXXX";
    int fd=mkstemp(tmp);
    if (fd>=0) {
        int ok=1;
        char block[65536];
        size_t n;
        while ((n=fread(block,1,sizeof(block),f)))
            if (write(fd,block,n)!=(ssize_t)n) { ok=0; break; }
        if (fchown(fd,uid,uid)) ok=0;
        close(fd);
        if (ok) rename(tmp,"frame.png"); else unlink(tmp);
    }
    fclose(f);
}
int main(void) {
    void *d=XOpenDisplay(NULL);
    if (!d) return 2;
    int s=XDefaultScreen(d);
    imlib_context_set_display(d);
    imlib_context_set_visual(XDefaultVisual(d,s));
    imlib_context_set_colormap(XDefaultColormap(d,s));
    imlib_context_set_drawable(XDefaultRootWindow(d));
    static uint32_t prior[720*1080];
    while (chdir(DIR)) sleep(1);
    struct stat dir,h;
    if(stat(".",&dir))return 3;
    for (;;) {
        if(stat("visible",&h) || time(NULL)-h.st_mtime > 3){usleep(300000);continue;}
        input();
        void *image=imlib_create_image_from_drawable(0,0,0,720,1080,0);
        if(!image) return 4;
        imlib_context_set_image(image);
        uint32_t *p=imlib_image_get_data_for_reading_only();
        if (p && (memcmp(p,prior,sizeof(prior)) || access("frame.png",F_OK))) {
            memcpy(prior,p,sizeof(prior));
            publish(dir.st_uid);
        }
        imlib_free_image();
        usleep(115000);
    }
}

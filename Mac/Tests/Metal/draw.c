#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + (double)t.tv_nsec * 1e-9;
}
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <sys/mman.h>
#define CHECK(expr)                                                                                    \
    do {                                                                                               \
        if (!(expr)) {                                                                                 \
            printf("FAIL %s egl=%x\n", #expr, eglGetError());                                          \
            return 2;                                                                                  \
        }                                                                                              \
    } while (0)
int main(int argc, char **argv) {
    setbuf(stdout, NULL);
#ifdef __APPLE__
    typedef EGLDisplay (*Platform)(unsigned, void *, const EGLint *);
    Platform platform = (Platform)eglGetProcAddress("eglGetPlatformDisplayEXT");
    const EGLint metal[] = {0x3203, 0x3489, EGL_NONE};
    CHECK(platform);
    EGLDisplay d = platform(0x3202, NULL, metal);
#else
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#endif
    EGLint major, minor, count;
    CHECK(eglInitialize(d, &major, &minor));
    const EGLint c[] = {EGL_SURFACE_TYPE,
                        EGL_PBUFFER_BIT,
                        EGL_RENDERABLE_TYPE,
                        EGL_OPENGL_ES2_BIT,
                        EGL_RED_SIZE,
                        8,
                        EGL_GREEN_SIZE,
                        8,
                        EGL_BLUE_SIZE,
                        8,
                        EGL_ALPHA_SIZE,
                        8,
                        EGL_NONE};
    EGLConfig cfg;
    CHECK(eglChooseConfig(d, c, &cfg, 1, &count) && count > 0);
    const EGLint size[] = {EGL_WIDTH, 1024, EGL_HEIGHT, 1024, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(d, cfg, size);
    CHECK(s != EGL_NO_SURFACE);
    const EGLint v[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = eglCreateContext(d, cfg, EGL_NO_CONTEXT, v);
    CHECK(ctx != EGL_NO_CONTEXT);
    CHECK(eglMakeCurrent(d, s, s, ctx));
    printf("RENDERER %s\n", glGetString(GL_RENDERER));
    const char *vs =
        "attribute vec2 a; varying vec2 uv; void main(){gl_Position=vec4(a,0.0,1.0);uv=a;}";
    const char *fs = "precision highp float;varying vec2 uv;uniform float t;void main(){vec2 "
                     "a=uv;for(int i=0;i<24;i++){a=sin(a.yx * 0.91 + a * 0.07 + "
                     "t);}gl_FragColor=vec4(a*0.5+0.5,uv.y*0.5+0.5,1.);}";
    GLuint p = glCreateProgram(), vsh = glCreateShader(GL_VERTEX_SHADER),
           fsh = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vsh, 1, &vs, NULL);
    glShaderSource(fsh, 1, &fs, NULL);
    glCompileShader(vsh);
    glCompileShader(fsh);
    glAttachShader(p, vsh);
    glAttachShader(p, fsh);
    glBindAttribLocation(p, 0, "a");
    glLinkProgram(p);
    glUseProgram(p);
    const GLfloat vtx[] = {-1, -1, 3, -1, -1, 3};
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, vtx);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    CHECK(linked);
    GLint t = glGetUniformLocation(p, "t");
    CHECK(t >= 0);
    glViewport(0, 0, 1024, 1024);
    glEnable(GL_BLEND);
    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
    glBlendColor(0, 0, 0, .6f);
    int runs = argc == 2 && !strcmp(argv[1], "--software") ? 5 : 25;
    for (int r = 0; r < runs; r++) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glFinish();
        double start = now();
        for (int i = 0; i < 128; i++) {
            glUniform1f(t, ((i % 32) - 14) * .002f);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glFinish();
        double ms = (now() - start) * 1000;
        GLubyte a[4], b[4];
        glReadPixels(120, 880, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
        glReadPixels(512, 512, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
        CHECK(glGetError() == GL_NO_ERROR);
        printf("GPU %.3f %d,%d,%d %d,%d,%d\n", ms, a[0], a[1], a[2], b[0], b[1], b[2]);
    }
    return 0;
}

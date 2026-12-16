#include "Renderer.h"
#include <ctype.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The macOS virglrenderer bottle imports epoxy function pointer slots.
// Resolve them against the same ANGLE display that owns the scanout context.
#define ENTRY(name) void *epoxy_##name;
#include "entries.inc"
#undef ENTRY
static void *egl, *gles, *display, *config, *cur;
static void *(*getproc)(const char *);
static void *(*getdisplay)(unsigned, void *, const int *);
static int (*init)(void *, int *, int *), (*choose)(void *, const int *, void **, int, int *),
    (*use)(void *, void *, void *, void *), (*destroy)(void *, void *);
static void *(*create)(void *, void *, void *, const int *);
static unsigned (*err)(void);
static const char *(*glstr)(unsigned);
static void (*finish)(void);
bool epoxy_is_desktop_gl(void) { return false; }
int epoxy_gl_version(void) {
    const char *s = glstr(0x1f02);
    int a = 0, b = 0;
    if (s)
        sscanf(s, "OpenGL ES %d.%d", &a, &b);
    return 10 * a + b;
}
bool epoxy_has_gl_extension(const char *s) {
    const char *ext = glstr(0x1f03);
    size_t n = strlen(s);
    if (!ext || !n)
        return false;
    for (const char *p = ext; (p = strstr(p, s)); p += n)
        if ((p == ext || p[-1] == ' ') && (!p[n] || p[n] == ' '))
            return true;
    return false;
}
static void *make(void *c, int i, struct virgl_renderer_gl_ctx_param *param) {
    int attr[] = {0x3098, 3, 0x3038};
    void *ctx = create(display, config, param->shared ? cur : NULL, attr);
    if (!ctx)
        fprintf(stderr, "create error %x\n", err());
    return ctx;
}
static int bindctx(void *c, int i, void *ctx) {
    if (use(display, NULL, NULL, ctx)) {
        cur = ctx;
        return 0;
    }
    fprintf(stderr, "make error %x\n", err());
    return -1;
}
static void del(void *c, void *ctx) {
    if (ctx == cur)
        bindctx(c, 0, NULL);
    destroy(display, ctx);
}
static void fence(void *c, uint32_t id) {}
static struct virgl_renderer_callbacks cb = {.version = 1,
                                             .write_fence = fence,
                                             .create_gl_context = make,
                                             .destroy_gl_context = del,
                                             .make_current = bindctx};
static void depthRange(double a, double b) { ((void (*)(float, float))getproc("glDepthRangef"))(a, b); }
static void clearDepth(double a) { ((void (*)(float))getproc("glClearDepthf"))(a); }
static void (*sampler_i)(unsigned, unsigned, int);
static void sampler_wrap(unsigned sampler, unsigned param, int value) {
    enum { WRAP_S = 0x2802, WRAP_T = 0x2803, WRAP_R = 0x8072, BORDER = 0x812d, EDGE = 0x812f };
    // A desktop border wrap on ES 3.0 poisons the whole compositor context.
    // Approximate the border with the edge texel only on backends without it.
    if (value == BORDER && (param == WRAP_S || param == WRAP_T || param == WRAP_R)
        && epoxy_gl_version() < 32 && !epoxy_has_gl_extension("GL_EXT_texture_border_clamp")
        && !epoxy_has_gl_extension("GL_OES_texture_border_clamp"))
        value = EDGE;
    sampler_i(sampler, param, value);
}
typedef void (*shader_source)(unsigned, int, const char *const *, const int *);
// GLES requires the vertex shader input type to agree with glVertexAttribIPointer.
// Virgl's desktop convention transports uint attributes as bit patterns in a
// float vec4. ANGLE cannot preserve those values on Metal. Re-type only inputs
// whose uses are all bitcasts. This also covers Skia's glyph atlas coordinates.
static void fix_attributes(char *source) {
    for (unsigned i = 0; i < 16; i++) {
        char decl[48], token[32], typed[48];
        snprintf(token, sizeof token, "in_%u", i);
        snprintf(decl, sizeof decl, "in vec4 %s;", token);
        char *entry = strstr(source, decl);
        if (!entry)
            continue;
        char *start = entry + strlen(decl);
        const char cast[] = "floatBitsToUint(";
        const size_t len = sizeof(cast) - 1;
        bool uses = false, compatible = true;
        for (char *p = start; (p = strstr(p, token)); p += strlen(token)) {
            if (isdigit((unsigned char)p[strlen(token)]))
                continue;
            if ((size_t)(p - start) < len || memcmp(p - len, cast, len)) {
                compatible = false;
                break;
            }
            uses = true;
        }
        if (!uses || !compatible)
            continue;
        for (char *p = start; (p = strstr(p, token)); p += strlen(token)) {
            if (isdigit((unsigned char)p[strlen(token)]))
                continue;
            memset(p - len, ' ', len);
            memcpy(p - len, "uvec4(", 6);
        }
        snprintf(typed, sizeof typed, "in uvec4 %s;", token);
        memmove(start + 1, start, strlen(start) + 1);
        memcpy(entry, typed, strlen(typed));
    }
}
static void shader(unsigned id, int n, const char *const *src, const int *lengths) {
    shader_source fn = (shader_source)getproc("glShaderSource");
    if (n <= 0 || n > 256 || !src) {
        fn(id, n, src, lengths);
        return;
    }
    size_t sizes[256], total = 0;
    for (int i = 0; i < n; i++) {
        sizes[i] = !lengths || lengths[i] < 0 ? strlen(src[i]) : (size_t)lengths[i];
        if (sizes[i] > 16777216 - total) {
            fn(id, n, src, lengths);
            return;
        }
        total += sizes[i];
    }
    char *data = malloc(total + 17);
    if (!data) {
        fn(id, n, src, lengths);
        return;
    }
    char *cursor = data;
    for (int i = 0; i < n; i++) {
        memcpy(cursor, src[i], sizes[i]);
        cursor += sizes[i];
    }
    *cursor = 0;
    // Only the basic virgl copy shader is compatible with ES 3.0.
    static const char from[] = "#version 310 es\n// Blitter";
    if (!strncmp(data, from, sizeof(from) - 1))
        data[10] = '0';
    if (strstr(data, "floatBitsToUint(in_"))
        fix_attributes(data);
    const char *fixed = data;
    fn(id, 1, &fixed, NULL);
    free(data);
}
typedef void (*draw_arrays)(unsigned, int, int, int);
static draw_arrays draw;
static void draw_strip(unsigned mode, int first, int count, int instances);
static void *resolve(const char *name) {
    if (!strcmp(name, "glSamplerParameteri")) {
        sampler_i = getproc(name);
        return sampler_i ? sampler_wrap : NULL;
    }
    if (!strcmp(name, "glDrawArraysInstancedARB")) {
        draw = getproc("glDrawArraysInstanced");
        if (draw)
            return draw_strip;
    }
    if (!strcmp(name, "glShaderSource"))
        return shader;
    void *p = getproc(name);
    if (p)
        return p;
    if (strcmp(name, "glDepthRange") == 0)
        return depthRange;
    if (strcmp(name, "glClearDepth") == 0)
        return clearDepth;
    char base[128], buf[160];
    snprintf(base, sizeof base, "%s", name);
    const char *suffix[] = {"ARB", "OES", "EXT", "NV", "ANGLE", "KHR", ""};
    for (int i = 0; i < 6; i++) {
        size_t l = strlen(base), n = strlen(suffix[i]);
        if (l > n && !strcmp(base + l - n, suffix[i])) {
            base[l - n] = 0;
            break;
        }
    }
    for (int i = 6; i >= 0; i--) {
        snprintf(buf, sizeof buf, "%s%s", base, suffix[i]);
        p = getproc(buf);
        if (p)
            return p;
    }
    return NULL;
}
#define ENTRY(name)                                                                                    \
    static uintptr_t missing_##name(void) {                                                            \
        static bool warned;                                                                            \
        if (!warned)                                                                                   \
            fprintf(stderr, "unsupported GL function %s\n", #name);                                    \
        warned = true;                                                                                 \
        return 0;                                                                                      \
    }
#include "entries.inc"
#undef ENTRY
int ov_init(const char *path) {
    char p[4096];
    snprintf(p, sizeof p, "%s/libGLESv2.dylib", path);
    gles = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!gles) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    snprintf(p, sizeof p, "%s/libEGL.dylib", path);
    egl = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!egl) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    getproc = dlsym(egl, "eglGetProcAddress");
    if (!getproc)
        return 3;
#define LOAD(var, fn)                                                                                  \
    if (!(var = getproc(#fn))) {                                                                       \
        fprintf(stderr, "No " #fn "\n");                                                               \
        return 4;                                                                                      \
    }
    LOAD(getdisplay, eglGetPlatformDisplayEXT);
    LOAD(init, eglInitialize);
    LOAD(choose, eglChooseConfig);
    LOAD(create, eglCreateContext);
    LOAD(use, eglMakeCurrent);
    LOAD(destroy, eglDestroyContext);
    LOAD(err, eglGetError);
    LOAD(glstr, glGetString);
    LOAD(finish, glFinish);
    int da[] = {0x3203, 0x3489, 0x3038};
    display = getdisplay(0x3202, NULL, da);
    if (!display || !init(display, NULL, NULL)) {
        fprintf(stderr, "EGL initialize: %x\n", err());
        return 5;
    }
    int ca[] = {0x3033, 5, 0x3040, 0x40, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038}, count;
    if (!choose(display, ca, &config, 1, &count) || !count)
        return 6;
#define ENTRY(name)                                                                                    \
    epoxy_##name = resolve(#name);                                                                     \
    if (!epoxy_##name)                                                                                 \
        epoxy_##name = missing_##name;
#include "entries.inc"
#undef ENTRY
    int ret = virgl_renderer_init(&cb, VIRGL_RENDERER_USE_GLES, &cb);
    if (ret)
        return ret;
    virgl_renderer_force_ctx_0();
    fprintf(stderr, "renderer: %s\nversion: %s\n", glstr(0x1f01), glstr(0x1f02));
    return 0;
}

struct virgl_box {
    uint32_t x, y, z, w, h, d;
};
static int submit(uint32_t *commands, uint32_t context, unsigned count);
void ov_sync(void) {
    if (cur)
        finish();
}
int ov_execute(uint32_t *w, int count) {
    if (count < 6)
        return -1;
    uint32_t ctx = w[4], type = w[0];
    if (count < 8 && type != 0x201)
        return -1;
    switch (type) {
    case 0x101:
    case 0x204: {
        struct virgl_renderer_resource_create_args args;
        if (type == 0x101) {
            if (count < 10)
                return -1;
            args = (struct virgl_renderer_resource_create_args){.handle = w[6],
                                                                .target = 2,
                                                                .format = w[7],
                                                                .bind = 2 | 8 | VIRGL_RES_BIND_SCANOUT,
                                                                .width = w[8],
                                                                .height = w[9],
                                                                .depth = 1,
                                                                .array_size = 1,
                                                                .flags = 1};
        } else {
            if (count < 18 || sizeof(args) > 12 * sizeof(*w))
                return -1;
            memcpy(&args, w + 6, sizeof(args));
        }
        return virgl_renderer_resource_create(&args, NULL, 0);
    }
    case 0x102:
        ov_invalidate_scale(w[6]);
        virgl_renderer_resource_unref(w[6]);
        return 0;
    case 0x105: {
        if (count < 14)
            return -1;
        struct virgl_box box = {w[6], w[7], 0, w[8], w[9], 1};
        return virgl_renderer_transfer_write_iov(w[12], 0, 0, 0, 0, &box,
                                                 w[10] + ((uint64_t)w[11] << 32), NULL, 0);
    }
    case 0x200: {
        if (count < 24 || w[6] > 64 || !ctx)
            return -1;
        return virgl_renderer_context_create_with_flags(ctx, w[7] ? w[7] : 1, w[6], (char *)(w + 8));
    }
    case 0x201:
        virgl_renderer_context_destroy(ctx);
        return 0;
    case 0x202:
        virgl_renderer_ctx_attach_resource(ctx, w[6]);
        return 0;
    case 0x203:
        virgl_renderer_ctx_detach_resource(ctx, w[6]);
        return 0;
    case 0x205:
    case 0x206: {
        if (count < 18)
            return -1;
        struct virgl_box box;
        memcpy(&box, w + 6, sizeof box);
        uint64_t off = w[12] + ((uint64_t)w[13] << 32);
        if (type == 0x205) {
            ov_invalidate_scale(w[14]);
            return virgl_renderer_transfer_write_iov(w[14], ctx, w[15], w[16], w[17], &box, off, NULL,
                                                     0);
        }
        return virgl_renderer_transfer_read_iov(w[14], ctx, w[15], w[16], w[17], &box, off, NULL, 0);
    }
    case 0x207:
        if (w[6] % 4 || w[6] / 4 != (uint32_t)(count - 8))
            return -1;
        return submit(w + 8, ctx, w[6] / 4);
    default:
        return -1;
    }
}
// The scanout context shares textures but no GL state with the guest.
// All callbacks, including EGL swaps, run on the VZ device's main queue.
static void *window, *screen;
static unsigned readFBO;
typedef void (*bind_fb)(unsigned, unsigned);
typedef void (*attach_texture)(unsigned, unsigned, unsigned, unsigned, int);
typedef void (*blit)(int, int, int, int, int, int, int, int, unsigned, unsigned);
typedef unsigned (*check_fb)(unsigned);
typedef unsigned (*swap_buffers)(void *, void *);
typedef unsigned (*query_surface)(void *, void *, int, int *);
static bind_fb bind;
static attach_texture attach;
static blit copy;
static check_fb check;
static swap_buffers swap;
static query_surface query;

// KMS keeps its boot mode. Repeat only the compositor's final full-screen
// draw into a window-sized attachment, preserving its shader, transform and
// colour conversion. The guest framebuffer and normal scanout stay intact.
static struct {
    unsigned target, attachment, sampler, width, height, boot_w, boot_h;
    bool ready;
} scale;
static unsigned output_texture, output_width, output_height;

static int submit(uint32_t *commands, uint32_t context, unsigned count) {
    int rc = virgl_renderer_submit_cmd(commands, context, count);
    if (!scale.ready || rc)
        ov_cancel_scale();
    return rc;
}

void ov_cancel_scale(void) {
    scale.target = 0;
    scale.ready = false;
}

void ov_invalidate_scale(uint32_t id) {
    if (scale.target == id)
        ov_cancel_scale();
}

void ov_prepare_scale(uint32_t source, uint32_t target, uint32_t boot_w, uint32_t boot_h,
                      uint32_t width, uint32_t height) {
    struct virgl_renderer_resource_info src = {0}, dst = {0};
    if (!target || !width || !height || width > 4096 || height > 4096 ||
        virgl_renderer_resource_get_info(source, &src) ||
        virgl_renderer_resource_get_info(target, &dst) || !src.tex_id || !dst.tex_id ||
        src.width != width || src.height != height ||
        dst.width != ((boot_w + 63) & ~63u) || dst.height != ((boot_h + 63) & ~63u))
        return;
    scale = (typeof(scale)){target, dst.tex_id, src.tex_id, width, height, boot_w, boot_h, false};
}

static void draw_strip(unsigned mode, int first, int count, int instances) {
    draw(mode, first, count, instances);
    if (!scale.target || scale.ready || mode != 5 || first || count != 4 || instances != 1)
        return;

    void (*get)(unsigned, int *) = getproc("glGetIntegerv");
    unsigned char (*enabled)(unsigned) = getproc("glIsEnabled");
    void (*viewport)(int, int, int, int) = getproc("glViewport");
    int view[4], fb, sampler, attachment, mask[4];
    get(0x0ba2, view); // VIEWPORT
    get(0x8ca6, &fb); // DRAW_FRAMEBUFFER_BINDING
    get(0x8069, &sampler);
    get(0x0c23, mask); // COLOR_WRITEMASK
    if (!mask[0] || !mask[1] || !mask[2] || !mask[3] ||
        !fb || sampler != scale.sampler || view[0] || view[1] ||
        view[2] != scale.boot_w || view[3] != scale.boot_h ||
        enabled(0x0c11) || enabled(0x0b71) || enabled(0x0b90))
        return;
    const unsigned draw_fb = 0x8ca9, color = 0x8ce0, texture = 0x0de1;
    ((void (*)(unsigned, unsigned, unsigned, int *))getproc("glGetFramebufferAttachmentParameteriv"))(
        draw_fb, color, 0x8cd1, &attachment);
    if (attachment != scale.attachment)
        return;

    if (output_width != scale.width || output_height != scale.height) {
        bind_fb bind_texture = getproc("glBindTexture");
        if (!output_texture)
            ((void (*)(int, unsigned *))getproc("glGenTextures"))(1, &output_texture);
        if (!output_texture)
            return;
        bind_texture(texture, output_texture);
        typedef void (*allocate)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
        ((allocate)getproc("glTexImage2D"))(texture, 0, 0x8058, scale.width, scale.height, 0,
                                          0x1908, 0x1401, NULL);
        bind_texture(texture, sampler);
        output_width = scale.width;
        output_height = scale.height;
    }
    // Framebuffer names are local to each renderer context. Only the texture
    // is shared with the EGL presentation context.
    unsigned temp = 0;
    ((void (*)(int, unsigned *))getproc("glGenFramebuffers"))(1, &temp);
    if (!temp)
        return;
    bind(draw_fb, temp);
    attach(draw_fb, color, texture, output_texture, 0);
    if (check(draw_fb) == 0x8cd5) {
        const float black[] = {0, 0, 0, 1};
        ((void (*)(unsigned, int, const float *))getproc("glClearBufferfv"))(0x1800, 0, black);
        viewport(0, 0, scale.width, scale.height);
        draw(mode, first, count, instances);
        viewport(0, 0, view[2], view[3]);
        scale.ready = true;
    }
    bind(draw_fb, fb);
    ((void (*)(int, const unsigned *))getproc("glDeleteFramebuffers"))(1, &temp);
}

int ov_window(void *layer) {
    typedef void *(*win_fn)(void *, void *, void *, const int *);
    win_fn make_window = getproc("eglCreateWindowSurface");
    bind = getproc("glBindFramebuffer");
    attach = getproc("glFramebufferTexture2D");
    check = getproc("glCheckFramebufferStatus");
    copy = getproc("glBlitFramebuffer");
    swap = getproc("eglSwapBuffers");
    query = getproc("eglQuerySurface");
    if (!make_window || !bind || !attach || !check || !copy || !swap || !query)
        return -1;
    window = make_window(display, config, layer, NULL);
    if (!window)
        return err();
    return 0;
}
void ov_reset(void) {
    ov_cancel_scale();
    if (cur && output_texture)
        ((void (*)(int, const unsigned *))getproc("glDeleteTextures"))(1, &output_texture);
    output_texture = output_width = output_height = 0;
    if (screen)
        destroy(display, screen);
    screen = NULL;
    virgl_renderer_reset();
}
static int init_screen(void) {
    virgl_renderer_force_ctx_0();
    if (!cur)
        return -3;
    int attr[] = {0x3098, 3, 0x3038};
    screen = create(display, config, cur, attr);
    if (!screen || !use(display, window, window, screen))
        return err();
    ((void (*)(int, unsigned *))getproc("glGenFramebuffers"))(1, &readFBO);
    ((unsigned (*)(void *, int))getproc("eglSwapInterval"))(display, 1);
    return use(display, NULL, NULL, cur) ? 0 : err();
}
int ov_present(uint32_t id, uint32_t width, uint32_t height) {
    struct virgl_renderer_resource_info info = {0};
    if (!window || !width || !height || virgl_renderer_resource_get_info(id, &info) ||
        info.width < width || info.height < height || !info.tex_id)
        return -1;
    if (!screen) {
        int rc = init_screen();
        if (rc)
            return rc;
    }
    if (!use(display, window, window, screen))
        return err();
    int w = 0, h = 0;
    query(display, window, 0x3057, &w);
    query(display, window, 0x3056, &h);
    if (scale.ready && id == scale.target && info.tex_id == scale.attachment &&
        width == scale.boot_w && height == scale.boot_h && w == scale.width && h == scale.height) {
        info.tex_id = output_texture;
        width = output_width;
        height = output_height;
    }
    ov_cancel_scale();
    bind(0x8ca8, readFBO);
    attach(0x8ca8, 0x8ce0, 0xde1, info.tex_id, 0);
    int rc = -2;
    if (w > 0 && h > 0 && check(0x8ca8) == 0x8cd5) {
        ((void (*)(int, int, int, int))getproc("glViewport"))(0, 0, w, h);
        ((void (*)(unsigned))getproc("glDisable"))(0x0c11);
        // KMS row zero is at the top. Crop off the DRM allocation padding.
        copy(0, 0, width, height, 0, h, w, 0, 0x4000, 0x2601);
        rc = swap(display, window) ? 0 : err();
    }
    attach(0x8ca8, 0x8ce0, 0xde1, 0, 0);
    if (!use(display, NULL, NULL, cur))
        return err();
    return rc;
}
// Oniro exports CPU-filled native RGBA buffers as DRM dumb allocations.
// A sampler may import one without a TRANSFER_TO_HOST_2D. Upload in the
// presentation context to preserve the renderer context's texture bindings.
int ov_upload(uint32_t id, const struct iovec *pages, size_t count) {
    struct virgl_renderer_resource_info info = {0};
    if (!count || virgl_renderer_resource_get_info(id, &info) || !info.tex_id || !info.width ||
        !info.height || info.width > 8192 || info.height > 8192)
        return -1;
    size_t bytes = (size_t)info.width * info.height * 4;
    void *staging = NULL;
    const void *pixels = pages[0].iov_base;
    if (pages[0].iov_len < bytes) {
        staging = malloc(bytes);
        if (!staging)
            return -1;
        size_t filled = 0;
        for (size_t i = 0; i < count && filled < bytes; i++) {
            size_t size = pages[i].iov_len;
            if (size > bytes - filled)
                size = bytes - filled;
            memcpy((char *)staging + filled, pages[i].iov_base, size);
            filled += size;
        }
        if (filled != bytes) {
            free(staging);
            return -1;
        }
        pixels = staging;
    }
    if (!screen && init_screen()) {
        free(staging);
        return -1;
    }
    if (!use(display, NULL, NULL, screen)) {
        free(staging);
        return -1;
    }
    typedef void (*update_texture)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
    bind_fb bind_texture = getproc("glBindTexture");
    update_texture update = getproc("glTexSubImage2D");
    bind_texture(0xde1, info.tex_id);
    update(0xde1, 0, 0, 0, info.width, info.height, 0x1908, 0x1401, pixels);
    bind_texture(0xde1, 0);
    unsigned result = ((unsigned (*)(void))getproc("glGetError"))();
    free(staging);
    return use(display, NULL, NULL, cur) ? result : err();
}

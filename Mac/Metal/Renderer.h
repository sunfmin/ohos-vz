#include <stdint.h>
#include <sys/uio.h>
#include <virglrenderer.h>
int ov_init(const char *angle);
int ov_window(void *layer);
int ov_present(uint32_t id, uint32_t width, uint32_t height);
int ov_execute(uint32_t *words, int count);
void ov_sync(void);
void ov_reset(void);
void ov_cancel_scale(void);
void ov_invalidate_scale(uint32_t id);
void ov_prepare_scale(uint32_t source, uint32_t target, uint32_t boot_w, uint32_t boot_h,
                      uint32_t width, uint32_t height);
int ov_upload(uint32_t id, const struct iovec *pages, size_t count);

#include <stdint.h>
#include <sys/uio.h>
#include <virglrenderer.h>
int ov_init(const char *angle);
int ov_window(void *layer);
int ov_present(uint32_t id, uint32_t width, uint32_t height);
int ov_execute(uint32_t *words, int count);
void ov_sync(void);
void ov_reset(void);
int ov_upload(uint32_t id, const struct iovec *pages, size_t count);

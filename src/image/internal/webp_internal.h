#ifndef CAPY_CODECS_WEBP_INTERNAL_H
#define CAPY_CODECS_WEBP_INTERNAL_H

#include "../capy_image.h"

struct vp8l_br {
  const uint8_t *data;
  size_t size;
  size_t pos;
  uint64_t buf;
  int bits;
  int err;
};

static inline uint16_t wp_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t wp_u32le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wp_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static inline uint8_t wp_clip8(int v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static inline void *wp_alloc(const struct capy_image_allocator *a, size_t n) {
  if (!a || !a->alloc || n == 0u) return 0;
  return a->alloc(n, a->user_data);
}

static inline void wp_free(const struct capy_image_allocator *a, void *p) {
  if (a && a->free && p) a->free(p, a->user_data);
}

static inline int wp_eq4(const uint8_t *p, const char *s) {
  return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
         p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

void vp8l_br_init(struct vp8l_br *b, const uint8_t *data, size_t size);
int vp8l_decode_image_data(struct vp8l_br *b, uint32_t w, uint32_t h,
                           int is_top, uint32_t *out_px,
                           const struct capy_image_allocator *al);
int wp_decode_vp8l_chunk(const uint8_t *data, size_t len,
                         const struct capy_image_allocator *al,
                         const struct capy_image_limits *lim,
                         struct capy_image_rgba32 *out);
int wp_decode_vp8_chunk(const uint8_t *data, size_t len,
                        const struct capy_image_allocator *al,
                        const struct capy_image_limits *lim,
                        struct capy_image_rgba32 *out);
int wp_webp_anim_info_and_frame(const uint8_t *data, size_t size,
                                uint32_t target_frame, int decode_frame,
                                const struct capy_image_allocator *allocator,
                                const struct capy_image_limits *limits,
                                struct capy_image_rgba32 *out,
                                uint32_t *out_count, uint32_t *out_delay_ms);

#endif /* CAPY_CODECS_WEBP_INTERNAL_H */

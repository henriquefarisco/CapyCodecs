#ifndef CAPY_CODECS_VIDEO_INTERNAL_H
#define CAPY_CODECS_VIDEO_INTERNAL_H

#include "../capy_video.h"

static inline uint16_t vid_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t vid_u32le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static inline int vid_eq4(const uint8_t *p, const char *s) {
  return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
         p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

static inline int vid_prefix(const uint8_t *data, size_t size, const char *s,
                             size_t len) {
  size_t i;
  if (size < len) return 0;
  for (i = 0u; i < len; ++i) {
    if (data[i] != (uint8_t)s[i]) return 0;
  }
  return 1;
}

static inline uint32_t vid_clamp_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint32_t)v;
}

int vid_y4m_parse_header(const uint8_t *data, size_t size, uint32_t *w,
                         uint32_t *h, uint32_t *fn, uint32_t *fd,
                         size_t *data_pos);
size_t vid_y4m_frame_bytes(uint32_t w, uint32_t h);
int vid_y4m_next_frame(const uint8_t *data, size_t size, size_t *pos,
                       size_t fbytes, const uint8_t **out_payload);
int vid_avi_walk(const uint8_t *data, size_t size, uint32_t target_idx,
                 uint32_t max_frames, uint32_t *out_w, uint32_t *out_h,
                 uint32_t *out_us_frame, uint32_t *out_count,
                 const uint8_t **out_jpg, size_t *out_jpg_len);
int vid_gif_walk(const uint8_t *data, size_t size, uint32_t target_idx,
                 const struct capy_video_limits *lim,
                 const struct capy_image_allocator *alloc, int decode,
                 struct capy_video_info *info,
                 struct capy_video_frame *out_frame);

#endif /* CAPY_CODECS_VIDEO_INTERNAL_H */

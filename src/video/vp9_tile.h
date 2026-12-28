/*
 * src/video/vp9_tile.h — Pure C11 freestanding VP9 Profile 0 keyframe /
 * intra-only YUV420p decoder (Phase 2; loop-filter & inter-frames are Phase 3).
 * Zero malloc, zero stdio, zero src/audio/ coupling; injected allocator only.
 */
#ifndef CAPY_CODECS_VP9_TILE_H
#define CAPY_CODECS_VP9_TILE_H

#include "capy_image.h"
#include <stddef.h>
#include <stdint.h>

struct vp9_kf_frame {
  uint32_t width;
  uint32_t height;
  uint32_t stride_y;
  uint32_t stride_uv;
  uint8_t *y;
  uint8_t *u;
  uint8_t *v;
  uint8_t bit_depth;
  uint8_t subsampling_x;
  uint8_t subsampling_y;
  uint16_t *y16;
  uint16_t *u16;
  uint16_t *v16;
  struct capy_image_allocator allocator;
};

/* Decodes a single VP9 Profile 0 (8-bit 4:2:0) keyframe or intra-only frame
 * into reconstructed YUV420p planes (pre-loop-filter). Fails closed on
 * Profiles 1-3, inter frames, corrupt/truncated data, or dimension limits. */
int vp9_decode_keyframe_yuv420(const uint8_t *data, size_t len,
                               const struct capy_image_allocator *allocator,
                               uint32_t max_width, uint32_t max_height,
                               struct vp9_kf_frame *out);

void vp9_kf_frame_free(struct vp9_kf_frame *frame);

#endif /* CAPY_CODECS_VP9_TILE_H */

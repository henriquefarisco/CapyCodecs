/*
 * src/video/vp9_loopfilter.h — Pure C11 freestanding VP9 8-bit in-loop
 * deblocking filter (VP9 Bitstream & Decoding Process Specification v0.6 §8.8).
 */
#ifndef CAPY_CODECS_VP9_LOOPFILTER_H
#define CAPY_CODECS_VP9_LOOPFILTER_H

#include "vp9_header.h"
#include <stdint.h>

struct vp9_lf_input {
  const struct vp9_uncompressed_header *uh;
  uint32_t mi_cols;
  uint32_t mi_rows;
  uint32_t stride_y;
  uint32_t stride_uv;
  uint8_t *planes[3];
  const uint8_t *mi_sizes;
  const uint8_t *tx_sizes;
  const uint8_t *skips;
  const uint8_t *y_modes;
  const uint8_t *seg_ids;
  const uint8_t *ref_frames; /* 2 bytes per MI cell */
  const int8_t *ref_deltas;  /* 4 entries */
  const int8_t *mode_deltas; /* 2 entries */
};

void vp9_loop_filter_frame_8bit(const struct vp9_lf_input *in);
void vp9_loop_filter_frame_8bit_ss(const struct vp9_lf_input *in,
                                   uint32_t uv_sub_x, uint32_t uv_sub_y);

#endif /* CAPY_CODECS_VP9_LOOPFILTER_H */

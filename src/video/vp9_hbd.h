/*
 * src/video/vp9_hbd.h — Pure C11 freestanding VP9 Profile 1/2 high bit-depth
 * (10-bit) intra, inter, loop-filter, and YUV->ARGB32 conversion helpers.
 * Kept in CAPY_VIDEO_VP9_SRCS (0 bytes in kernel capyos64.bin).
 */
#ifndef CAPY_CODECS_VP9_HBD_H
#define CAPY_CODECS_VP9_HBD_H

#include "vp9_header.h"
#include "vp9_inter.h"
#include "vp9_tile.h"
#include <stdint.h>

struct vp9_lf_hbd_input {
  const struct vp9_uncompressed_header *uh;
  uint32_t mi_cols;
  uint32_t mi_rows;
  uint32_t stride_y;
  uint32_t stride_uv;
  uint32_t uv_sub_x;
  uint32_t uv_sub_y;
  int bit_depth;
  uint16_t *planes[3];
  const uint8_t *mi_sizes;
  const uint8_t *tx_sizes;
  const uint8_t *skips;
  const uint8_t *y_modes;
  const uint8_t *seg_ids;
  const uint8_t *ref_frames;
  const int8_t *ref_deltas;
  const int8_t *mode_deltas;
};

void vp9_intra_predict_hbd(int mode, int tx_sz, int have_left, int have_above,
                           int not_on_right, int bd, uint16_t *plane,
                           uint32_t stride, uint32_t x, uint32_t y,
                           uint32_t max_x, uint32_t max_y);

int vp9_inter_predict_block_hbd(int plane, uint32_t sub_x, uint32_t sub_y,
                                int bd, uint32_t frame_w, uint32_t frame_h,
                                uint32_t mi_row, uint32_t mi_col,
                                uint8_t mi_size, uint32_t dst_x, uint32_t dst_y,
                                uint32_t w, uint32_t h, int block_idx,
                                const int8_t ref_frame[2],
                                const uint8_t ref_frame_idx[3],
                                const struct vp9_ref_buf refs[8],
                                const struct vp9_mv *mvs0,
                                const struct vp9_mv *mvs1,
                                int interp_filter, uint16_t *dst,
                                uint32_t dst_stride, uint16_t *scratch_inter,
                                uint16_t *scratch_pred0,
                                uint16_t *scratch_pred1);

void vp9_loop_filter_frame_hbd(const struct vp9_lf_hbd_input *in);

/* Converts any VP9 Profile 0/1/2/3 decoded frame (8-bit, 10-bit, or 12-bit
 * YUV 4:2:0/4:2:2/4:4:0/4:4:4) to packed 0xFFRRGGBB pixels. */
int vp9_frame_to_argb32(const struct vp9_kf_frame *kf, uint32_t *px);

#endif /* CAPY_CODECS_VP9_HBD_H */

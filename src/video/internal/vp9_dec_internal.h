/*
 * src/video/internal/vp9_dec_internal.h — Internal state shared between
 * vp9_decoder.c and vp9_dec_mode.c.
 */
#ifndef CAPY_CODECS_VP9_DEC_INTERNAL_H
#define CAPY_CODECS_VP9_DEC_INTERNAL_H

#include "../vp9_bool.h"
#include "../vp9_decoder.h"
#include "../vp9_header.h"
#include "../vp9_inter.h"
#include "../vp9_prob_adapt.h"
#include "../vp9_probs.h"

struct vp9_decoder {
  struct capy_image_allocator alloc;
  uint32_t max_width;
  uint32_t max_height;

  struct vp9_header_state hst;
  struct vp9_uncompressed_header uh;
  struct vp9_bool_dec bd;

  struct vp9_frame_probs *ctx_probs; /* [4] allocated dynamically */
  struct vp9_frame_probs *cur_probs;
  struct vp9_prob_counts *counts;

  struct vp9_ref_buf refs[VP9_NUM_REF_FRAMES];
  int has_decoded_frame;
  int last_was_keyframe;
  int last_show_frame;
  uint32_t last_w, last_h;
  uint32_t prev_mi_cols, prev_mi_rows;

  uint8_t tx_mode;
  uint8_t ref_mode;
  int8_t comp_fixed_ref;
  int8_t comp_var_ref[2];
  int frame_is_intra;
  int use_prev_frame_mvs;
  int do_counts;

  /* Current frame geometry */
  uint32_t width, height, mi_cols, mi_rows, sb64_cols, sb64_rows;
  uint32_t stride_y, plane_h_y, stride_uv, plane_h_uv;
  uint32_t mi_cap, sb_cap_w, sb_cap_h;
  uint32_t mi_row_start, mi_row_end, mi_col_start, mi_col_end;

  /* Current frame planes & metadata (dynamically allocated & grown on demand) */
  uint8_t *planes[3];
  uint16_t *planes16[3];
  size_t plane_cap_y, plane_cap_uv;
  size_t plane16_cap_y, plane16_cap_uv;

  uint8_t *above_nz[3];
  uint8_t *left_nz[3];
  uint8_t *above_part;
  uint8_t *left_part;
  uint8_t *above_seg_pred;
  uint8_t *left_seg_pred;

  uint8_t *mi_sizes;
  uint8_t *skips;
  uint8_t *tx_sizes;
  uint8_t *y_modes;
  uint8_t *seg_ids;
  uint8_t *interp_filters;
  int8_t *ref_frames;       /* 2 per MI */
  struct vp9_mv *mvs;       /* 2 per MI */
  struct vp9_mv *sub_mvs;   /* 2*4 per MI */
  uint8_t *sub_modes;       /* 4 per MI */

  uint8_t *prev_seg_ids;
  int8_t *prev_ref_frames;  /* 2 per MI */
  struct vp9_mv *prev_mvs;  /* 2 per MI */
  size_t prev_mi_cap;

  /* Scratch buffers (no large stack arrays) */
  int32_t dequant[1024];
  uint8_t token_cache[1024];
  uint8_t inter_scratch[160 * 64];
  uint8_t pred0_scratch[64 * 64];
  uint8_t pred1_scratch[64 * 64];
  uint16_t *inter_scratch16;
  uint16_t *pred0_scratch16;
  uint16_t *pred1_scratch16;

  /* Active block state */
  uint32_t cur_r, cur_c;
  uint8_t cur_subsize;
  int cur_avail_u, cur_avail_l;
  uint8_t cur_seg;
  int cur_skip;
  int cur_is_inter;
  int cur_tx_sz;
  uint8_t cur_y_mode;
  uint8_t cur_uv_mode;
  uint8_t cur_interp;
  int8_t cur_ref[2];
  uint8_t cur_block_sub[4];
  struct vp9_mv cur_block_mvs[2][4];
  struct vp9_mv cur_nearest[2];
  struct vp9_mv cur_near[2];
  struct vp9_mv cur_best[2];
  uint8_t cur_mode_ctx[4];
  int cur_eob_total;
};

void vp9_dec_zero(void *p, size_t n);
void vp9_dec_copy(void *dst, const void *src, size_t n);
int vp9_dec_seg_active(const struct vp9_uncompressed_header *uh,
                       uint8_t seg, int feat);
int vp9_dec_read_mode_info(struct vp9_decoder *d, uint32_t r, uint32_t c,
                           uint8_t subsize);

#endif /* CAPY_CODECS_VP9_DEC_INTERNAL_H */

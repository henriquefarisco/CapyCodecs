/*
 * src/video/vp9_inter.h — Pure C11 freestanding VP9 inter-frame prediction,
 * motion vector reference prediction (§6.5), scaling/clamping, and 8-tap
 * sub-pel interpolation (§8.5.2).
 */
#ifndef CAPY_CODECS_VP9_INTER_H
#define CAPY_CODECS_VP9_INTER_H

#include <stdint.h>

enum vp9_ref_frame {
  VP9_REF_NONE = -1,
  VP9_REF_INTRA = 0,
  VP9_REF_LAST = 1,
  VP9_REF_GOLDEN = 2,
  VP9_REF_ALTREF = 3
};

enum vp9_inter_mode {
  VP9_NEARESTMV = 10,
  VP9_NEARMV = 11,
  VP9_ZEROMV = 12,
  VP9_NEWMV = 13
};

struct vp9_mv {
  int16_t row;
  int16_t col;
};

struct vp9_ref_buf {
  int valid;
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
};

struct vp9_mv_ctx {
  uint32_t mi_cols;
  uint32_t mi_rows;
  uint32_t mi_col_start;
  uint32_t mi_col_end;
  uint32_t mi_row;
  uint32_t mi_col;
  uint8_t mi_size;
  int use_prev_mvs;
  int allow_high_precision_mv;
  const uint8_t *ref_frame_sign_bias; /* [4] */
  const uint8_t *y_modes;
  const int8_t *ref_frames;       /* 2 per MI cell */
  const struct vp9_mv *mvs;       /* 2 per MI cell */
  const struct vp9_mv *sub_mvs;   /* 2*4 per MI cell */
  const int8_t *prev_ref_frames;  /* 2 per MI cell */
  const struct vp9_mv *prev_mvs;  /* 2 per MI cell */
};

extern const int8_t vp9_inter_mode_tree[6];
extern const int8_t vp9_interp_filter_tree[4];
extern const int8_t vp9_mv_joint_tree[6];
extern const int8_t vp9_mv_class_tree[20];
extern const int8_t vp9_mv_fr_tree[6];
extern const int16_t vp9_subpel_filters[4][16][8];

int vp9_use_mv_hp(struct vp9_mv mv);

void vp9_inter_find_mv_refs(const struct vp9_mv_ctx *ctx, int8_t ref_frame,
                            int block, struct vp9_mv ref_list[2],
                            uint8_t *out_mode_ctx);

void vp9_inter_find_best_ref_mvs(const struct vp9_mv_ctx *ctx,
                                 struct vp9_mv ref_list[2],
                                 struct vp9_mv *out_nearest,
                                 struct vp9_mv *out_near,
                                 struct vp9_mv *out_best);

void vp9_inter_append_sub8x8_mvs(const struct vp9_mv_ctx *ctx, int block,
                                 int8_t ref_frame,
                                 const struct vp9_mv block_mvs[4],
                                 struct vp9_mv *out_nearest,
                                 struct vp9_mv *out_near);

/* Predicts a w x h block into dst (stride dst_stride) using single or compound
 * reference frames. `inter_buf` must hold at least (h + 8) * 64 + ... well,
 * for scale <= 2x/16x: max intermediateHeight = ((h-1)*5 + 15)>>4 + 8 <= 28,
 * max w = 64 -> pass buffer of at least 28 * 64 * 2 uint8_t (3584 B) — or
 * better, (320) * 64 bytes when scaling? Spec caps yStep <= 80, h <= 64,
 * so ((63 * 80 + 15) >> 4) + 8 = 324 rows * 64 cols = 20736 bytes! */
int vp9_inter_predict_block(int plane, uint32_t frame_w, uint32_t frame_h,
                            uint32_t mi_row, uint32_t mi_col, uint8_t mi_size,
                            uint32_t dst_x, uint32_t dst_y,
                            uint32_t w, uint32_t h, int block_idx,
                            const int8_t ref_frame[2],
                            const uint8_t ref_frame_idx[3],
                            const struct vp9_ref_buf refs[8],
                            const struct vp9_mv *mvs0,
                            const struct vp9_mv *mvs1,
                            int interp_filter, uint8_t *dst,
                            uint32_t dst_stride, uint8_t *scratch_inter,
                            uint8_t *scratch_pred0, uint8_t *scratch_pred1);

int vp9_inter_predict_block_ss(int plane, uint32_t sub_x, uint32_t sub_y,
                               uint32_t frame_w, uint32_t frame_h,
                               uint32_t mi_row, uint32_t mi_col, uint8_t mi_size,
                               uint32_t dst_x, uint32_t dst_y,
                               uint32_t w, uint32_t h, int block_idx,
                               const int8_t ref_frame[2],
                               const uint8_t ref_frame_idx[3],
                               const struct vp9_ref_buf refs[8],
                               const struct vp9_mv *mvs0,
                               const struct vp9_mv *mvs1,
                               int interp_filter, uint8_t *dst,
                               uint32_t dst_stride, uint8_t *scratch_inter,
                               uint8_t *scratch_pred0, uint8_t *scratch_pred1);

#endif /* CAPY_CODECS_VP9_INTER_H */

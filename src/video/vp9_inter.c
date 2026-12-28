/*
 * src/video/vp9_inter.c — Pure C11 freestanding VP9 MV prediction (§6.5)
 * and separable 8-tap sub-pel inter prediction (§8.5.2).
 */
#include "vp9_inter.h"
#include "capy_video.h"
#include "vp9_probs.h"

#define VP9_MV_BORDER 128
#define VP9_INTERP_EXTEND 4
#define VP9_BORDER_PX 160
#define VP9_REF_SCALE_SHIFT 14
#define VP9_SUBPEL_BITS 4
#define VP9_SUBPEL_MASK 15
#define VP9_SUBPEL_SHIFTS 16

const int8_t vp9_inter_mode_tree[6] = { -2, 2, 0, 4, -1, -3 };
const int8_t vp9_interp_filter_tree[4] = { 0, 2, -1, -2 };
const int8_t vp9_mv_joint_tree[6] = { 0, 2, -1, 4, -2, -3 };
const int8_t vp9_mv_class_tree[20] = {
  0, 2, -1, 4, 6, 8, -2, -3, 10, 12, -4, -5, -6, 14, 16, 18, -7, -8, -9, -10
};
const int8_t vp9_mv_fr_tree[6] = { 0, 2, -1, 4, -2, -3 };

static const int8_t k_mv_ref_blocks[13][8][2] = {
  {{-1,0},{0,-1},{-1,-1},{-2,0},{0,-2},{-2,-1},{-1,-2},{-2,-2}},
  {{-1,0},{0,-1},{-1,-1},{-2,0},{0,-2},{-2,-1},{-1,-2},{-2,-2}},
  {{-1,0},{0,-1},{-1,-1},{-2,0},{0,-2},{-2,-1},{-1,-2},{-2,-2}},
  {{-1,0},{0,-1},{-1,-1},{-2,0},{0,-2},{-2,-1},{-1,-2},{-2,-2}},
  {{0,-1},{-1,0},{1,-1},{-1,-1},{0,-2},{-2,0},{-2,-1},{-1,-2}},
  {{-1,0},{0,-1},{-1,1},{-1,-1},{-2,0},{0,-2},{-1,-2},{-2,-1}},
  {{-1,0},{0,-1},{-1,1},{1,-1},{-1,-1},{-3,0},{0,-3},{-3,-3}},
  {{0,-1},{-1,0},{2,-1},{-1,-1},{-1,1},{0,-3},{-3,0},{-3,-3}},
  {{-1,0},{0,-1},{-1,2},{-1,-1},{1,-1},{-3,0},{0,-3},{-3,-3}},
  {{-1,1},{1,-1},{-1,2},{2,-1},{-1,-1},{-3,0},{0,-3},{-3,-3}},
  {{0,-1},{-1,0},{4,-1},{-1,2},{-1,-1},{0,-3},{-3,0},{2,-1}},
  {{-1,0},{0,-1},{-1,4},{2,-1},{-1,-1},{-3,0},{0,-3},{-1,2}},
  {{-1,3},{3,-1},{-1,4},{4,-1},{-1,-1},{-1,0},{0,-1},{-1,6}}
};

static const uint8_t k_mode_2_counter[14] = {
  9,9,9,9,9,9,9,9,9,9,0,0,3,1
};

/* 0=BOTH_ZERO, 1=ZERO_PLUS_PRED, 2=BOTH_PRED, 3=NEW_PLUS_NON_INTRA,
 * 4=BOTH_NEW, 5=INTRA_PLUS_NON_INTRA, 6=BOTH_INTRA */
static const uint8_t k_counter_to_ctx[19] = {
  2,3,4,1,3,0,0,0,0,5,5,0,5,0,0,0,0,0,6
};

static const uint8_t k_idx_col_to_sub[4][2] = {
  {1,2}, {1,3}, {3,2}, {3,3}
};

const int16_t vp9_subpel_filters[4][16][8] = {
  {
    {0,0,0,128,0,0,0,0},
    {0,1,-5,126,8,-3,1,0},
    {-1,3,-10,122,18,-6,2,0},
    {-1,4,-13,118,27,-9,3,-1},
    {-1,4,-16,112,37,-11,4,-1},
    {-1,5,-18,105,48,-14,4,-1},
    {-1,5,-19,97,58,-16,5,-1},
    {-1,6,-19,88,68,-18,5,-1},
    {-1,6,-19,78,78,-19,6,-1},
    {-1,5,-18,68,88,-19,6,-1},
    {-1,5,-16,58,97,-19,5,-1},
    {-1,4,-14,48,105,-18,5,-1},
    {-1,4,-11,37,112,-16,4,-1},
    {-1,3,-9,27,118,-13,4,-1},
    {0,2,-6,18,122,-10,3,-1},
    {0,1,-3,8,126,-5,1,0}
  },
  {
    {0,0,0,128,0,0,0,0},
    {-3,-1,32,64,38,1,-3,0},
    {-2,-2,29,63,41,2,-3,0},
    {-2,-2,26,63,43,4,-4,0},
    {-2,-3,24,62,46,5,-4,0},
    {-2,-3,21,60,49,7,-4,0},
    {-1,-4,18,59,51,9,-4,0},
    {-1,-4,16,57,53,12,-4,-1},
    {-1,-4,14,55,55,14,-4,-1},
    {-1,-4,12,53,57,16,-4,-1},
    {0,-4,9,51,59,18,-4,-1},
    {0,-4,7,49,60,21,-3,-2},
    {0,-4,5,46,62,24,-3,-2},
    {0,-4,4,43,63,26,-2,-2},
    {0,-3,2,41,63,29,-2,-2},
    {0,-3,1,38,64,32,-1,-3}
  },
  {
    {0,0,0,128,0,0,0,0},
    {-1,3,-7,127,8,-3,1,0},
    {-2,5,-13,125,17,-6,3,-1},
    {-3,7,-17,121,27,-10,5,-2},
    {-4,9,-20,115,37,-13,6,-2},
    {-4,10,-23,108,48,-16,8,-3},
    {-4,10,-24,100,59,-19,9,-3},
    {-4,11,-24,90,70,-21,10,-4},
    {-4,11,-23,80,80,-23,11,-4},
    {-4,10,-21,70,90,-24,11,-4},
    {-3,9,-19,59,100,-24,10,-4},
    {-3,8,-16,48,108,-23,10,-4},
    {-2,6,-13,37,115,-20,9,-4},
    {-2,5,-10,27,121,-17,7,-3},
    {-1,3,-6,17,125,-13,5,-2},
    {0,1,-3,8,127,-7,3,-1}
  },
  {
    {0,0,0,128,0,0,0,0},
    {0,0,0,120,8,0,0,0},
    {0,0,0,112,16,0,0,0},
    {0,0,0,104,24,0,0,0},
    {0,0,0,96,32,0,0,0},
    {0,0,0,88,40,0,0,0},
    {0,0,0,80,48,0,0,0},
    {0,0,0,72,56,0,0,0},
    {0,0,0,64,64,0,0,0},
    {0,0,0,56,72,0,0,0},
    {0,0,0,48,80,0,0,0},
    {0,0,0,40,88,0,0,0},
    {0,0,0,32,96,0,0,0},
    {0,0,0,24,104,0,0,0},
    {0,0,0,16,112,0,0,0},
    {0,0,0,8,120,0,0,0}
  }
};

static inline int32_t vi_abs(int32_t v) { return (v < 0) ? -v : v; }
static inline int32_t vi_clip3(int32_t lo, int32_t hi, int32_t v) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}
static inline uint8_t vi_clip_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}
static inline int vi_mv_eq(struct vp9_mv a, struct vp9_mv b) {
  return a.row == b.row && a.col == b.col;
}

int vp9_use_mv_hp(struct vp9_mv mv) {
  return ((vi_abs((int32_t)mv.row) >> 3) < 8) &&
         ((vi_abs((int32_t)mv.col) >> 3) < 8);
}

static int vi_is_inside(const struct vp9_mv_ctx *ctx, int r, int c) {
  return (r >= 0 && r < (int)ctx->mi_rows &&
          c >= (int)ctx->mi_col_start && c < (int)ctx->mi_col_end);
}

static int16_t vi_clamp_mv_row(const struct vp9_mv_ctx *ctx, int32_t v, int32_t border) {
  int32_t bh = (int32_t)vp9_num_8x8_h[ctx->mi_size];
  int32_t top = -((int32_t)ctx->mi_row * 64);
  int32_t bot = ((int32_t)ctx->mi_rows - bh - (int32_t)ctx->mi_row) * 64;
  return (int16_t)vi_clip3(top - border, bot + border, v);
}

static int16_t vi_clamp_mv_col(const struct vp9_mv_ctx *ctx, int32_t v, int32_t border) {
  int32_t bw = (int32_t)vp9_num_8x8_w[ctx->mi_size];
  int32_t left = -((int32_t)ctx->mi_col * 64);
  int32_t right = ((int32_t)ctx->mi_cols - bw - (int32_t)ctx->mi_col) * 64;
  return (int16_t)vi_clip3(left - border, right + border, v);
}

static void vi_add_mv_ref(struct vp9_mv ref_list[2], int *cnt, struct vp9_mv mv) {
  if (*cnt >= 2) return;
  if (*cnt > 0 && vi_mv_eq(mv, ref_list[0])) return;
  ref_list[*cnt] = mv;
  (*cnt)++;
}

static void vi_get_block_mv(const struct vp9_mv_ctx *ctx, int r, int c, int list,
                            int use_prev, struct vp9_mv *mv, int8_t *rf) {
  size_t mi = (size_t)r * (size_t)ctx->mi_cols + (size_t)c;
  if (use_prev) {
    *mv = ctx->prev_mvs[mi * 2u + (size_t)list];
    *rf = ctx->prev_ref_frames[mi * 2u + (size_t)list];
  } else {
    *mv = ctx->mvs[mi * 2u + (size_t)list];
    *rf = ctx->ref_frames[mi * 2u + (size_t)list];
  }
}

static void vi_if_same_add(const struct vp9_mv_ctx *ctx, int r, int c,
                           int8_t ref_frame, int use_prev,
                           struct vp9_mv ref_list[2], int *cnt) {
  int j;
  for (j = 0; j < 2; ++j) {
    struct vp9_mv cmv;
    int8_t crf;
    vi_get_block_mv(ctx, r, c, j, use_prev, &cmv, &crf);
    if (crf == ref_frame) {
      vi_add_mv_ref(ref_list, cnt, cmv);
      return;
    }
  }
}

static void vi_if_diff_add(const struct vp9_mv_ctx *ctx, int r, int c,
                           int8_t ref_frame, int use_prev,
                           struct vp9_mv ref_list[2], int *cnt) {
  struct vp9_mv cmv[2];
  int8_t crf[2];
  int j, same;
  for (j = 0; j < 2; ++j) {
    vi_get_block_mv(ctx, r, c, j, use_prev, &cmv[j], &crf[j]);
  }
  same = vi_mv_eq(cmv[0], cmv[1]);
  if (crf[0] > VP9_REF_INTRA && crf[0] != ref_frame) {
    if (ctx->ref_frame_sign_bias[crf[0]] != ctx->ref_frame_sign_bias[ref_frame]) {
      cmv[0].row = (int16_t)-cmv[0].row;
      cmv[0].col = (int16_t)-cmv[0].col;
    }
    vi_add_mv_ref(ref_list, cnt, cmv[0]);
  }
  if (crf[1] > VP9_REF_INTRA && crf[1] != ref_frame && !same) {
    if (ctx->ref_frame_sign_bias[crf[1]] != ctx->ref_frame_sign_bias[ref_frame]) {
      cmv[1].row = (int16_t)-cmv[1].row;
      cmv[1].col = (int16_t)-cmv[1].col;
    }
    vi_add_mv_ref(ref_list, cnt, cmv[1]);
  }
}

void vp9_inter_find_mv_refs(const struct vp9_mv_ctx *ctx, int8_t ref_frame,
                            int block, struct vp9_mv ref_list[2],
                            uint8_t *out_mode_ctx) {
  int ref_mv_cnt = 0, diff_found = 0, ctx_ctr = 0, i, j;
  ref_list[0].row = ref_list[0].col = 0;
  ref_list[1].row = ref_list[1].col = 0;

  for (i = 0; i < 2; ++i) {
    int dr = k_mv_ref_blocks[ctx->mi_size][i][0];
    int dc = k_mv_ref_blocks[ctx->mi_size][i][1];
    int cr = (int)ctx->mi_row + dr;
    int cc = (int)ctx->mi_col + dc;
    if (vi_is_inside(ctx, cr, cc)) {
      size_t mi = (size_t)cr * (size_t)ctx->mi_cols + (size_t)cc;
      diff_found = 1;
      ctx_ctr += (int)k_mode_2_counter[ctx->y_modes[mi] < 14u ? ctx->y_modes[mi] : 0u];
      for (j = 0; j < 2; ++j) {
        if (ctx->ref_frames[mi * 2u + (size_t)j] == ref_frame) {
          int idx = (block >= 0) ? (int)k_idx_col_to_sub[block][dc == 0] : 3;
          struct vp9_mv cmv = ctx->sub_mvs[(mi * 2u + (size_t)j) * 4u + (size_t)idx];
          vi_add_mv_ref(ref_list, &ref_mv_cnt, cmv);
          break;
        }
      }
    }
  }
  for (i = 2; i < 8; ++i) {
    int cr = (int)ctx->mi_row + k_mv_ref_blocks[ctx->mi_size][i][0];
    int cc = (int)ctx->mi_col + k_mv_ref_blocks[ctx->mi_size][i][1];
    if (vi_is_inside(ctx, cr, cc)) {
      diff_found = 1;
      vi_if_same_add(ctx, cr, cc, ref_frame, 0, ref_list, &ref_mv_cnt);
    }
  }
  if (ctx->use_prev_mvs) {
    vi_if_same_add(ctx, (int)ctx->mi_row, (int)ctx->mi_col, ref_frame, 1,
                   ref_list, &ref_mv_cnt);
  }
  if (diff_found) {
    for (i = 0; i < 8; ++i) {
      int cr = (int)ctx->mi_row + k_mv_ref_blocks[ctx->mi_size][i][0];
      int cc = (int)ctx->mi_col + k_mv_ref_blocks[ctx->mi_size][i][1];
      if (vi_is_inside(ctx, cr, cc)) {
        vi_if_diff_add(ctx, cr, cc, ref_frame, 0, ref_list, &ref_mv_cnt);
      }
    }
  }
  if (ctx->use_prev_mvs) {
    vi_if_diff_add(ctx, (int)ctx->mi_row, (int)ctx->mi_col, ref_frame, 1,
                   ref_list, &ref_mv_cnt);
  }
  if (out_mode_ctx) {
    *out_mode_ctx = (ctx_ctr >= 0 && ctx_ctr < 19) ? k_counter_to_ctx[ctx_ctr] : 0u;
  }
  for (i = 0; i < 2; ++i) {
    ref_list[i].row = vi_clamp_mv_row(ctx, ref_list[i].row, VP9_MV_BORDER);
    ref_list[i].col = vi_clamp_mv_col(ctx, ref_list[i].col, VP9_MV_BORDER);
  }
}

void vp9_inter_find_best_ref_mvs(const struct vp9_mv_ctx *ctx,
                                 struct vp9_mv ref_list[2],
                                 struct vp9_mv *out_nearest,
                                 struct vp9_mv *out_near,
                                 struct vp9_mv *out_best) {
  int32_t lim = (VP9_BORDER_PX - VP9_INTERP_EXTEND) << 3;
  int i;
  for (i = 0; i < 2; ++i) {
    int32_t dr = ref_list[i].row;
    int32_t dc = ref_list[i].col;
    if (!ctx->allow_high_precision_mv || !vp9_use_mv_hp(ref_list[i])) {
      if (dr & 1) dr += (dr > 0 ? -1 : 1);
      if (dc & 1) dc += (dc > 0 ? -1 : 1);
    }
    ref_list[i].row = vi_clamp_mv_row(ctx, dr, lim);
    ref_list[i].col = vi_clamp_mv_col(ctx, dc, lim);
  }
  *out_nearest = ref_list[0];
  *out_near = ref_list[1];
  *out_best = ref_list[0];
}

void vp9_inter_append_sub8x8_mvs(const struct vp9_mv_ctx *ctx, int block,
                                 int8_t ref_frame,
                                 const struct vp9_mv block_mvs[4],
                                 struct vp9_mv *out_nearest,
                                 struct vp9_mv *out_near) {
  struct vp9_mv ref_list[2], cand[2];
  int dst = 0, i;
  cand[0].row = cand[0].col = 0;
  cand[1].row = cand[1].col = 0;
  vp9_inter_find_mv_refs(ctx, ref_frame, block, ref_list, 0);
  if (block == 0) {
    cand[dst++] = ref_list[0];
    cand[dst++] = ref_list[1];
  } else if (block <= 2) {
    cand[dst++] = block_mvs[0];
  } else {
    cand[dst++] = block_mvs[2];
    for (i = 1; i >= 0 && dst < 2; --i) {
      if (!vi_mv_eq(block_mvs[i], cand[0])) cand[dst++] = block_mvs[i];
    }
  }
  for (i = 0; i < 2 && dst < 2; ++i) {
    if (!vi_mv_eq(ref_list[i], cand[0])) cand[dst++] = ref_list[i];
  }
  *out_nearest = cand[0];
  *out_near = cand[1];
}

static int32_t vi_round_q2(int32_t v) { return (v < 0 ? v - 1 : v + 1) / 2; }
static int32_t vi_round_q4(int32_t v) { return (v < 0 ? v - 2 : v + 2) / 4; }

static void vi_predict_one_ref(int plane, uint32_t sub_x, uint32_t sub_y,
                               uint32_t frame_w, uint32_t frame_h,
                               uint32_t mi_row, uint32_t mi_col, uint8_t mi_size,
                               uint32_t dst_x, uint32_t dst_y,
                               uint32_t w, uint32_t h, int block_idx,
                               int8_t rf, const uint8_t ref_frame_idx[3],
                               const struct vp9_ref_buf refs[8],
                               const struct vp9_mv block_mvs[4],
                               int interp_filter, uint8_t *out_pred,
                               uint8_t *scratch_inter) {
  int sx = (plane > 0) ? (int)sub_x : 0;
  int sy = (plane > 0) ? (int)sub_y : 0;
  int ref_slot = (int)ref_frame_idx[rf - VP9_REF_LAST];
  const struct vp9_ref_buf *rb = &refs[ref_slot];
  const uint8_t *ref_plane = (plane == 0) ? rb->y : ((plane == 1) ? rb->u : rb->v);
  uint32_t ref_stride = (plane == 0) ? rb->stride_y : rb->stride_uv;
  struct vp9_mv mv;
  int32_t cr, cc, mi_rows = (int32_t)((frame_h + 7u) >> 3);
  int32_t mi_cols = (int32_t)((frame_w + 7u) >> 3);
  int32_t bw = (int32_t)vp9_num_8x8_w[mi_size];
  int32_t bh = (int32_t)vp9_num_8x8_h[mi_size];
  int32_t top_e, bot_e, left_e, right_e, sl, sr, st, sb;
  int32_t x_scale, y_scale, base_x, base_y, lx, ly, fx, fy, dx, dy;
  int32_t step_x, step_y, start_x, start_y, last_x, last_y, inter_h;
  uint32_t r, c;
  int t;

  if (plane == 0 || mi_size >= VP9_BLOCK_8X8 || (sx == 0 && sy == 0)) {
    mv = block_mvs[block_idx];
  } else if (sx == 1 && sy == 1) {
    mv.row = (int16_t)vi_round_q4((int32_t)block_mvs[0].row + block_mvs[1].row +
                                  block_mvs[2].row + block_mvs[3].row);
    mv.col = (int16_t)vi_round_q4((int32_t)block_mvs[0].col + block_mvs[1].col +
                                  block_mvs[2].col + block_mvs[3].col);
  } else if (sx == 1) {
    /* VP9 v0.6 spec §8.5.2.1 (libvpx 4:2:2 chroma sub-8x8 MV):
     * top 4x4 averages (0,1); bottom 4x4 averages (1,2) in the bitstream. */
    int a = (block_idx & 1) ? 1 : 0;
    int b = (block_idx & 1) ? 2 : 1;
    mv.row = (int16_t)vi_round_q2((int32_t)block_mvs[a].row + block_mvs[b].row);
    mv.col = (int16_t)vi_round_q2((int32_t)block_mvs[a].col + block_mvs[b].col);
  } else {
    int base = block_idx & 1;
    mv.row = (int16_t)vi_round_q2((int32_t)block_mvs[base].row + block_mvs[base + 2].row);
    mv.col = (int16_t)vi_round_q2((int32_t)block_mvs[base].col + block_mvs[base + 2].col);
  }

  top_e = -((int32_t)mi_row * 128) >> sy;
  bot_e = (((mi_rows - bh - (int32_t)mi_row) * 128)) >> sy;
  left_e = -((int32_t)mi_col * 128) >> sx;
  right_e = (((mi_cols - bw - (int32_t)mi_col) * 128)) >> sx;
  sl = (VP9_INTERP_EXTEND + ((bw * 8) >> sx)) << VP9_SUBPEL_BITS;
  sr = sl - VP9_SUBPEL_SHIFTS;
  st = (VP9_INTERP_EXTEND + ((bh * 8) >> sy)) << VP9_SUBPEL_BITS;
  sb = st - VP9_SUBPEL_SHIFTS;
  cr = vi_clip3(top_e - st, bot_e + sb, (2 * (int32_t)mv.row) >> sy);
  cc = vi_clip3(left_e - sl, right_e + sr, (2 * (int32_t)mv.col) >> sx);

  x_scale = (int32_t)(((uint32_t)rb->width << VP9_REF_SCALE_SHIFT) / frame_w);
  y_scale = (int32_t)(((uint32_t)rb->height << VP9_REF_SCALE_SHIFT) / frame_h);
  base_x = ((int32_t)dst_x * x_scale) >> VP9_REF_SCALE_SHIFT;
  base_y = ((int32_t)dst_y * y_scale) >> VP9_REF_SCALE_SHIFT;
  lx = (plane > 0) ? ((int32_t)dst_x << sx) : (int32_t)dst_x;
  ly = (plane > 0) ? ((int32_t)dst_y << sy) : (int32_t)dst_y;
  fx = ((16 * lx * x_scale) >> VP9_REF_SCALE_SHIFT) & VP9_SUBPEL_MASK;
  fy = ((16 * ly * y_scale) >> VP9_REF_SCALE_SHIFT) & VP9_SUBPEL_MASK;
  dx = ((cc * x_scale) >> VP9_REF_SCALE_SHIFT) + fx;
  dy = ((cr * y_scale) >> VP9_REF_SCALE_SHIFT) + fy;
  step_x = (16 * x_scale) >> VP9_REF_SCALE_SHIFT;
  step_y = (16 * y_scale) >> VP9_REF_SCALE_SHIFT;
  start_x = (base_x << VP9_SUBPEL_BITS) + dx;
  start_y = (base_y << VP9_SUBPEL_BITS) + dy;

  last_x = (int32_t)((rb->width + (uint32_t)sx) >> sx) - 1;
  last_y = (int32_t)((rb->height + (uint32_t)sy) >> sy) - 1;
  inter_h = ((((int32_t)h - 1) * step_y + 15) >> 4) + 8;

  for (r = 0u; r < (uint32_t)inter_h; ++r) {
    int32_t ry = vi_clip3(0, last_y, (start_y >> 4) + (int32_t)r - 3);
    const uint8_t *row_ptr = ref_plane + (uint32_t)ry * ref_stride;
    for (c = 0u; c < w; ++c) {
      int32_t p = start_x + step_x * (int32_t)c;
      int phase = p & 15;
      if (phase == 0) {
        int32_t rx = vi_clip3(0, last_x, p >> 4);
        scratch_inter[r * w + c] = row_ptr[rx];
      } else {
        const int16_t *flt = vp9_subpel_filters[interp_filter][phase];
        int32_t s = 0;
        for (t = 0; t < 8; ++t) {
          int32_t rx = vi_clip3(0, last_x, (p >> 4) + t - 3);
          s += (int32_t)flt[t] * (int32_t)row_ptr[rx];
        }
        scratch_inter[r * w + c] = vi_clip_u8((s + 64) >> 7);
      }
    }
  }
  for (r = 0u; r < h; ++r) {
    int32_t p = (start_y & 15) + step_y * (int32_t)r;
    int phase = p & 15;
    int32_t base_r = p >> 4;
    if (phase == 0) {
      const uint8_t *src_r = scratch_inter + (uint32_t)(base_r + 3) * w;
      for (c = 0u; c < w; ++c) out_pred[r * w + c] = src_r[c];
    } else {
      const int16_t *flt = vp9_subpel_filters[interp_filter][phase];
      for (c = 0u; c < w; ++c) {
        int32_t s = 0;
        for (t = 0; t < 8; ++t) {
          s += (int32_t)flt[t] * (int32_t)scratch_inter[(uint32_t)(base_r + t) * w + c];
        }
        out_pred[r * w + c] = vi_clip_u8((s + 64) >> 7);
      }
    }
  }
}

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
                               uint8_t *scratch_pred0, uint8_t *scratch_pred1) {
  int is_comp = (ref_frame[1] > VP9_REF_INTRA);
  uint32_t r, c;
  int flt = (interp_filter >= 0 && interp_filter < 4) ? interp_filter : 0;
  int slot0;

  if (ref_frame[0] < VP9_REF_LAST || ref_frame[0] > VP9_REF_ALTREF) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  slot0 = (int)ref_frame_idx[ref_frame[0] - VP9_REF_LAST];
  if (slot0 < 0 || slot0 >= 8 || !refs[slot0].valid) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  if (2u * frame_w < refs[slot0].width || 2u * frame_h < refs[slot0].height ||
      frame_w > 16u * refs[slot0].width || frame_h > 16u * refs[slot0].height) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  vi_predict_one_ref(plane, sub_x, sub_y, frame_w, frame_h, mi_row, mi_col, mi_size,
                     dst_x, dst_y, w, h, block_idx, ref_frame[0],
                     ref_frame_idx, refs, mvs0, flt,
                     scratch_pred0, scratch_inter);
  if (is_comp) {
    int slot1;
    if (ref_frame[1] < VP9_REF_LAST || ref_frame[1] > VP9_REF_ALTREF) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    slot1 = (int)ref_frame_idx[ref_frame[1] - VP9_REF_LAST];
    if (slot1 < 0 || slot1 >= 8 || !refs[slot1].valid) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    if (2u * frame_w < refs[slot1].width || 2u * frame_h < refs[slot1].height ||
        frame_w > 16u * refs[slot1].width || frame_h > 16u * refs[slot1].height) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    vi_predict_one_ref(plane, sub_x, sub_y, frame_w, frame_h, mi_row, mi_col, mi_size,
                       dst_x, dst_y, w, h, block_idx, ref_frame[1],
                       ref_frame_idx, refs, mvs1, flt,
                       scratch_pred1, scratch_inter);
    for (r = 0u; r < h; ++r) {
      uint8_t *out = dst + (dst_y + r) * dst_stride + dst_x;
      for (c = 0u; c < w; ++c) {
        out[c] = (uint8_t)(((int)scratch_pred0[r * w + c] +
                            (int)scratch_pred1[r * w + c] + 1) >> 1);
      }
    }
  } else {
    for (r = 0u; r < h; ++r) {
      uint8_t *out = dst + (dst_y + r) * dst_stride + dst_x;
      for (c = 0u; c < w; ++c) out[c] = scratch_pred0[r * w + c];
    }
  }
  return CAPY_VIDEO_OK;
}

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
                            uint8_t *scratch_pred0, uint8_t *scratch_pred1) {
  return vp9_inter_predict_block_ss(plane, 1u, 1u, frame_w, frame_h, mi_row, mi_col,
                                    mi_size, dst_x, dst_y, w, h, block_idx,
                                    ref_frame, ref_frame_idx, refs, mvs0, mvs1,
                                    interp_filter, dst, dst_stride,
                                    scratch_inter, scratch_pred0, scratch_pred1);
}

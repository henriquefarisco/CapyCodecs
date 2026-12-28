/*
 * src/video/vp9_loopfilter.c — Pure C11 freestanding VP9 8-bit in-loop
 * deblocking filter following VP9 Bitstream Specification v0.6 §8.8.
 */
#include "vp9_loopfilter.h"
#include "vp9_probs.h"

static inline int vp9_abs_i(int v) {
  return (v < 0) ? -v : v;
}

static inline int vp9_clip3(int lo, int hi, int v) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static inline int vp9_f4_clamp(int v) {
  return vp9_clip3(-128, 127, v);
}

static void vp9_lf_init_lut(const struct vp9_lf_input *in,
                            uint8_t lvl_lut[VP9_MAX_SEGMENTS][4][2]) {
  const struct vp9_uncompressed_header *uh = in->uh;
  int n_shift = (int)(uh->loop_filter_level >> 5);
  uint32_t seg;
  int ref, mode;

  for (seg = 0u; seg < VP9_MAX_SEGMENTS; ++seg) {
    int lvl_seg = (int)uh->loop_filter_level;
    if (uh->seg_enabled && uh->seg_feature_enabled[seg][VP9_SEG_LVL_ALT_L]) {
      int d = (int)uh->seg_feature_data[seg][VP9_SEG_LVL_ALT_L];
      lvl_seg = uh->seg_abs_or_delta ? d : (lvl_seg + d);
      lvl_seg = vp9_clip3(0, 63, lvl_seg);
    }
    if (!uh->loop_filter_delta_enabled) {
      for (ref = 0; ref < 4; ++ref) {
        for (mode = 0; mode < 2; ++mode) {
          lvl_lut[seg][ref][mode] = (uint8_t)lvl_seg;
        }
      }
    } else {
      int mult = 1 << n_shift;
      int intra_lvl = lvl_seg + (int)in->ref_deltas[0] * mult;
      lvl_lut[seg][0][0] = (uint8_t)vp9_clip3(0, 63, intra_lvl);
      lvl_lut[seg][0][1] = lvl_lut[seg][0][0];
      for (ref = 1; ref < 4; ++ref) {
        for (mode = 0; mode < 2; ++mode) {
          int inter_lvl = lvl_seg + (int)in->ref_deltas[ref] * mult +
                          (int)in->mode_deltas[mode] * mult;
          lvl_lut[seg][ref][mode] = (uint8_t)vp9_clip3(0, 63, inter_lvl);
        }
      }
    }
  }
}

static void vp9_lf_narrow(uint8_t *plane, uint32_t stride, uint32_t x,
                          uint32_t y, int dx, int dy, int hev_mask) {
  int step = dy ? (int)stride : dx;
  uint8_t *c = plane + y * stride + x;
  int q0 = (int)c[0];
  int q1 = (int)c[step];
  int p0 = (int)c[-step];
  int p1 = (int)c[-2 * step];
  int ps1 = p1 - 128;
  int ps0 = p0 - 128;
  int qs0 = q0 - 128;
  int qs1 = q1 - 128;
  int filter = hev_mask ? vp9_f4_clamp(ps1 - qs1) : 0;
  int f1, f2;

  filter = vp9_f4_clamp(filter + 3 * (qs0 - ps0));
  f1 = vp9_f4_clamp(filter + 4) >> 3;
  f2 = vp9_f4_clamp(filter + 3) >> 3;
  c[0] = (uint8_t)(vp9_f4_clamp(qs0 - f1) + 128);
  c[-step] = (uint8_t)(vp9_f4_clamp(ps0 + f2) + 128);
  if (!hev_mask) {
    int f = (f1 + 1) >> 1;
    c[step] = (uint8_t)(vp9_f4_clamp(qs1 - f) + 128);
    c[-2 * step] = (uint8_t)(vp9_f4_clamp(ps1 + f) + 128);
  }
}

static void vp9_lf_wide(uint8_t *plane, uint32_t stride, uint32_t x, uint32_t y,
                        int dx, int dy, int log2_sz) {
  int step = dy ? (int)stride : dx;
  uint8_t *c = plane + y * stride + x;
  int n = (1 << (log2_sz - 1)) - 1; /* 3 for 8-tap, 7 for 16-tap */
  int f[16];
  int i, j;

  for (i = -n; i < n; ++i) {
    int t = (int)c[i * step];
    for (j = -n; j <= n; ++j) {
      int p = vp9_clip3(-(n + 1), n, i + j);
      t += (int)c[p * step];
    }
    f[i + n] = (t + (1 << (log2_sz - 1))) >> log2_sz;
  }
  for (i = -n; i < n; ++i) {
    c[i * step] = (uint8_t)f[i + n];
  }
}

static void vp9_lf_filter_sample(uint8_t *plane, uint32_t stride, uint32_t x,
                                 uint32_t y, int dx, int dy, int limit,
                                 int blimit, int thresh, int filter_sz) {
  int step = dy ? (int)stride : dx;
  uint8_t *c = plane + y * stride + x;
  int reach = dy ? (int)y : (int)x;
  int q0, q1, q2, q3, p0, p1, p2, p3;
  int mask = 0, hev_mask, flat_mask = 0, flat_mask2 = 0;

  if (reach < 4) return;
  if (reach < 8 && filter_sz >= VP9_TX_16X16) filter_sz = VP9_TX_8X8;
  q0 = (int)c[0]; q1 = (int)c[step];
  q2 = (int)c[2 * step]; q3 = (int)c[3 * step];
  p0 = (int)c[-step]; p1 = (int)c[-2 * step];
  p2 = (int)c[-3 * step]; p3 = (int)c[-4 * step];

  mask |= (vp9_abs_i(p3 - p2) > limit);
  mask |= (vp9_abs_i(p2 - p1) > limit);
  mask |= (vp9_abs_i(p1 - p0) > limit);
  mask |= (vp9_abs_i(q1 - q0) > limit);
  mask |= (vp9_abs_i(q2 - q1) > limit);
  mask |= (vp9_abs_i(q3 - q2) > limit);
  mask |= (vp9_abs_i(p0 - q0) * 2 + (vp9_abs_i(p1 - q1) >> 1) > blimit);
  if (mask != 0) return;

  hev_mask = (vp9_abs_i(p1 - p0) > thresh) || (vp9_abs_i(q1 - q0) > thresh);
  if (filter_sz >= VP9_TX_8X8) {
    int fm = 0;
    fm |= (vp9_abs_i(p1 - p0) > 1);
    fm |= (vp9_abs_i(q1 - q0) > 1);
    fm |= (vp9_abs_i(p2 - p0) > 1);
    fm |= (vp9_abs_i(q2 - q0) > 1);
    fm |= (vp9_abs_i(p3 - p0) > 1);
    fm |= (vp9_abs_i(q3 - q0) > 1);
    flat_mask = (fm == 0);
  }
  if (filter_sz >= VP9_TX_16X16 && flat_mask) {
    int fm2 = 0;
    int q4 = (int)c[4 * step], q5 = (int)c[5 * step];
    int q6 = (int)c[6 * step], q7 = (int)c[7 * step];
    int p4 = (int)c[-5 * step], p5 = (int)c[-6 * step];
    int p6 = (int)c[-7 * step], p7 = (int)c[-8 * step];
    fm2 |= (vp9_abs_i(p7 - p0) > 1);
    fm2 |= (vp9_abs_i(q7 - q0) > 1);
    fm2 |= (vp9_abs_i(p6 - p0) > 1);
    fm2 |= (vp9_abs_i(q6 - q0) > 1);
    fm2 |= (vp9_abs_i(p5 - p0) > 1);
    fm2 |= (vp9_abs_i(q5 - q0) > 1);
    fm2 |= (vp9_abs_i(p4 - p0) > 1);
    fm2 |= (vp9_abs_i(q4 - q0) > 1);
    flat_mask2 = (fm2 == 0);
  }

  if (filter_sz == VP9_TX_4X4 || !flat_mask) {
    vp9_lf_narrow(plane, stride, x, y, dx, dy, hev_mask);
  } else if (filter_sz == VP9_TX_8X8 || !flat_mask2) {
    vp9_lf_wide(plane, stride, x, y, dx, dy, 3);
  } else {
    vp9_lf_wide(plane, stride, x, y, dx, dy, 4);
  }
}

static int vp9_uv_tx_size_ss(int mi_size, int tx_sz,
                             uint32_t sub_x, uint32_t sub_y) {
  uint32_t n4w, n4h, n4min;
  int uv_max;
  if (mi_size < VP9_BLOCK_8X8) return VP9_TX_4X4;
  n4w = (uint32_t)vp9_num_4x4_w[mi_size] >> sub_x;
  n4h = (uint32_t)vp9_num_4x4_h[mi_size] >> sub_y;
  n4min = (n4w < n4h) ? n4w : n4h;
  if (n4min >= 8u) uv_max = VP9_TX_32X32;
  else if (n4min >= 4u) uv_max = VP9_TX_16X16;
  else if (n4min >= 2u) uv_max = VP9_TX_8X8;
  else uv_max = VP9_TX_4X4;
  return (tx_sz < uv_max) ? tx_sz : uv_max;
}

void vp9_loop_filter_frame_8bit_ss(const struct vp9_lf_input *in,
                                   uint32_t uv_sub_x, uint32_t uv_sub_y) {
  uint8_t lvl_lut[VP9_MAX_SEGMENTS][4][2];
  const struct vp9_uncompressed_header *uh;
  uint32_t row, col;
  int plane, pass, sharp, shift;

  if (!in || !in->uh || in->uh->loop_filter_level == 0u) return;
  uh = in->uh;
  sharp = (int)uh->loop_filter_sharpness;
  shift = (sharp > 4) ? 2 : ((sharp > 0) ? 1 : 0);
  vp9_lf_init_lut(in, lvl_lut);

  for (row = 0u; row < in->mi_rows; row += 8u) {
    for (col = 0u; col < in->mi_cols; col += 8u) {
      for (plane = 0; plane < 3; ++plane) {
        uint32_t sub_x = (plane > 0) ? uv_sub_x : 0u;
        uint32_t sub_y = (plane > 0) ? uv_sub_y : 0u;
        uint32_t stride = (plane == 0) ? in->stride_y : in->stride_uv;
        uint8_t *buf = in->planes[plane];

        for (pass = 0; pass < 2; ++pass) {
          int dx = (pass == 0) ? 1 : 0;
          int dy = (pass == 0) ? 0 : 1;
          uint32_t sub = (pass == 0) ? sub_x : sub_y;
          uint32_t edge_len = (pass == 0) ? (64u >> sub_y) : (64u >> sub_x);
          uint32_t n_edges = 16u >> sub;
          uint32_t edge, i;

          for (edge = 0u; edge < n_edges; ++edge) {
            for (i = 0u; i < edge_len; ++i) {
              uint32_t x, y, loop_col, loop_row, mi;
              int mi_size, tx_sz, sb_size, skip, is_intra;
              int is_blk, is_tx, is_32, on_screen, apply;
              int base_sz, filter_sz, ref, mode, mode_type, lvl, limit, blimit, thresh;

              if (pass == 0) {
                x = col * 8u + edge * (4u << sub_x);
                y = row * 8u + (i << sub_y);
              } else {
                x = col * 8u + (i << sub_x);
                y = row * 8u + edge * (4u << sub_y);
              }
              if (x >= 8u * in->mi_cols || y >= 8u * in->mi_rows) continue;
              if (pass == 0 && x == 0u) continue;
              if (pass == 1 && y == 0u) continue;

              loop_col = ((x >> 3) >> sub_x) << sub_x;
              loop_row = ((y >> 3) >> sub_y) << sub_y;
              mi = loop_row * in->mi_cols + loop_col;
              mi_size = (int)in->mi_sizes[mi];
              tx_sz = (plane > 0) ? vp9_uv_tx_size_ss(mi_size, (int)in->tx_sizes[mi],
                                                        uv_sub_x, uv_sub_y)
                                  : (int)in->tx_sizes[mi];
              sb_size = (sub == 0u) ? mi_size
                                    : ((mi_size > VP9_BLOCK_16X16) ? mi_size : VP9_BLOCK_16X16);
              skip = (int)in->skips[mi];
              ref = (int)in->ref_frames[mi * 2u];
              is_intra = (ref <= 0);
              if (pass == 0) {
                is_blk = ((x % (8u * vp9_num_8x8_w[sb_size])) == 0u);
              } else {
                is_blk = ((y % (8u * vp9_num_8x8_h[sb_size])) == 0u);
              }
              if (pass == 1 && sub_x == 1u && (in->mi_cols & 1u) &&
                  (edge & 1u) && (x + 8u) >= in->mi_cols * 8u) {
                is_tx = 0;
              } else {
                is_tx = ((edge & ((1u << tx_sz) - 1u)) == 0u);
              }
              is_32 = ((edge & 7u) == 0u);
              on_screen = 1;
              apply = on_screen && (is_blk || (is_tx && (is_intra || !skip)));
              if (!apply) continue;

              if (tx_sz == VP9_TX_4X4 && is_32) base_sz = VP9_TX_8X8;
              else base_sz = (tx_sz < VP9_TX_16X16) ? tx_sz : VP9_TX_16X16;
              if (pass == 0 && sub_x == 1u && base_sz == VP9_TX_16X16 &&
                  (x >> 3) == in->mi_cols - 1u) {
                filter_sz = VP9_TX_8X8;
              } else if (pass == 1 && sub_y == 1u && base_sz == VP9_TX_16X16 &&
                         (y >> 3) == in->mi_rows - 1u) {
                filter_sz = VP9_TX_8X8;
              } else {
                filter_sz = base_sz;
              }

              mode = (int)in->y_modes[mi];
              mode_type = (mode == 10 || mode == 11 || mode == 13) ? 1 : 0;
              lvl = (int)lvl_lut[in->seg_ids[mi] & 7u][ref & 3][mode_type];
              if (lvl <= 0) continue;
              if (sharp > 0) {
                int hi = 9 - sharp;
                limit = vp9_clip3(1, (hi < 1) ? 1 : hi, lvl >> shift);
              } else {
                int v = lvl >> shift;
                limit = (v > 1) ? v : 1;
              }
              blimit = 2 * (lvl + 2) + limit;
              thresh = lvl >> 4;
              vp9_lf_filter_sample(buf, stride, x >> sub_x, y >> sub_y,
                                   dx, dy, limit, blimit, thresh, filter_sz);
            }
          }
        }
      }
    }
  }
}

void vp9_loop_filter_frame_8bit(const struct vp9_lf_input *in) {
  vp9_loop_filter_frame_8bit_ss(in, 1u, 1u);
}

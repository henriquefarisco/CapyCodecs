/*
 * src/video/vp9_hbd.c — Pure C11 freestanding VP9 Profile 1/2 high bit-depth
 * (10-bit) intra prediction (§8.5.1), 8-tap sub-pel inter prediction (§8.5.2),
 * in-loop deblocking (§8.8), and YUV->ARGB32 conversion.
 */
#include "vp9_hbd.h"
#include "capy_video.h"
#include "vp9_probs.h"

#define HBD_INTERP_EXTEND 4
#define HBD_REF_SCALE_SHIFT 14
#define HBD_SUBPEL_BITS 4
#define HBD_SUBPEL_MASK 15
#define HBD_SUBPEL_SHIFTS 16

static inline uint32_t hbd_min_u32(uint32_t a, uint32_t b) {
  return (a < b) ? a : b;
}

static inline int32_t hbd_abs(int32_t v) { return (v < 0) ? -v : v; }

static inline int32_t hbd_clip3(int32_t lo, int32_t hi, int32_t v) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static inline uint16_t hbd_clip(int32_t v, int32_t max_val) {
  if (v < 0) return 0u;
  if (v > max_val) return (uint16_t)max_val;
  return (uint16_t)v;
}

static inline uint16_t hbd_avg2(int32_t a, int32_t b) {
  return (uint16_t)((a + b + 1) >> 1);
}

static inline uint16_t hbd_avg3(int32_t a, int32_t b, int32_t c) {
  return (uint16_t)((a + (b << 1) + c + 2) >> 2);
}

static inline int32_t hbd_round_q2(int32_t v) { return (v < 0 ? v - 1 : v + 1) / 2; }
static inline int32_t hbd_round_q4(int32_t v) { return (v < 0 ? v - 2 : v + 2) / 4; }

static inline uint32_t hbd_clamp_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint32_t)v;
}

void vp9_intra_predict_hbd(int mode, int tx_sz, int have_left, int have_above,
                           int not_on_right, int bd, uint16_t *plane,
                           uint32_t stride, uint32_t x, uint32_t y,
                           uint32_t max_x, uint32_t max_y) {
  int log2_sz, sz;
  int32_t max_val = (1 << bd) - 1;
  uint16_t def_dc = (uint16_t)(1 << (bd - 1));
  uint16_t def_above = (uint16_t)(def_dc - 1u);
  uint16_t def_left = (uint16_t)(def_dc + 1u);
  uint16_t above_buf[65];
  uint16_t *above = above_buf + 1;
  uint16_t left[32];
  uint16_t pred[32][32];
  int i, j;

  if (!plane || tx_sz < 0 || tx_sz > 3) return;
  log2_sz = tx_sz + 2;
  sz = 1 << log2_sz;

  for (i = 0; i < sz; ++i) {
    above[i] = have_above
                   ? plane[(y - 1u) * stride + hbd_min_u32(max_x, x + (uint32_t)i)]
                   : def_above;
  }
  for (i = sz; i < 2 * sz; ++i) {
    if (have_above && not_on_right && tx_sz == 0) {
      above[i] = plane[(y - 1u) * stride + hbd_min_u32(max_x, x + (uint32_t)i)];
    } else {
      above[i] = above[sz - 1];
    }
  }
  if (have_above && have_left) {
    above[-1] = plane[(y - 1u) * stride + hbd_min_u32(max_x, x - 1u)];
  } else if (have_above) {
    above[-1] = def_left;
  } else {
    above[-1] = def_above;
  }
  for (i = 0; i < sz; ++i) {
    left[i] = have_left
                  ? plane[hbd_min_u32(max_y, y + (uint32_t)i) * stride + (x - 1u)]
                  : def_left;
  }

  switch (mode) {
    case VP9_V_PRED:
      for (i = 0; i < sz; ++i)
        for (j = 0; j < sz; ++j) pred[i][j] = above[j];
      break;
    case VP9_H_PRED:
      for (i = 0; i < sz; ++i)
        for (j = 0; j < sz; ++j) pred[i][j] = left[i];
      break;
    case VP9_D207_PRED:
      for (j = 0; j < sz; ++j) pred[sz - 1][j] = left[sz - 1];
      for (i = 0; i < sz - 1; ++i) pred[i][0] = hbd_avg2(left[i], left[i + 1]);
      for (i = 0; i < sz - 2; ++i) {
        pred[i][1] = hbd_avg3(left[i], left[i + 1], left[i + 2]);
      }
      pred[sz - 2][1] = hbd_avg3(left[sz - 2], left[sz - 1], left[sz - 1]);
      for (i = sz - 2; i >= 0; --i) {
        for (j = 2; j < sz; ++j) pred[i][j] = pred[i + 1][j - 2];
      }
      break;
    case VP9_D45_PRED:
      for (i = 0; i < sz; ++i) {
        for (j = 0; j < sz; ++j) {
          if (i + j + 2 < sz * 2) {
            pred[i][j] = hbd_avg3(above[i + j], above[i + j + 1], above[i + j + 2]);
          } else {
            pred[i][j] = above[2 * sz - 1];
          }
        }
      }
      break;
    case VP9_D63_PRED:
      for (i = 0; i < sz; ++i) {
        int base = i >> 1;
        for (j = 0; j < sz; ++j) {
          pred[i][j] = (i & 1)
                           ? hbd_avg3(above[base + j], above[base + j + 1], above[base + j + 2])
                           : hbd_avg2(above[base + j], above[base + j + 1]);
        }
      }
      break;
    case VP9_D117_PRED:
      for (j = 0; j < sz; ++j) pred[0][j] = hbd_avg2(above[j - 1], above[j]);
      pred[1][0] = hbd_avg3(left[0], above[-1], above[0]);
      for (j = 1; j < sz; ++j) {
        pred[1][j] = hbd_avg3(above[j - 2], above[j - 1], above[j]);
      }
      pred[2][0] = hbd_avg3(above[-1], left[0], left[1]);
      for (i = 3; i < sz; ++i) {
        pred[i][0] = hbd_avg3(left[i - 3], left[i - 2], left[i - 1]);
      }
      for (i = 2; i < sz; ++i) {
        for (j = 1; j < sz; ++j) pred[i][j] = pred[i - 2][j - 1];
      }
      break;
    case VP9_D135_PRED:
      pred[0][0] = hbd_avg3(left[0], above[-1], above[0]);
      for (j = 1; j < sz; ++j) {
        pred[0][j] = hbd_avg3(above[j - 2], above[j - 1], above[j]);
      }
      pred[1][0] = hbd_avg3(above[-1], left[0], left[1]);
      for (i = 2; i < sz; ++i) {
        pred[i][0] = hbd_avg3(left[i - 2], left[i - 1], left[i]);
      }
      for (i = 1; i < sz; ++i) {
        for (j = 1; j < sz; ++j) pred[i][j] = pred[i - 1][j - 1];
      }
      break;
    case VP9_D153_PRED:
      pred[0][0] = hbd_avg2(left[0], above[-1]);
      for (i = 1; i < sz; ++i) pred[i][0] = hbd_avg2(left[i - 1], left[i]);
      pred[0][1] = hbd_avg3(left[0], above[-1], above[0]);
      pred[1][1] = hbd_avg3(above[-1], left[0], left[1]);
      for (i = 2; i < sz; ++i) {
        pred[i][1] = hbd_avg3(left[i - 2], left[i - 1], left[i]);
      }
      for (j = 2; j < sz; ++j) {
        pred[0][j] = hbd_avg3(above[j - 3], above[j - 2], above[j - 1]);
      }
      for (i = 1; i < sz; ++i) {
        for (j = 2; j < sz; ++j) pred[i][j] = pred[i - 1][j - 2];
      }
      break;
    case VP9_TM_PRED:
      for (i = 0; i < sz; ++i) {
        for (j = 0; j < sz; ++j) {
          pred[i][j] = hbd_clip((int32_t)above[j] + (int32_t)left[i] -
                                (int32_t)above[-1], max_val);
        }
      }
      break;
    default: /* VP9_DC_PRED */
      {
        int32_t sum = 0;
        uint16_t val = def_dc;
        if (have_left && have_above) {
          for (i = 0; i < sz; ++i) sum += (int32_t)left[i] + (int32_t)above[i];
          val = (uint16_t)((sum + sz) >> (log2_sz + 1));
        } else if (have_left) {
          for (i = 0; i < sz; ++i) sum += (int32_t)left[i];
          val = (uint16_t)((sum + (1 << (log2_sz - 1))) >> log2_sz);
        } else if (have_above) {
          for (i = 0; i < sz; ++i) sum += (int32_t)above[i];
          val = (uint16_t)((sum + (1 << (log2_sz - 1))) >> log2_sz);
        }
        for (i = 0; i < sz; ++i)
          for (j = 0; j < sz; ++j) pred[i][j] = val;
      }
      break;
  }

  for (i = 0; i < sz; ++i) {
    uint16_t *row = plane + (y + (uint32_t)i) * stride + x;
    for (j = 0; j < sz; ++j) row[j] = pred[i][j];
  }
}

static void hbd_predict_one_ref(int plane, uint32_t sub_x, uint32_t sub_y,
                                int bd, uint32_t frame_w, uint32_t frame_h,
                                uint32_t mi_row, uint32_t mi_col,
                                uint8_t mi_size, uint32_t dst_x, uint32_t dst_y,
                                uint32_t w, uint32_t h, int block_idx,
                                int8_t rf, const uint8_t ref_frame_idx[3],
                                const struct vp9_ref_buf refs[8],
                                const struct vp9_mv block_mvs[4],
                                int interp_filter, uint16_t *out_pred,
                                uint16_t *scratch_inter) {
  int sx = (plane > 0) ? (int)sub_x : 0;
  int sy = (plane > 0) ? (int)sub_y : 0;
  int32_t max_val = (1 << bd) - 1;
  int ref_slot = (int)ref_frame_idx[rf - VP9_REF_LAST];
  const struct vp9_ref_buf *rb = &refs[ref_slot];
  const uint16_t *ref_plane = (plane == 0) ? rb->y16 : ((plane == 1) ? rb->u16 : rb->v16);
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
    mv.row = (int16_t)hbd_round_q4((int32_t)block_mvs[0].row + block_mvs[1].row +
                                   block_mvs[2].row + block_mvs[3].row);
    mv.col = (int16_t)hbd_round_q4((int32_t)block_mvs[0].col + block_mvs[1].col +
                                   block_mvs[2].col + block_mvs[3].col);
  } else if (sx == 1) {
    /* VP9 v0.6 spec §8.5.2.1 (libvpx 4:2:2 chroma sub-8x8 MV):
     * top 4x4 averages (0,1); bottom 4x4 averages (1,2) in the bitstream. */
    int a = (block_idx & 1) ? 1 : 0;
    int b = (block_idx & 1) ? 2 : 1;
    mv.row = (int16_t)hbd_round_q2((int32_t)block_mvs[a].row + block_mvs[b].row);
    mv.col = (int16_t)hbd_round_q2((int32_t)block_mvs[a].col + block_mvs[b].col);
  } else {
    int base = block_idx & 1;
    mv.row = (int16_t)hbd_round_q2((int32_t)block_mvs[base].row + block_mvs[base + 2].row);
    mv.col = (int16_t)hbd_round_q2((int32_t)block_mvs[base].col + block_mvs[base + 2].col);
  }

  top_e = -((int32_t)mi_row * 128) >> sy;
  bot_e = (((mi_rows - bh - (int32_t)mi_row) * 128)) >> sy;
  left_e = -((int32_t)mi_col * 128) >> sx;
  right_e = (((mi_cols - bw - (int32_t)mi_col) * 128)) >> sx;
  sl = (HBD_INTERP_EXTEND + ((bw * 8) >> sx)) << HBD_SUBPEL_BITS;
  sr = sl - HBD_SUBPEL_SHIFTS;
  st = (HBD_INTERP_EXTEND + ((bh * 8) >> sy)) << HBD_SUBPEL_BITS;
  sb = st - HBD_SUBPEL_SHIFTS;
  cr = hbd_clip3(top_e - st, bot_e + sb, (2 * (int32_t)mv.row) >> sy);
  cc = hbd_clip3(left_e - sl, right_e + sr, (2 * (int32_t)mv.col) >> sx);

  x_scale = (int32_t)(((uint32_t)rb->width << HBD_REF_SCALE_SHIFT) / frame_w);
  y_scale = (int32_t)(((uint32_t)rb->height << HBD_REF_SCALE_SHIFT) / frame_h);
  base_x = ((int32_t)dst_x * x_scale) >> HBD_REF_SCALE_SHIFT;
  base_y = ((int32_t)dst_y * y_scale) >> HBD_REF_SCALE_SHIFT;
  lx = (plane > 0) ? ((int32_t)dst_x << sx) : (int32_t)dst_x;
  ly = (plane > 0) ? ((int32_t)dst_y << sy) : (int32_t)dst_y;
  fx = ((16 * lx * x_scale) >> HBD_REF_SCALE_SHIFT) & HBD_SUBPEL_MASK;
  fy = ((16 * ly * y_scale) >> HBD_REF_SCALE_SHIFT) & HBD_SUBPEL_MASK;
  dx = ((cc * x_scale) >> HBD_REF_SCALE_SHIFT) + fx;
  dy = ((cr * y_scale) >> HBD_REF_SCALE_SHIFT) + fy;
  step_x = (16 * x_scale) >> HBD_REF_SCALE_SHIFT;
  step_y = (16 * y_scale) >> HBD_REF_SCALE_SHIFT;
  start_x = (base_x << HBD_SUBPEL_BITS) + dx;
  start_y = (base_y << HBD_SUBPEL_BITS) + dy;

  last_x = (int32_t)((rb->width + (uint32_t)sx) >> sx) - 1;
  last_y = (int32_t)((rb->height + (uint32_t)sy) >> sy) - 1;
  inter_h = ((((int32_t)h - 1) * step_y + 15) >> 4) + 8;

  for (r = 0u; r < (uint32_t)inter_h; ++r) {
    int32_t ry = hbd_clip3(0, last_y, (start_y >> 4) + (int32_t)r - 3);
    const uint16_t *row_ptr = ref_plane + (uint32_t)ry * ref_stride;
    for (c = 0u; c < w; ++c) {
      int32_t p = start_x + step_x * (int32_t)c;
      int phase = p & 15;
      if (phase == 0) {
        int32_t rx = hbd_clip3(0, last_x, p >> 4);
        scratch_inter[r * w + c] = row_ptr[rx];
      } else {
        const int16_t *flt = vp9_subpel_filters[interp_filter][phase];
        int32_t s = 0;
        for (t = 0; t < 8; ++t) {
          int32_t rx = hbd_clip3(0, last_x, (p >> 4) + t - 3);
          s += (int32_t)flt[t] * (int32_t)row_ptr[rx];
        }
        scratch_inter[r * w + c] = hbd_clip((s + 64) >> 7, max_val);
      }
    }
  }
  for (r = 0u; r < h; ++r) {
    int32_t p = (start_y & 15) + step_y * (int32_t)r;
    int phase = p & 15;
    int32_t base_r = p >> 4;
    if (phase == 0) {
      const uint16_t *src_r = scratch_inter + (uint32_t)(base_r + 3) * w;
      for (c = 0u; c < w; ++c) out_pred[r * w + c] = src_r[c];
    } else {
      const int16_t *flt = vp9_subpel_filters[interp_filter][phase];
      for (c = 0u; c < w; ++c) {
        int32_t s = 0;
        for (t = 0; t < 8; ++t) {
          s += (int32_t)flt[t] * (int32_t)scratch_inter[(uint32_t)(base_r + t) * w + c];
        }
        out_pred[r * w + c] = hbd_clip((s + 64) >> 7, max_val);
      }
    }
  }
}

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
                                uint16_t *scratch_pred1) {
  int is_comp = (ref_frame[1] > VP9_REF_INTRA);
  int flt = (interp_filter >= 0 && interp_filter < 4) ? interp_filter : 0;
  uint32_t r, c;
  int slot0;

  if (ref_frame[0] < VP9_REF_LAST || ref_frame[0] > VP9_REF_ALTREF) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  slot0 = (int)ref_frame_idx[ref_frame[0] - VP9_REF_LAST];
  if (slot0 < 0 || slot0 >= 8 || !refs[slot0].valid || !refs[slot0].y16) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  if (2u * frame_w < refs[slot0].width || 2u * frame_h < refs[slot0].height ||
      frame_w > 16u * refs[slot0].width || frame_h > 16u * refs[slot0].height) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  hbd_predict_one_ref(plane, sub_x, sub_y, bd, frame_w, frame_h, mi_row, mi_col,
                      mi_size, dst_x, dst_y, w, h, block_idx, ref_frame[0],
                      ref_frame_idx, refs, mvs0, flt,
                      scratch_pred0, scratch_inter);
  if (is_comp) {
    int slot1;
    if (ref_frame[1] < VP9_REF_LAST || ref_frame[1] > VP9_REF_ALTREF) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    slot1 = (int)ref_frame_idx[ref_frame[1] - VP9_REF_LAST];
    if (slot1 < 0 || slot1 >= 8 || !refs[slot1].valid || !refs[slot1].y16) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    if (2u * frame_w < refs[slot1].width || 2u * frame_h < refs[slot1].height ||
        frame_w > 16u * refs[slot1].width || frame_h > 16u * refs[slot1].height) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    hbd_predict_one_ref(plane, sub_x, sub_y, bd, frame_w, frame_h, mi_row, mi_col,
                        mi_size, dst_x, dst_y, w, h, block_idx, ref_frame[1],
                        ref_frame_idx, refs, mvs1, flt,
                        scratch_pred1, scratch_inter);
    for (r = 0u; r < h; ++r) {
      uint16_t *out = dst + (dst_y + r) * dst_stride + dst_x;
      for (c = 0u; c < w; ++c) {
        out[c] = (uint16_t)(((int32_t)scratch_pred0[r * w + c] +
                             (int32_t)scratch_pred1[r * w + c] + 1) >> 1);
      }
    }
  } else {
    for (r = 0u; r < h; ++r) {
      uint16_t *out = dst + (dst_y + r) * dst_stride + dst_x;
      for (c = 0u; c < w; ++c) out[c] = scratch_pred0[r * w + c];
    }
  }
  return CAPY_VIDEO_OK;
}

static void hbd_lf_init_lut(const struct vp9_lf_hbd_input *in,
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
      lvl_seg = hbd_clip3(0, 63, lvl_seg);
    }
    if (!uh->loop_filter_delta_enabled) {
      for (ref = 0; ref < 4; ++ref)
        for (mode = 0; mode < 2; ++mode) lvl_lut[seg][ref][mode] = (uint8_t)lvl_seg;
    } else {
      int mult = 1 << n_shift;
      int intra_lvl = lvl_seg + (int)in->ref_deltas[0] * mult;
      lvl_lut[seg][0][0] = (uint8_t)hbd_clip3(0, 63, intra_lvl);
      lvl_lut[seg][0][1] = lvl_lut[seg][0][0];
      for (ref = 1; ref < 4; ++ref) {
        for (mode = 0; mode < 2; ++mode) {
          int inter_lvl = lvl_seg + (int)in->ref_deltas[ref] * mult +
                          (int)in->mode_deltas[mode] * mult;
          lvl_lut[seg][ref][mode] = (uint8_t)hbd_clip3(0, 63, inter_lvl);
        }
      }
    }
  }
}

static inline int32_t hbd_f4(int32_t v, int32_t half) {
  return hbd_clip3(-half, half - 1, v);
}

static void hbd_lf_narrow(uint16_t *plane, uint32_t stride, uint32_t x,
                          uint32_t y, int dx, int dy, int hev_mask, int bd) {
  int step = dy ? (int)stride : dx;
  int32_t half = 1 << (bd - 1);
  uint16_t *c = plane + y * stride + x;
  int32_t ps1 = (int32_t)c[-2 * step] - half;
  int32_t ps0 = (int32_t)c[-step] - half;
  int32_t qs0 = (int32_t)c[0] - half;
  int32_t qs1 = (int32_t)c[step] - half;
  int32_t filter = hev_mask ? hbd_f4(ps1 - qs1, half) : 0;
  int32_t f1, f2;

  filter = hbd_f4(filter + 3 * (qs0 - ps0), half);
  f1 = hbd_f4(filter + 4, half) >> 3;
  f2 = hbd_f4(filter + 3, half) >> 3;
  c[0] = (uint16_t)(hbd_f4(qs0 - f1, half) + half);
  c[-step] = (uint16_t)(hbd_f4(ps0 + f2, half) + half);
  if (!hev_mask) {
    int32_t f = (f1 + 1) >> 1;
    c[step] = (uint16_t)(hbd_f4(qs1 - f, half) + half);
    c[-2 * step] = (uint16_t)(hbd_f4(ps1 + f, half) + half);
  }
}

static void hbd_lf_wide(uint16_t *plane, uint32_t stride, uint32_t x,
                        uint32_t y, int dx, int dy, int log2_sz) {
  int step = dy ? (int)stride : dx;
  uint16_t *c = plane + y * stride + x;
  int n = (1 << (log2_sz - 1)) - 1;
  int32_t f[16];
  int i, j;

  for (i = -n; i < n; ++i) {
    int32_t t = (int32_t)c[i * step];
    for (j = -n; j <= n; ++j) {
      int p = hbd_clip3(-(n + 1), n, i + j);
      t += (int32_t)c[p * step];
    }
    f[i + n] = (t + (1 << (log2_sz - 1))) >> log2_sz;
  }
  for (i = -n; i < n; ++i) c[i * step] = (uint16_t)f[i + n];
}

static void hbd_lf_sample(uint16_t *plane, uint32_t stride, uint32_t x,
                          uint32_t y, int dx, int dy, int limit, int blimit,
                          int thresh, int filter_sz, int bd) {
  int step = dy ? (int)stride : dx;
  int sh = bd - 8;
  int flat_thr = 1 << sh;
  uint16_t *c = plane + y * stride + x;
  int reach = dy ? (int)y : (int)x;
  int32_t q0, q1, q2, q3, p0, p1, p2, p3;
  int mask = 0, hev_mask, flat_mask = 0, flat_mask2 = 0;

  if (reach < 4) return;
  if (reach < 8 && filter_sz >= VP9_TX_16X16) filter_sz = VP9_TX_8X8;
  q0 = (int32_t)c[0]; q1 = (int32_t)c[step];
  q2 = (int32_t)c[2 * step]; q3 = (int32_t)c[3 * step];
  p0 = (int32_t)c[-step]; p1 = (int32_t)c[-2 * step];
  p2 = (int32_t)c[-3 * step]; p3 = (int32_t)c[-4 * step];

  mask |= (hbd_abs(p3 - p2) > limit);
  mask |= (hbd_abs(p2 - p1) > limit);
  mask |= (hbd_abs(p1 - p0) > limit);
  mask |= (hbd_abs(q1 - q0) > limit);
  mask |= (hbd_abs(q2 - q1) > limit);
  mask |= (hbd_abs(q3 - q2) > limit);
  mask |= (hbd_abs(p0 - q0) * 2 + (hbd_abs(p1 - q1) >> 1) > blimit);
  if (mask != 0) return;

  hev_mask = (hbd_abs(p1 - p0) > thresh) || (hbd_abs(q1 - q0) > thresh);
  if (filter_sz >= VP9_TX_8X8) {
    int fm = 0;
    fm |= (hbd_abs(p1 - p0) > flat_thr);
    fm |= (hbd_abs(q1 - q0) > flat_thr);
    fm |= (hbd_abs(p2 - p0) > flat_thr);
    fm |= (hbd_abs(q2 - q0) > flat_thr);
    fm |= (hbd_abs(p3 - p0) > flat_thr);
    fm |= (hbd_abs(q3 - q0) > flat_thr);
    flat_mask = (fm == 0);
  }
  if (filter_sz >= VP9_TX_16X16 && flat_mask) {
    int fm2 = 0;
    fm2 |= (hbd_abs((int32_t)c[-8 * step] - p0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[7 * step] - q0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[-7 * step] - p0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[6 * step] - q0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[-6 * step] - p0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[5 * step] - q0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[-5 * step] - p0) > flat_thr);
    fm2 |= (hbd_abs((int32_t)c[4 * step] - q0) > flat_thr);
    flat_mask2 = (fm2 == 0);
  }

  if (filter_sz == VP9_TX_4X4 || !flat_mask) {
    hbd_lf_narrow(plane, stride, x, y, dx, dy, hev_mask, bd);
  } else if (filter_sz == VP9_TX_8X8 || !flat_mask2) {
    hbd_lf_wide(plane, stride, x, y, dx, dy, 3);
  } else {
    hbd_lf_wide(plane, stride, x, y, dx, dy, 4);
  }
}

static int hbd_uv_tx_size(int mi_size, int tx_sz,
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

void vp9_loop_filter_frame_hbd(const struct vp9_lf_hbd_input *in) {
  uint8_t lvl_lut[VP9_MAX_SEGMENTS][4][2];
  const struct vp9_uncompressed_header *uh;
  uint32_t row, col;
  int plane, pass, sharp, shift, bd_shift;

  if (!in || !in->uh || in->uh->loop_filter_level == 0u) return;
  uh = in->uh;
  sharp = (int)uh->loop_filter_sharpness;
  shift = (sharp > 4) ? 2 : ((sharp > 0) ? 1 : 0);
  bd_shift = in->bit_depth - 8;
  hbd_lf_init_lut(in, lvl_lut);

  for (row = 0u; row < in->mi_rows; row += 8u) {
    for (col = 0u; col < in->mi_cols; col += 8u) {
      for (plane = 0; plane < 3; ++plane) {
        uint32_t sub_x = (plane > 0) ? in->uv_sub_x : 0u;
        uint32_t sub_y = (plane > 0) ? in->uv_sub_y : 0u;
        uint32_t stride = (plane == 0) ? in->stride_y : in->stride_uv;
        uint16_t *buf = in->planes[plane];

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
              int is_blk, is_tx, is_32, apply;
              int base_sz, filter_sz, ref, mode, mode_type, lvl;
              int limit, blimit, thresh;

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
              tx_sz = (plane > 0) ? hbd_uv_tx_size(mi_size, (int)in->tx_sizes[mi],
                                                   in->uv_sub_x, in->uv_sub_y)
                                  : (int)in->tx_sizes[mi];
              sb_size = (sub == 0u) ? mi_size
                                    : ((mi_size > VP9_BLOCK_16X16) ? mi_size : VP9_BLOCK_16X16);
              skip = (int)in->skips[mi];
              ref = (int)in->ref_frames[mi * 2u];
              is_intra = (ref <= 0);
              is_blk = (pass == 0)
                           ? ((x % (8u * vp9_num_8x8_w[sb_size])) == 0u)
                           : ((y % (8u * vp9_num_8x8_h[sb_size])) == 0u);
              if (pass == 1 && sub_x == 1u && (in->mi_cols & 1u) &&
                  (edge & 1u) && (x + 8u) >= in->mi_cols * 8u) {
                is_tx = 0;
              } else {
                is_tx = ((edge & ((1u << tx_sz) - 1u)) == 0u);
              }
              is_32 = ((edge & 7u) == 0u);
              apply = (is_blk || (is_tx && (is_intra || !skip)));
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
                limit = hbd_clip3(1, (hi < 1) ? 1 : hi, lvl >> shift);
              } else {
                int v = lvl >> shift;
                limit = (v > 1) ? v : 1;
              }
              blimit = (2 * (lvl + 2) + limit) << bd_shift;
              limit <<= bd_shift;
              thresh = (lvl >> 4) << bd_shift;
              hbd_lf_sample(buf, stride, x >> sub_x, y >> sub_y,
                            dx, dy, limit, blimit, thresh, filter_sz,
                            in->bit_depth);
            }
          }
        }
      }
    }
  }
}

int vp9_frame_to_argb32(const struct vp9_kf_frame *kf, uint32_t *px) {
  uint32_t y, x, sx, sy;
  if (!kf || !px || kf->width == 0u || kf->height == 0u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  sx = (kf->bit_depth == 0u) ? 1u : (uint32_t)kf->subsampling_x;
  sy = (kf->bit_depth == 0u) ? 1u : (uint32_t)kf->subsampling_y;
  if (sx > 1u || sy > 1u) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  if (kf->bit_depth > 8u) {
    uint32_t sh = (uint32_t)(kf->bit_depth - 8u);
    int32_t yo = 16 << sh;
    int32_t cvo = 128 << sh;
    int32_t rnd = 1 << (7u + sh);
    uint32_t rsh = 8u + sh;
    if (!kf->y16 || !kf->u16 || !kf->v16) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    for (y = 0u; y < kf->height; ++y) {
      const uint16_t *yr = kf->y16 + (size_t)y * kf->stride_y;
      const uint16_t *ur = kf->u16 + (size_t)(y >> sy) * kf->stride_uv;
      const uint16_t *vr = kf->v16 + (size_t)(y >> sy) * kf->stride_uv;
      for (x = 0u; x < kf->width; ++x) {
        int32_t c = (int32_t)yr[x] - yo;
        int32_t d = (int32_t)ur[x >> sx] - cvo;
        int32_t e = (int32_t)vr[x >> sx] - cvo;
        px[(size_t)y * kf->width + x] =
            0xFF000000u |
            (hbd_clamp_u8((298 * c + 409 * e + rnd) >> rsh) << 16) |
            (hbd_clamp_u8((298 * c - 100 * d - 208 * e + rnd) >> rsh) << 8) |
            hbd_clamp_u8((298 * c + 516 * d + rnd) >> rsh);
      }
    }
    return CAPY_VIDEO_OK;
  }

  if (!kf->y || !kf->u || !kf->v) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  for (y = 0u; y < kf->height; ++y) {
    const uint8_t *yr = kf->y + (size_t)y * kf->stride_y;
    const uint8_t *ur = kf->u + (size_t)(y >> sy) * kf->stride_uv;
    const uint8_t *vr = kf->v + (size_t)(y >> sy) * kf->stride_uv;
    for (x = 0u; x < kf->width; ++x) {
      int32_t c = (int32_t)yr[x] - 16;
      int32_t d = (int32_t)ur[x >> sx] - 128;
      int32_t e = (int32_t)vr[x >> sx] - 128;
      px[(size_t)y * kf->width + x] =
          0xFF000000u |
          (hbd_clamp_u8((298 * c + 409 * e + 128) >> 8) << 16) |
          (hbd_clamp_u8((298 * c - 100 * d - 208 * e + 128) >> 8) << 8) |
          hbd_clamp_u8((298 * c + 516 * d + 128) >> 8);
    }
  }
  return CAPY_VIDEO_OK;
}

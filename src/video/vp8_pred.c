/* RFC 6386 VP8 intra prediction, 6-tap sub-pixel MC, and loop filter. */
#include "internal/vp8_internal.h"
#include "internal/vp8_tables.h"

static inline uint8_t vp8p_clip8(int v) {
  return v < 0 ? 0u : (v > 255 ? 255u : (uint8_t)v);
}

static inline int vp8p_iabs(int v) { return v < 0 ? -v : v; }

static inline uint8_t vp8p_avg2(int a, int b) {
  return (uint8_t)((a + b + 1) >> 1);
}

static inline uint8_t vp8p_avg3(int a, int b, int c) {
  return (uint8_t)((a + 2 * b + c + 2) >> 2);
}

static inline int vp8p_clamp_coord(int v, int max_v) {
  return v < 0 ? 0 : (v >= max_v ? max_v - 1 : v);
}

void vp8_p_pred_intra_nxn(uint8_t *dst, uint32_t stride, int sz, int mode,
                          uint32_t mbx, uint32_t mby) {
  int x, y;
  int has_top = (mby > 0u), has_left = (mbx > 0u);
  if (mode == VP8_DC_PRED) {
    int dc = 128;
    if (has_top || has_left) {
      int sum = 0, shift = (sz == 16 ? 4 : 3);
      if (has_top) for (x = 0; x < sz; ++x) sum += dst[-(int)stride + x];
      if (has_left) for (y = 0; y < sz; ++y) sum += dst[y * (int)stride - 1];
      if (has_top && has_left) dc = (sum + sz) >> (shift + 1);
      else dc = (sum + (sz >> 1)) >> shift;
    }
    for (y = 0; y < sz; ++y)
      for (x = 0; x < sz; ++x)
        dst[(uint32_t)y * stride + (uint32_t)x] = (uint8_t)dc;
  } else if (mode == VP8_V_PRED) {
    for (y = 0; y < sz; ++y)
      for (x = 0; x < sz; ++x)
        dst[(uint32_t)y * stride + (uint32_t)x] =
            has_top ? dst[-(int)stride + x] : 127u;
  } else if (mode == VP8_H_PRED) {
    for (y = 0; y < sz; ++y) {
      uint8_t lv = has_left ? dst[y * (int)stride - 1] : 129u;
      for (x = 0; x < sz; ++x)
        dst[(uint32_t)y * stride + (uint32_t)x] = lv;
    }
  } else { /* TM_PRED */
    int tl = (has_top && has_left) ? (int)dst[-(int)stride - 1]
             : (has_top ? 129 : 127);
    for (y = 0; y < sz; ++y) {
      int lv = has_left ? (int)dst[y * (int)stride - 1] : 129;
      for (x = 0; x < sz; ++x) {
        int tv = has_top ? (int)dst[-(int)stride + x] : 127;
        dst[(uint32_t)y * stride + (uint32_t)x] = vp8p_clip8(lv + tv - tl);
      }
    }
  }
}

void vp8_p_pred_intra_4x4(uint8_t *dst, uint32_t stride, int mode,
                          int has_top, int has_left, const uint8_t tr[4]) {
  uint8_t a[8], l[4], tl;
  int i, x, y;
  for (i = 0; i < 4; ++i) a[i] = has_top ? dst[-(int)stride + i] : 127u;
  for (i = 4; i < 8; ++i) a[i] = tr ? tr[i - 4] : (has_top ? a[3] : 127u);
  for (i = 0; i < 4; ++i) l[i] = has_left ? dst[i * (int)stride - 1] : 129u;
  tl = (has_top && has_left) ? dst[-(int)stride - 1] : (has_top ? 129u : 127u);
  if (mode == 0) {
    uint8_t dc = (uint8_t)((4 + a[0] + a[1] + a[2] + a[3] + l[0] + l[1] + l[2] + l[3]) >> 3);
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = dc;
  } else if (mode == 1) {
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x)
        dst[(uint32_t)y * stride + (uint32_t)x] = vp8p_clip8((int)l[y] + (int)a[x] - (int)tl);
  } else if (mode == 2) {
    uint8_t p[4] = {vp8p_avg3(tl, a[0], a[1]), vp8p_avg3(a[0], a[1], a[2]),
                    vp8p_avg3(a[1], a[2], a[3]), vp8p_avg3(a[2], a[3], a[4])};
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = p[x];
  } else if (mode == 3) {
    uint8_t p[4] = {vp8p_avg3(tl, l[0], l[1]), vp8p_avg3(l[0], l[1], l[2]),
                    vp8p_avg3(l[1], l[2], l[3]), vp8p_avg3(l[2], l[3], l[3])};
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = p[y];
  } else if (mode == 6) { /* B_LD_PRED (matches webp_vp8_tables.h ordering) */
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int k = x + y;
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (k == 6) ? vp8p_avg3(a[6], a[7], a[7]) : vp8p_avg3(a[k], a[k + 1], a[k + 2]);
      }
  } else if (mode == 4) { /* B_RD_PRED */
    uint8_t e[9] = {l[3], l[2], l[1], l[0], tl, a[0], a[1], a[2], a[3]};
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int k = 4 + x - y;
        dst[(uint32_t)y * stride + (uint32_t)x] = vp8p_avg3(e[k - 1], e[k], e[k + 1]);
      }
  } else if (mode == 5) { /* B_VR_PRED */
    uint8_t e[9] = {l[3], l[2], l[1], l[0], tl, a[0], a[1], a[2], a[3]};
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int z = 2 * x - y;
        uint8_t v = (z == 0 || z == 2 || z == 4 || z == 6) ? vp8p_avg2(e[4 + (z >> 1)], e[5 + (z >> 1)])
                    : (z == 1 || z == 3 || z == 5) ? vp8p_avg3(e[4 + (z >> 1)], e[5 + (z >> 1)], e[6 + (z >> 1)])
                    : (z == -1) ? vp8p_avg3(l[0], tl, a[0])
                    : (z == -2) ? vp8p_avg3(l[1], l[0], tl)
                    : vp8p_avg3(l[2], l[1], l[0]);
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  } else if (mode == 7) { /* B_VL_PRED (RFC 6386 §12.3) */
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int k = x + (y >> 1);
        uint8_t v = (y == 2 && x == 3) ? vp8p_avg3(a[4], a[5], a[6])
                  : (y == 3 && x == 3) ? vp8p_avg3(a[5], a[6], a[7])
                  : (y & 1) ? vp8p_avg3(a[k], a[k + 1], a[k + 2])
                  : vp8p_avg2(a[k], a[k + 1]);
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  } else if (mode == 8) {
    uint8_t e[9] = {l[3], l[2], l[1], l[0], tl, a[0], a[1], a[2], a[3]};
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int z = 2 * y - x;
        uint8_t v = (z == 0 || z == 2 || z == 4 || z == 6) ? vp8p_avg2(e[4 - (z >> 1)], e[3 - (z >> 1)])
                    : (z == 1 || z == 3 || z == 5) ? vp8p_avg3(e[4 - ((z + 1) >> 1) - 1], e[4 - ((z + 1) >> 1)], e[5 - ((z + 1) >> 1)])
                    : (z == -1) ? vp8p_avg3(l[0], tl, a[0])
                    : (z == -2) ? vp8p_avg3(tl, a[0], a[1])
                    : vp8p_avg3(a[0], a[1], a[2]);
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  } else {
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int z = x + 2 * y;
        uint8_t v = (z == 0 || z == 2 || z == 4) ? vp8p_avg2(l[z >> 1], l[(z >> 1) + 1])
                    : (z == 1 || z == 3) ? vp8p_avg3(l[z >> 1], l[(z >> 1) + 1], l[(z >> 1) + 2])
                    : (z == 5) ? vp8p_avg3(l[2], l[3], l[3])
                    : l[3];
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  }
}

/* Separable 6-tap bicubic interpolation (RFC 6386 §18.2) with edge clamping. */
static void vp8_p_mc_sixtap(const uint8_t *ref, uint32_t stride,
                            int ref_w, int ref_h, int sx, int sy,
                            int mx, int my, int bw, int bh,
                            uint8_t *dst, uint32_t dst_stride) {
  int y, x, k;
  const int16_t *fx = k_vp8p_subpel_filters[mx];
  const int16_t *fy = k_vp8p_subpel_filters[my];
  if (mx == 0 && my == 0) {
    for (y = 0; y < bh; ++y) {
      int ry = vp8p_clamp_coord(sy + y, ref_h);
      const uint8_t *row = ref + (size_t)ry * stride;
      uint8_t *drow = dst + (size_t)y * dst_stride;
      for (x = 0; x < bw; ++x)
        drow[x] = row[vp8p_clamp_coord(sx + x, ref_w)];
    }
    return;
  }
  uint8_t tmp[21][16]; /* max bh=16 -> bh+5=21 rows, max bw=16 */
  int tmp_h = (my != 0) ? (bh + 5) : bh;
  int y_off = (my != 0) ? -2 : 0;
  for (y = 0; y < tmp_h; ++y) {
    int ry = vp8p_clamp_coord(sy + y + y_off, ref_h);
    const uint8_t *row = ref + (size_t)ry * stride;
    if (mx == 0) {
      for (x = 0; x < bw; ++x)
        tmp[y][x] = row[vp8p_clamp_coord(sx + x, ref_w)];
    } else {
      for (x = 0; x < bw; ++x) {
        int acc = 0;
        for (k = 0; k < 6; ++k)
          acc += (int)row[vp8p_clamp_coord(sx + x + k - 2, ref_w)] * (int)fx[k];
        tmp[y][x] = vp8p_clip8((acc + 64) >> 7);
      }
    }
  }
  if (my == 0) {
    for (y = 0; y < bh; ++y) {
      uint8_t *drow = dst + (size_t)y * dst_stride;
      for (x = 0; x < bw; ++x) drow[x] = tmp[y][x];
    }
    return;
  }
  for (y = 0; y < bh; ++y) {
    uint8_t *drow = dst + (size_t)y * dst_stride;
    for (x = 0; x < bw; ++x) {
      int acc = 0;
      for (k = 0; k < 6; ++k) acc += (int)tmp[y + k][x] * (int)fy[k];
      drow[x] = vp8p_clip8((acc + 64) >> 7);
    }
  }
}

static inline int vp8p_asr(int v, int s) {
  return v >= 0 ? (v >> s) : -(((-v) + ((1 << s) - 1)) >> s);
}

void vp8_p_mc_luma(const uint8_t *ref, uint32_t stride, int ref_w, int ref_h,
                   int base_x, int base_y, int bw, int bh,
                   struct vp8_mv mv, uint8_t *dst, uint32_t dst_stride) {
  int dx = vp8p_asr((int)mv.col, 3);
  int dy = vp8p_asr((int)mv.row, 3);
  int mx = (int)mv.col - dx * 8;
  int my = (int)mv.row - dy * 8;
  vp8_p_mc_sixtap(ref, stride, ref_w, ref_h, base_x + dx, base_y + dy, mx, my,
                  bw, bh, dst, dst_stride);
}

void vp8_p_mc_chroma(const uint8_t *ref, uint32_t stride, int ref_w, int ref_h,
                     int base_x, int base_y, int bw, int bh,
                     int mv_row_8, int mv_col_8,
                     uint8_t *dst, uint32_t dst_stride) {
  int dx = vp8p_asr(mv_col_8, 3);
  int dy = vp8p_asr(mv_row_8, 3);
  int mx = mv_col_8 - dx * 8;
  int my = mv_row_8 - dy * 8;
  vp8_p_mc_sixtap(ref, stride, ref_w, ref_h, base_x + dx, base_y + dy, mx, my,
                  bw, bh, dst, dst_stride);
}

/* ---- RFC 6386 §15 In-Loop Deblocking Filter ---- */

static inline int8_t vp8p_clip_s8(int v) {
  return (int8_t)(v < -128 ? -128 : (v > 127 ? 127 : v));
}

static int vp8p_hevm(int p1, int p0, int q0, int q1, int hev_t) {
  return vp8p_iabs(p1 - p0) > hev_t || vp8p_iabs(q1 - q0) > hev_t;
}

static int vp8p_filter_mask(int lim, int blim, int p3, int p2, int p1, int p0,
                            int q0, int q1, int q2, int q3) {
  return vp8p_iabs(p3 - p2) <= lim && vp8p_iabs(p2 - p1) <= lim &&
         vp8p_iabs(p1 - p0) <= lim && vp8p_iabs(q1 - q0) <= lim &&
         vp8p_iabs(q2 - q1) <= lim && vp8p_iabs(q3 - q2) <= lim &&
         (vp8p_iabs(p0 - q0) * 2 + (vp8p_iabs(p1 - q1) >> 1)) <= blim;
}

static void vp8p_common_adjust(int use_outer, int upd_outer, uint8_t *p1,
                               uint8_t *p0, uint8_t *q0, uint8_t *q1) {
  int a = vp8p_clip_s8((use_outer ? vp8p_clip_s8((int)*p1 - (int)*q1) : 0) +
                       3 * ((int)*q0 - (int)*p0));
  int b = vp8p_asr(vp8p_clip_s8(a + 3), 3);
  int c = vp8p_asr(vp8p_clip_s8(a + 4), 3);
  *q0 = vp8p_clip8((int)*q0 - c);
  *p0 = vp8p_clip8((int)*p0 + b);
  if (upd_outer) {
    int d = vp8p_asr(c + 1, 1);
    *p1 = vp8p_clip8((int)*p1 + d);
    *q1 = vp8p_clip8((int)*q1 - d);
  }
}

static void vp8p_filter_sub_edge(uint8_t *p, int step, int simple,
                                 int blim, int lim, int hev_t) {
  int hev;
  if (simple) {
    if (vp8p_iabs((int)p[-step] - (int)p[0]) * 2 +
            (vp8p_iabs((int)p[-2 * step] - (int)p[step]) >> 1) <= blim) {
      vp8p_common_adjust(0, 0, &p[-2 * step], &p[-step], &p[0], &p[step]);
    }
    return;
  }
  if (!vp8p_filter_mask(lim, blim, p[-4 * step], p[-3 * step], p[-2 * step],
                        p[-step], p[0], p[step], p[2 * step], p[3 * step]))
    return;
  hev = vp8p_hevm(p[-2 * step], p[-step], p[0], p[step], hev_t);
  vp8p_common_adjust(hev, !hev, &p[-2 * step], &p[-step], &p[0], &p[step]);
}

static void vp8p_filter_mb_edge(uint8_t *p, int step, int simple,
                                int blim, int lim, int hev_t) {
  if (simple) {
    if (vp8p_iabs((int)p[-step] - (int)p[0]) * 2 +
            (vp8p_iabs((int)p[-2 * step] - (int)p[step]) >> 1) <= blim) {
      vp8p_common_adjust(0, 0, &p[-2 * step], &p[-step], &p[0], &p[step]);
    }
    return;
  }
  if (!vp8p_filter_mask(lim, blim, p[-4 * step], p[-3 * step], p[-2 * step],
                        p[-step], p[0], p[step], p[2 * step], p[3 * step]))
    return;
  if (!vp8p_hevm(p[-2 * step], p[-step], p[0], p[step], hev_t)) {
    int w = vp8p_clip_s8(vp8p_clip_s8((int)p[-2 * step] - (int)p[step]) +
                         3 * ((int)p[0] - (int)p[-step]));
    int a = vp8p_asr(27 * w + 63, 7);
    p[0] = vp8p_clip8((int)p[0] - a);
    p[-step] = vp8p_clip8((int)p[-step] + a);
    a = vp8p_asr(18 * w + 63, 7);
    p[step] = vp8p_clip8((int)p[step] - a);
    p[-2 * step] = vp8p_clip8((int)p[-2 * step] + a);
    a = vp8p_asr(9 * w + 63, 7);
    p[2 * step] = vp8p_clip8((int)p[2 * step] - a);
    p[-3 * step] = vp8p_clip8((int)p[-3 * step] + a);
  } else {
    vp8p_common_adjust(1, 0, &p[-2 * step], &p[-step], &p[0], &p[step]);
  }
}

void vp8_p_loop_filter(struct vp8_yuv_buf *fb, const struct vp8_mb_info *mbs,
                       int filter_type, int lf_level, int sharpness,
                       int seg_enabled, int seg_abs, const int seg_lf[4],
                       int delta_enabled, const int ref_delta[4],
                       const int mode_delta[4]) {
  uint32_t mby, mbx;
  if (lf_level <= 0) return;
  for (mby = 0u; mby < fb->mb_h; ++mby) {
    for (mbx = 0u; mbx < fb->mb_w; ++mbx) {
      const struct vp8_mb_info *mb = &mbs[(size_t)mby * fb->mb_w + mbx];
      int lvl = lf_level;
      if (seg_enabled)
        lvl = seg_abs ? seg_lf[mb->seg_id & 3] : lvl + seg_lf[mb->seg_id & 3];
      if (lvl < 0) lvl = 0; else if (lvl > 63) lvl = 63;
      if (delta_enabled) {
        lvl += ref_delta[mb->ref_frame & 3];
        if (mb->ref_frame == VP8_REF_INTRA) {
          if (mb->y_mode == VP8_B_PRED) lvl += mode_delta[0];
        } else {
          if (mb->y_mode == VP8_ZEROMV) lvl += mode_delta[1];
          else if (mb->y_mode == VP8_SPLITMV) lvl += mode_delta[3];
          else lvl += mode_delta[2];
        }
        if (lvl < 0) lvl = 0; else if (lvl > 63) lvl = 63;
      }
      if (lvl == 0) continue;

      int lim = lvl;
      if (sharpness > 0) {
        lim >>= (sharpness > 4) ? 2 : 1;
        if (lim > 9 - sharpness) lim = 9 - sharpness;
      }
      if (lim < 1) lim = 1;
      int mb_blim = ((lvl + 2) * 2) + lim;
      int sub_blim = (lvl * 2) + lim;
      int hev_t = (lvl >= 40) ? 2 : (lvl >= 15 ? 1 : 0);
      int do_sub = !(mb->ref_frame != VP8_REF_INTRA && mb->skip_coeff &&
                     mb->y_mode != VP8_SPLITMV);
      uint32_t ys = fb->y_stride, uvs = fb->uv_stride, i, e;
      uint8_t *yp = fb->y + (size_t)(mby * 16u) * ys + mbx * 16u;
      uint8_t *up = fb->u + (size_t)(mby * 8u) * uvs + mbx * 8u;
      uint8_t *vp = fb->v + (size_t)(mby * 8u) * uvs + mbx * 8u;

      if (mbx > 0u) {
        for (i = 0u; i < 16u; ++i)
          vp8p_filter_mb_edge(yp + (size_t)i * ys, 1, filter_type, mb_blim, lim, hev_t);
        for (i = 0u; i < 8u; ++i) {
          vp8p_filter_mb_edge(up + (size_t)i * uvs, 1, filter_type, mb_blim, lim, hev_t);
          vp8p_filter_mb_edge(vp + (size_t)i * uvs, 1, filter_type, mb_blim, lim, hev_t);
        }
      }
      if (do_sub) {
        for (e = 4u; e < 16u; e += 4u)
          for (i = 0u; i < 16u; ++i)
            vp8p_filter_sub_edge(yp + (size_t)i * ys + e, 1, filter_type, sub_blim, lim, hev_t);
        for (i = 0u; i < 8u; ++i) {
          vp8p_filter_sub_edge(up + (size_t)i * uvs + 4u, 1, filter_type, sub_blim, lim, hev_t);
          vp8p_filter_sub_edge(vp + (size_t)i * uvs + 4u, 1, filter_type, sub_blim, lim, hev_t);
        }
      }
      if (mby > 0u) {
        for (i = 0u; i < 16u; ++i)
          vp8p_filter_mb_edge(yp + i, (int)ys, filter_type, mb_blim, lim, hev_t);
        for (i = 0u; i < 8u; ++i) {
          vp8p_filter_mb_edge(up + i, (int)uvs, filter_type, mb_blim, lim, hev_t);
          vp8p_filter_mb_edge(vp + i, (int)uvs, filter_type, mb_blim, lim, hev_t);
        }
      }
      if (do_sub) {
        for (e = 4u; e < 16u; e += 4u)
          for (i = 0u; i < 16u; ++i)
            vp8p_filter_sub_edge(yp + (size_t)e * ys + i, (int)ys, filter_type, sub_blim, lim, hev_t);
        for (i = 0u; i < 8u; ++i) {
          vp8p_filter_sub_edge(up + (size_t)4u * uvs + i, (int)uvs, filter_type, sub_blim, lim, hev_t);
          vp8p_filter_sub_edge(vp + (size_t)4u * uvs + i, (int)uvs, filter_type, sub_blim, lim, hev_t);
        }
      }
    }
  }
}

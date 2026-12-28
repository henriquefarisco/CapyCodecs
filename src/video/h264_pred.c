#include "internal/h264_internal.h"

static uint8_t avg2(uint8_t a, uint8_t b) {
  return (uint8_t)(((uint32_t)a + (uint32_t)b + 1u) >> 1);
}

static uint8_t avg3(uint8_t a, uint8_t b, uint8_t c) {
  return (uint8_t)(((uint32_t)a + 2u * (uint32_t)b + (uint32_t)c + 2u) >> 2);
}

void h264_intra4x4_pred(uint8_t *dst, uint32_t stride, int mode, int has_top,
                        int has_left, int has_tr, int has_tl,
                        const uint8_t *top, const uint8_t *left, uint8_t tl) {
  uint8_t t[8], l[4];
  int x, y;
  (void)has_tl;
  for (x = 0; x < 4; ++x) t[x] = has_top ? top[x] : 128u;
  for (x = 4; x < 8; ++x) t[x] = (has_top && has_tr) ? top[x] : t[3];
  for (y = 0; y < 4; ++y) l[y] = has_left ? left[y] : 128u;

  if (mode == 0) { /* Vertical */
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = t[x];
    }
  } else if (mode == 1) { /* Horizontal */
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = l[y];
    }
  } else if (mode == 2) { /* DC */
    uint32_t sum = 0u, dc = 128u;
    if (has_top && has_left) {
      for (x = 0; x < 4; ++x) sum += (uint32_t)t[x] + (uint32_t)l[x];
      dc = (sum + 4u) >> 3;
    } else if (has_top) {
      for (x = 0; x < 4; ++x) sum += (uint32_t)t[x];
      dc = (sum + 2u) >> 2;
    } else if (has_left) {
      for (y = 0; y < 4; ++y) sum += (uint32_t)l[y];
      dc = (sum + 2u) >> 2;
    }
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = (uint8_t)dc;
    }
  } else if (mode == 3) { /* Diagonal Down-Left */
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) {
        int i = x + y;
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (x == 3 && y == 3) ? avg3(t[6], t[7], t[7])
                               : avg3(t[i], t[i + 1], t[i + 2]);
      }
    }
  } else if (mode == 4) { /* Diagonal Down-Right */
    uint8_t p[9];
    p[0] = l[3]; p[1] = l[2]; p[2] = l[1]; p[3] = l[0]; p[4] = tl;
    p[5] = t[0]; p[6] = t[1]; p[7] = t[2]; p[8] = t[3];
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) {
        int idx = 4 + x - y;
        dst[(uint32_t)y * stride + (uint32_t)x] =
            avg3(p[idx - 1], p[idx], p[idx + 1]);
      }
    }
  } else if (mode == 5) { /* Vertical-Right */
    uint8_t p[9];
    p[0] = l[3]; p[1] = l[2]; p[2] = l[1]; p[3] = l[0]; p[4] = tl;
    p[5] = t[0]; p[6] = t[1]; p[7] = t[2]; p[8] = t[3];
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) {
        int zvr = 2 * x - y;
        if (zvr == 0 || zvr == 2 || zvr == 4 || zvr == 6) {
          int k = 4 + (zvr >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = avg2(p[k], p[k + 1]);
        } else if (zvr == 1 || zvr == 3 || zvr == 5) {
          int k = 4 + ((zvr - 1) >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(p[k], p[k + 1], p[k + 2]);
        } else if (zvr == -1) {
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(l[0], tl, t[0]);
        } else { /* zvr == -2, -3 */
          int k = 4 + zvr;
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(p[k], p[k + 1], p[k + 2]);
        }
      }
    }
  } else if (mode == 6) { /* Horizontal-Down */
    uint8_t p[9];
    p[0] = l[3]; p[1] = l[2]; p[2] = l[1]; p[3] = l[0]; p[4] = tl;
    p[5] = t[0]; p[6] = t[1]; p[7] = t[2]; p[8] = t[3];
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) {
        int zhd = 2 * y - x;
        if (zhd == 0 || zhd == 2 || zhd == 4 || zhd == 6) {
          int k = 4 - (zhd >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = avg2(p[k - 1], p[k]);
        } else if (zhd == 1 || zhd == 3 || zhd == 5) {
          int k = 4 - ((zhd + 1) >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(p[k - 1], p[k], p[k + 1]);
        } else if (zhd == -1) {
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(l[0], tl, t[0]);
        } else { /* zhd == -2, -3 */
          int k = 4 - zhd;
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(p[k - 2], p[k - 1], p[k]);
        }
      }
    }
  } else if (mode == 7) { /* Vertical-Left */
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) {
        int i = x + (y >> 1);
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (y & 1) ? avg3(t[i], t[i + 1], t[i + 2]) : avg2(t[i], t[i + 1]);
      }
    }
  } else { /* mode == 8: Horizontal-Up */
    for (y = 0; y < 4; ++y) {
      for (x = 0; x < 4; ++x) {
        int zhu = x + 2 * y;
        if (zhu == 0 || zhu == 2 || zhu == 4) {
          int k = zhu >> 1;
          dst[(uint32_t)y * stride + (uint32_t)x] = avg2(l[k], l[k + 1]);
        } else if (zhu == 1 || zhu == 3) {
          int k = zhu >> 1;
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(l[k], l[k + 1], l[k + 2]);
        } else if (zhu == 5) {
          dst[(uint32_t)y * stride + (uint32_t)x] = avg3(l[2], l[3], l[3]);
        } else {
          dst[(uint32_t)y * stride + (uint32_t)x] = l[3];
        }
      }
    }
  }
}

void h264_intra16x16_pred(uint8_t *dst, uint32_t stride, int mode, int has_top,
                          int has_left, const uint8_t *top, const uint8_t *left,
                          uint8_t tl) {
  int x, y;
  if (mode == 0) { /* Vertical */
    for (y = 0; y < 16; ++y) {
      for (x = 0; x < 16; ++x) {
        dst[(uint32_t)y * stride + (uint32_t)x] = has_top ? top[x] : 128u;
      }
    }
  } else if (mode == 1) { /* Horizontal */
    for (y = 0; y < 16; ++y) {
      uint8_t v = has_left ? left[y] : 128u;
      for (x = 0; x < 16; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = v;
    }
  } else if (mode == 2) { /* DC */
    uint32_t sum = 0u, dc = 128u;
    if (has_top && has_left) {
      for (x = 0; x < 16; ++x) sum += (uint32_t)top[x] + (uint32_t)left[x];
      dc = (sum + 16u) >> 5;
    } else if (has_top) {
      for (x = 0; x < 16; ++x) sum += (uint32_t)top[x];
      dc = (sum + 8u) >> 4;
    } else if (has_left) {
      for (y = 0; y < 16; ++y) sum += (uint32_t)left[y];
      dc = (sum + 8u) >> 4;
    }
    for (y = 0; y < 16; ++y) {
      for (x = 0; x < 16; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = (uint8_t)dc;
    }
  } else { /* mode == 3: Plane */
    int32_t H = 0, V = 0, a, b, c;
    for (x = 0; x < 8; ++x) {
      int32_t t_hi = (int32_t)top[8 + x];
      int32_t t_lo = (x == 7) ? (int32_t)tl : (int32_t)top[6 - x];
      int32_t l_hi = (int32_t)left[8 + x];
      int32_t l_lo = (x == 7) ? (int32_t)tl : (int32_t)left[6 - x];
      H += (x + 1) * (t_hi - t_lo);
      V += (x + 1) * (l_hi - l_lo);
    }
    a = 16 * ((int32_t)top[15] + (int32_t)left[15]);
    b = h264_asr(5 * H + 32, 6);
    c = h264_asr(5 * V + 32, 6);
    for (y = 0; y < 16; ++y) {
      for (x = 0; x < 16; ++x) {
        int32_t v = h264_asr(a + b * (x - 7) + c * (y - 7) + 16, 5);
        dst[(uint32_t)y * stride + (uint32_t)x] = h264_clip_u8(v);
      }
    }
  }
}

void h264_intra_chroma_pred(uint8_t *dst, uint32_t stride, int mode,
                            int has_top, int has_left, const uint8_t *top,
                            const uint8_t *left, uint8_t tl) {
  int x, y;
  if (mode == 0) { /* DC per 4x4 subblock */
    uint8_t dc[4];
    uint32_t t0 = 0u, t1 = 0u, l0 = 0u, l1 = 0u;
    if (has_top) {
      for (x = 0; x < 4; ++x) { t0 += top[x]; t1 += top[4 + x]; }
    }
    if (has_left) {
      for (y = 0; y < 4; ++y) { l0 += left[y]; l1 += left[4 + y]; }
    }
    if (has_top && has_left) {
      dc[0] = (uint8_t)((t0 + l0 + 4u) >> 3);
      dc[1] = (uint8_t)((t1 + 2u) >> 2);
      dc[2] = (uint8_t)((l1 + 2u) >> 2);
      dc[3] = (uint8_t)((t1 + l1 + 4u) >> 3);
    } else if (has_top) {
      dc[0] = dc[2] = (uint8_t)((t0 + 2u) >> 2);
      dc[1] = dc[3] = (uint8_t)((t1 + 2u) >> 2);
    } else if (has_left) {
      dc[0] = dc[1] = (uint8_t)((l0 + 2u) >> 2);
      dc[2] = dc[3] = (uint8_t)((l1 + 2u) >> 2);
    } else {
      dc[0] = dc[1] = dc[2] = dc[3] = 128u;
    }
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        dst[(uint32_t)y * stride + (uint32_t)x] = dc[(y >= 4 ? 2 : 0) + (x >= 4 ? 1 : 0)];
      }
    }
  } else if (mode == 1) { /* Horizontal */
    for (y = 0; y < 8; ++y) {
      uint8_t v = has_left ? left[y] : 128u;
      for (x = 0; x < 8; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = v;
    }
  } else if (mode == 2) { /* Vertical */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        dst[(uint32_t)y * stride + (uint32_t)x] = has_top ? top[x] : 128u;
      }
    }
  } else { /* mode == 3: Plane */
    int32_t H = 0, V = 0, a, b, c;
    for (x = 0; x < 4; ++x) {
      int32_t t_hi = (int32_t)top[4 + x];
      int32_t t_lo = (x == 3) ? (int32_t)tl : (int32_t)top[2 - x];
      int32_t l_hi = (int32_t)left[4 + x];
      int32_t l_lo = (x == 3) ? (int32_t)tl : (int32_t)left[2 - x];
      H += (x + 1) * (t_hi - t_lo);
      V += (x + 1) * (l_hi - l_lo);
    }
    a = 16 * ((int32_t)top[7] + (int32_t)left[7]);
    b = h264_asr(17 * H + 16, 5);
    c = h264_asr(17 * V + 16, 5);
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int32_t v = h264_asr(a + b * (x - 3) + c * (y - 3) + 16, 5);
        dst[(uint32_t)y * stride + (uint32_t)x] = h264_clip_u8(v);
      }
    }
  }
}

static uint8_t ref_px(const uint8_t *ref, uint32_t w, uint32_t h, int32_t x,
                      int32_t y) {
  if (x < 0) x = 0;
  else if ((uint32_t)x >= w) x = (int32_t)(w - 1u);
  if (y < 0) y = 0;
  else if ((uint32_t)y >= h) y = (int32_t)(h - 1u);
  return ref[(uint32_t)y * w + (uint32_t)x];
}

static int32_t tap6_h(const uint8_t *ref, uint32_t w, uint32_t h, int32_t x,
                      int32_t y) {
  return (int32_t)ref_px(ref, w, h, x - 2, y) -
         5 * (int32_t)ref_px(ref, w, h, x - 1, y) +
         20 * (int32_t)ref_px(ref, w, h, x, y) +
         20 * (int32_t)ref_px(ref, w, h, x + 1, y) -
         5 * (int32_t)ref_px(ref, w, h, x + 2, y) +
         (int32_t)ref_px(ref, w, h, x + 3, y);
}

static int32_t tap6_v(const uint8_t *ref, uint32_t w, uint32_t h, int32_t x,
                      int32_t y) {
  return (int32_t)ref_px(ref, w, h, x, y - 2) -
         5 * (int32_t)ref_px(ref, w, h, x, y - 1) +
         20 * (int32_t)ref_px(ref, w, h, x, y) +
         20 * (int32_t)ref_px(ref, w, h, x, y + 1) -
         5 * (int32_t)ref_px(ref, w, h, x, y + 2) +
         (int32_t)ref_px(ref, w, h, x, y + 3);
}

static uint8_t half_h(const uint8_t *ref, uint32_t w, uint32_t h, int32_t x,
                      int32_t y) {
  return h264_clip_u8(h264_asr(tap6_h(ref, w, h, x, y) + 16, 5));
}

static uint8_t half_v(const uint8_t *ref, uint32_t w, uint32_t h, int32_t x,
                      int32_t y) {
  return h264_clip_u8(h264_asr(tap6_v(ref, w, h, x, y) + 16, 5));
}

static uint8_t half_hv(const uint8_t *ref, uint32_t w, uint32_t h, int32_t x,
                       int32_t y) {
  int32_t s = tap6_v(ref, w, h, x - 2, y) - 5 * tap6_v(ref, w, h, x - 1, y) +
              20 * tap6_v(ref, w, h, x, y) + 20 * tap6_v(ref, w, h, x + 1, y) -
              5 * tap6_v(ref, w, h, x + 2, y) + tap6_v(ref, w, h, x + 3, y);
  return h264_clip_u8(h264_asr(s + 512, 10));
}

void h264_mc_luma(uint8_t *dst, uint32_t dst_stride, const uint8_t *ref,
                  uint32_t ref_w, uint32_t ref_h, int32_t x_qpel,
                  int32_t y_qpel, int bw, int bh) {
  int32_t ix = h264_asr(x_qpel, 2);
  int32_t iy = h264_asr(y_qpel, 2);
  int dx = (int)(x_qpel & 3);
  int dy = (int)(y_qpel & 3);
  int x, y;

  for (y = 0; y < bh; ++y) {
    for (x = 0; x < bw; ++x) {
      int32_t rx = ix + x, ry = iy + y;
      uint8_t v;
      if (dx == 0 && dy == 0) v = ref_px(ref, ref_w, ref_h, rx, ry);
      else if (dy == 0) {
        uint8_t hh = half_h(ref, ref_w, ref_h, rx, ry);
        if (dx == 2) v = hh;
        else v = avg2(ref_px(ref, ref_w, ref_h, rx + (dx == 3 ? 1 : 0), ry), hh);
      } else if (dx == 0) {
        uint8_t hv = half_v(ref, ref_w, ref_h, rx, ry);
        if (dy == 2) v = hv;
        else v = avg2(ref_px(ref, ref_w, ref_h, rx, ry + (dy == 3 ? 1 : 0)), hv);
      } else if (dx == 2 && dy == 2) {
        v = half_hv(ref, ref_w, ref_h, rx, ry);
      } else if (dy == 2) {
        v = avg2(half_hv(ref, ref_w, ref_h, rx, ry),
                 half_v(ref, ref_w, ref_h, rx + (dx == 3 ? 1 : 0), ry));
      } else if (dx == 2) {
        v = avg2(half_hv(ref, ref_w, ref_h, rx, ry),
                 half_h(ref, ref_w, ref_h, rx, ry + (dy == 3 ? 1 : 0)));
      } else {
        uint8_t hh = half_h(ref, ref_w, ref_h, rx, ry + (dy == 3 ? 1 : 0));
        uint8_t hv = half_v(ref, ref_w, ref_h, rx + (dx == 3 ? 1 : 0), ry);
        v = avg2(hh, hv);
      }
      dst[(uint32_t)y * dst_stride + (uint32_t)x] = v;
    }
  }
}

void h264_mc_chroma(uint8_t *dst, uint32_t dst_stride, const uint8_t *ref,
                    uint32_t ref_w, uint32_t ref_h, int32_t x_ep,
                    int32_t y_ep, int bw, int bh) {
  int32_t ix = h264_asr(x_ep, 3);
  int32_t iy = h264_asr(y_ep, 3);
  int32_t dx = x_ep & 7;
  int32_t dy = y_ep & 7;
  int32_t w00 = (8 - dx) * (8 - dy), w10 = dx * (8 - dy);
  int32_t w01 = (8 - dx) * dy, w11 = dx * dy;
  int x, y;

  for (y = 0; y < bh; ++y) {
    for (x = 0; x < bw; ++x) {
      int32_t rx = ix + x, ry = iy + y;
      int32_t s = w00 * (int32_t)ref_px(ref, ref_w, ref_h, rx, ry) +
                  w10 * (int32_t)ref_px(ref, ref_w, ref_h, rx + 1, ry) +
                  w01 * (int32_t)ref_px(ref, ref_w, ref_h, rx, ry + 1) +
                  w11 * (int32_t)ref_px(ref, ref_w, ref_h, rx + 1, ry + 1);
      dst[(uint32_t)y * dst_stride + (uint32_t)x] = (uint8_t)((s + 32) >> 6);
    }
  }
}

void h264_weight_uni(uint8_t *dst, uint32_t stride, int bw, int bh,
                     int log2_denom, int32_t w, int32_t o) {
  int x, y;
  int32_t rnd = (log2_denom > 0) ? (1 << (log2_denom - 1)) : 0;
  for (y = 0; y < bh; ++y) {
    uint8_t *row = dst + (uint32_t)y * stride;
    for (x = 0; x < bw; ++x) {
      int32_t v = (log2_denom > 0)
                      ? h264_asr((int32_t)row[x] * w + rnd, log2_denom) + o
                      : (int32_t)row[x] * w + o;
      row[x] = h264_clip_u8(v);
    }
  }
}

void h264_weight_bi(uint8_t *dst, uint32_t stride, const uint8_t *p0,
                    const uint8_t *p1, uint32_t p_stride, int bw, int bh,
                    int log2_denom, int32_t w0, int32_t o0, int32_t w1,
                    int32_t o1, int implicit_mode) {
  int x, y;
  int sh = implicit_mode ? 6 : (log2_denom + 1);
  int32_t rnd = implicit_mode ? 32 : (1 << log2_denom);
  int32_t off = implicit_mode ? 0 : ((o0 + o1 + 1) >> 1);
  for (y = 0; y < bh; ++y) {
    uint8_t *dr = dst + (uint32_t)y * stride;
    const uint8_t *r0 = p0 + (uint32_t)y * p_stride;
    const uint8_t *r1 = p1 + (uint32_t)y * p_stride;
    for (x = 0; x < bw; ++x) {
      int32_t v = h264_asr((int32_t)r0[x] * w0 + (int32_t)r1[x] * w1 + rnd, sh) + off;
      dr[x] = h264_clip_u8(v);
    }
  }
}

void h264_avg_bi(uint8_t *dst, uint32_t stride, const uint8_t *p0,
                 const uint8_t *p1, uint32_t p_stride, int bw, int bh) {
  int x, y;
  for (y = 0; y < bh; ++y) {
    uint8_t *dr = dst + (uint32_t)y * stride;
    const uint8_t *r0 = p0 + (uint32_t)y * p_stride;
    const uint8_t *r1 = p1 + (uint32_t)y * p_stride;
    for (x = 0; x < bw; ++x) {
      dr[x] = (uint8_t)(((uint32_t)r0[x] + (uint32_t)r1[x] + 1u) >> 1);
    }
  }
}

/* ITU-T H.264 Tables 8-16 & 8-17: Deblocking filter alpha, beta, tc0 */
static const uint8_t k_db_alpha[52] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,4,4,5,6,7,8,9,10,12,13,15,17,20,22,25,28,
    32,36,40,45,50,56,63,71,80,90,101,113,127,144,162,182,203,226,255,255
};

static const uint8_t k_db_beta[52] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,2,2,3,3,3,3,4,4,4,6,6,7,7,8,8,
    9,9,10,10,11,11,12,12,13,13,14,14,15,15,16,16,17,17,18,18
};

static const uint8_t k_db_tc0[52][3] = {
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,1},{0,0,1},{0,0,1},{0,0,1},{0,1,1},{0,1,1},{1,1,1},
    {1,1,1},{1,1,1},{1,1,1},{1,1,2},{1,1,2},{1,1,2},{1,1,2},{1,2,3},
    {1,2,3},{2,2,3},{2,2,4},{2,3,4},{2,3,4},{3,3,5},{3,4,6},{3,4,6},
    {4,5,7},{4,5,8},{4,6,9},{5,7,10},{6,8,11},{6,8,13},{7,10,14},{8,11,16},
    {9,12,18},{10,13,20},{11,15,23},{13,17,25}
};

static int iabs32(int32_t v) { return v < 0 ? -v : v; }

static void deblock_edge_luma(uint8_t *p, int step, int bs, int alpha,
                              int beta, int tc0) {
  int32_t p2 = p[-3 * step], p1 = p[-2 * step], p0 = p[-step];
  int32_t q0 = p[0], q1 = p[step], q2 = p[2 * step];
  if (iabs32(p0 - q0) >= alpha || iabs32(p1 - p0) >= beta ||
      iabs32(q1 - q0) >= beta) {
    return;
  }
  {
    int ap = iabs32(p2 - p0) < beta;
    int aq = iabs32(q2 - q0) < beta;
    if (bs == 4) {
      int32_t p3 = p[-4 * step], q3 = p[3 * step];
      int small_gap = iabs32(p0 - q0) < ((alpha >> 2) + 2);
      if (ap && small_gap) {
        p[-step] = (uint8_t)((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3);
        p[-2 * step] = (uint8_t)((p2 + p1 + p0 + q0 + 2) >> 2);
        p[-3 * step] = (uint8_t)((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3);
      } else {
        p[-step] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
      }
      if (aq && small_gap) {
        p[0] = (uint8_t)((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3);
        p[step] = (uint8_t)((p0 + q0 + q1 + q2 + 2) >> 2);
        p[2 * step] = (uint8_t)((2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3);
      } else {
        p[0] = (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
      }
    } else {
      int tc = tc0 + ap + aq;
      int32_t d = h264_clip_i32(h264_asr(4 * (q0 - p0) + (p1 - q1) + 4, 3),
                                -tc, tc);
      p[-step] = h264_clip_u8(p0 + d);
      p[0] = h264_clip_u8(q0 - d);
      if (ap && tc0 > 0) {
        int32_t dp = h264_clip_i32(
            h264_asr(p2 + ((p0 + q0 + 1) >> 1) - 2 * p1, 1), -tc0, tc0);
        p[-2 * step] = h264_clip_u8(p1 + dp);
      }
      if (aq && tc0 > 0) {
        int32_t dq = h264_clip_i32(
            h264_asr(q2 + ((p0 + q0 + 1) >> 1) - 2 * q1, 1), -tc0, tc0);
        p[step] = h264_clip_u8(q1 + dq);
      }
    }
  }
}

static void deblock_edge_chroma(uint8_t *p, int step, int bs, int alpha,
                                int beta, int tc0) {
  int32_t p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step];
  if (iabs32(p0 - q0) >= alpha || iabs32(p1 - p0) >= beta ||
      iabs32(q1 - q0) >= beta) {
    return;
  }
  if (bs == 4) {
    p[-step] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
    p[0] = (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
  } else {
    int tc = tc0 + 1;
    int32_t d = h264_clip_i32(h264_asr(4 * (q0 - p0) + (p1 - q1) + 4, 3),
                              -tc, tc);
    p[-step] = h264_clip_u8(p0 + d);
    p[0] = h264_clip_u8(q0 - d);
  }
}

static int calc_bs(const struct h264_mb_state *mb_p,
                   const struct h264_mb_state *mb_q, int blk_p, int blk_q,
                   int is_mb_edge) {
  if (mb_p->is_intra || mb_q->is_intra) return is_mb_edge ? 4 : 3;
  if (mb_p->nz_y[blk_p] != 0u || mb_q->nz_y[blk_q] != 0u) return 2;
  {
    int p8 = ((blk_p >> 3) << 1) | ((blk_p & 2) >> 1);
    int q8 = ((blk_q >> 3) << 1) | ((blk_q & 2) >> 1);
    int pr0 = mb_p->ref_idx[0][p8], pr1 = mb_p->ref_idx[1][p8];
    int qr0 = mb_q->ref_idx[0][q8], qr1 = mb_q->ref_idx[1][q8];
    int same = (pr0 == qr0 && pr1 == qr1 &&
                (pr0 < 0 || (iabs32((int32_t)mb_p->mv_x[0][blk_p] - (int32_t)mb_q->mv_x[0][blk_q]) < 4 &&
                             iabs32((int32_t)mb_p->mv_y[0][blk_p] - (int32_t)mb_q->mv_y[0][blk_q]) < 4)) &&
                (pr1 < 0 || (iabs32((int32_t)mb_p->mv_x[1][blk_p] - (int32_t)mb_q->mv_x[1][blk_q]) < 4 &&
                             iabs32((int32_t)mb_p->mv_y[1][blk_p] - (int32_t)mb_q->mv_y[1][blk_q]) < 4)));
    int swap = (pr0 == qr1 && pr1 == qr0 &&
                (pr0 < 0 || (iabs32((int32_t)mb_p->mv_x[0][blk_p] - (int32_t)mb_q->mv_x[1][blk_q]) < 4 &&
                             iabs32((int32_t)mb_p->mv_y[0][blk_p] - (int32_t)mb_q->mv_y[1][blk_q]) < 4)) &&
                (pr1 < 0 || (iabs32((int32_t)mb_p->mv_x[1][blk_p] - (int32_t)mb_q->mv_x[0][blk_q]) < 4 &&
                             iabs32((int32_t)mb_p->mv_y[1][blk_p] - (int32_t)mb_q->mv_y[0][blk_q]) < 4)));
    if (!same && !swap) return 1;
  }
  return 0;
}

void h264_deblock_frame(struct h264_dec *dec, const struct h264_slice_hdr *sh) {
  uint32_t mbx, mby;
  int a_off = (int)sh->alpha_c0_offset;
  int b_off = (int)sh->beta_offset;
  if (sh->disable_deblocking_idc == 1u) return;

  for (mby = 0u; mby < dec->mb_h; ++mby) {
    for (mbx = 0u; mbx < dec->mb_w; ++mbx) {
      const struct h264_mb_state *mq = &dec->mbs[mby * dec->mb_w + mbx];
      int edge, b, k;
      /* Vertical edges (edge = 0,1,2,3 -> x = 0,4,8,12) */
      for (edge = 0; edge < 4; ++edge) {
        const struct h264_mb_state *mp;
        int qp_av, ia, ib;
        if (edge == 0) {
          if (mbx == 0u) continue;
          mp = &dec->mbs[mby * dec->mb_w + mbx - 1u];
          if (sh->disable_deblocking_idc == 2u && mp->slice_id != mq->slice_id)
            continue;
        } else {
          if (mq->tx_size_8x8 && (edge & 1)) continue;
          mp = mq;
        }
        qp_av = ((int)mp->qp + (int)mq->qp + 1) >> 1;
        ia = h264_clip_i32(qp_av + a_off, 0, 51);
        ib = h264_clip_i32(qp_av + b_off, 0, 51);
        for (b = 0; b < 4; ++b) {
          int bq = b * 4 + edge;
          int bp = (edge == 0) ? (b * 4 + 3) : (b * 4 + edge - 1);
          int bs = calc_bs(mp, mq, bp, bq, edge == 0);
          if (bs == 0) continue;
          {
            int tc0 = (bs < 4) ? (int)k_db_tc0[ia][bs - 1] : 0;
            for (k = 0; k < 4; ++k) {
              uint32_t px = mbx * 16u + (uint32_t)edge * 4u;
              uint32_t py = mby * 16u + (uint32_t)b * 4u + (uint32_t)k;
              deblock_edge_luma(dec->cur.y + py * dec->pic_w + px, 1, bs,
                                (int)k_db_alpha[ia], (int)k_db_beta[ib], tc0);
            }
          }
          if ((edge & 1) == 0) {
            int qpc_p = (int)h264_chroma_qp(mp->qp, dec->active_pps->chroma_qp_index_offset);
            int qpc_q = (int)h264_chroma_qp(mq->qp, dec->active_pps->chroma_qp_index_offset);
            int qpc = (qpc_p + qpc_q + 1) >> 1;
            int iac = h264_clip_i32(qpc + a_off, 0, 51);
            int ibc = h264_clip_i32(qpc + b_off, 0, 51);
            int tc0c = (bs < 4) ? (int)k_db_tc0[iac][bs - 1] : 0;
            int qr_p = (int)h264_chroma_qp(mp->qp, dec->active_pps->second_chroma_qp_index_offset);
            int qr_q = (int)h264_chroma_qp(mq->qp, dec->active_pps->second_chroma_qp_index_offset);
            int qrc = (qr_p + qr_q + 1) >> 1;
            int iar = h264_clip_i32(qrc + a_off, 0, 51);
            int ibr = h264_clip_i32(qrc + b_off, 0, 51);
            int tc0r = (bs < 4) ? (int)k_db_tc0[iar][bs - 1] : 0;
            uint32_t cx = mbx * 8u + (uint32_t)(edge >> 1) * 4u;
            for (k = 0; k < 2; ++k) {
              uint32_t cy = mby * 8u + (uint32_t)b * 2u + (uint32_t)k;
              deblock_edge_chroma(dec->cur.cb + cy * dec->uv_w + cx, 1, bs,
                                  (int)k_db_alpha[iac], (int)k_db_beta[ibc], tc0c);
              deblock_edge_chroma(dec->cur.cr + cy * dec->uv_w + cx, 1, bs,
                                  (int)k_db_alpha[iar], (int)k_db_beta[ibr], tc0r);
            }
          }
        }
      }
      /* Horizontal edges (edge = 0,1,2,3 -> y = 0,4,8,12) */
      for (edge = 0; edge < 4; ++edge) {
        const struct h264_mb_state *mp;
        int qp_av, ia, ib;
        if (edge == 0) {
          if (mby == 0u) continue;
          mp = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
          if (sh->disable_deblocking_idc == 2u && mp->slice_id != mq->slice_id)
            continue;
        } else {
          if (mq->tx_size_8x8 && (edge & 1)) continue;
          mp = mq;
        }
        qp_av = ((int)mp->qp + (int)mq->qp + 1) >> 1;
        ia = h264_clip_i32(qp_av + a_off, 0, 51);
        ib = h264_clip_i32(qp_av + b_off, 0, 51);
        for (b = 0; b < 4; ++b) {
          int bq = edge * 4 + b;
          int bp = (edge == 0) ? (12 + b) : ((edge - 1) * 4 + b);
          int bs = calc_bs(mp, mq, bp, bq, edge == 0);
          if (bs == 0) continue;
          {
            int tc0 = (bs < 4) ? (int)k_db_tc0[ia][bs - 1] : 0;
            for (k = 0; k < 4; ++k) {
              uint32_t px = mbx * 16u + (uint32_t)b * 4u + (uint32_t)k;
              uint32_t py = mby * 16u + (uint32_t)edge * 4u;
              deblock_edge_luma(dec->cur.y + py * dec->pic_w + px,
                                (int)dec->pic_w, bs, (int)k_db_alpha[ia],
                                (int)k_db_beta[ib], tc0);
            }
          }
          if ((edge & 1) == 0) {
            int qpc_p = (int)h264_chroma_qp(mp->qp, dec->active_pps->chroma_qp_index_offset);
            int qpc_q = (int)h264_chroma_qp(mq->qp, dec->active_pps->chroma_qp_index_offset);
            int qpc = (qpc_p + qpc_q + 1) >> 1;
            int iac = h264_clip_i32(qpc + a_off, 0, 51);
            int ibc = h264_clip_i32(qpc + b_off, 0, 51);
            int tc0c = (bs < 4) ? (int)k_db_tc0[iac][bs - 1] : 0;
            int qr_p = (int)h264_chroma_qp(mp->qp, dec->active_pps->second_chroma_qp_index_offset);
            int qr_q = (int)h264_chroma_qp(mq->qp, dec->active_pps->second_chroma_qp_index_offset);
            int qrc = (qr_p + qr_q + 1) >> 1;
            int iar = h264_clip_i32(qrc + a_off, 0, 51);
            int ibr = h264_clip_i32(qrc + b_off, 0, 51);
            int tc0r = (bs < 4) ? (int)k_db_tc0[iar][bs - 1] : 0;
            uint32_t cy = mby * 8u + (uint32_t)(edge >> 1) * 4u;
            for (k = 0; k < 2; ++k) {
              uint32_t cx = mbx * 8u + (uint32_t)b * 2u + (uint32_t)k;
              deblock_edge_chroma(dec->cur.cb + cy * dec->uv_w + cx,
                                  (int)dec->uv_w, bs, (int)k_db_alpha[iac],
                                  (int)k_db_beta[ibc], tc0c);
              deblock_edge_chroma(dec->cur.cr + cy * dec->uv_w + cx,
                                  (int)dec->uv_w, bs, (int)k_db_alpha[iar],
                                  (int)k_db_beta[ibr], tc0r);
            }
          }
        }
      }
    }
  }
}

void h264_yuv420_to_argb32(const struct h264_frame *f,
                           const struct h264_sps *sps, uint32_t *argb) {
  uint32_t x, y;
  uint32_t pic_w = sps->mb_width * 16u;
  uint32_t uv_w = sps->mb_width * 8u;
  uint32_t cx0 = sps->crop_left * 2u;
  uint32_t cy0 = sps->crop_top * 2u;
  int bt709 = (sps->matrix_coeffs == 1u);
  int full = (sps->full_range != 0u);

  for (y = 0u; y < sps->height; ++y) {
    uint32_t sy = cy0 + y;
    const uint8_t *yp = f->y + (size_t)sy * pic_w + cx0;
    const uint8_t *up = f->cb + (size_t)(sy >> 1) * uv_w + (cx0 >> 1);
    const uint8_t *vp = f->cr + (size_t)(sy >> 1) * uv_w + (cx0 >> 1);
    uint32_t *out = argb + (size_t)y * sps->width;
    for (x = 0u; x < sps->width; ++x) {
      int32_t c = (int32_t)yp[x];
      int32_t d = (int32_t)up[x >> 1] - 128;
      int32_t e = (int32_t)vp[x >> 1] - 128;
      int32_t r, g, b;
      if (full) {
        if (bt709) {
          r = c + h264_asr(403 * e + 128, 8);
          g = c - h264_asr(48 * d + 120 * e + 128, 8);
          b = c + h264_asr(475 * d + 128, 8);
        } else {
          r = c + h264_asr(359 * e + 128, 8);
          g = c - h264_asr(88 * d + 183 * e + 128, 8);
          b = c + h264_asr(454 * d + 128, 8);
        }
      } else {
        int32_t cy = 298 * (c - 16);
        if (bt709) {
          r = h264_asr(cy + 459 * e + 128, 8);
          g = h264_asr(cy - 55 * d - 136 * e + 128, 8);
          b = h264_asr(cy + 541 * d + 128, 8);
        } else {
          r = h264_asr(cy + 409 * e + 128, 8);
          g = h264_asr(cy - 100 * d - 208 * e + 128, 8);
          b = h264_asr(cy + 516 * d + 128, 8);
        }
      }
      out[x] = 0xFF000000u | ((uint32_t)h264_clip_u8(r) << 16) |
               ((uint32_t)h264_clip_u8(g) << 8) | (uint32_t)h264_clip_u8(b);
    }
  }
}

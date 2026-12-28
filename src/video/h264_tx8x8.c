/* ITU-T H.264 High profile 8x8 transform, Intra_8x8, scaling lists, and residual. */
#include "internal/h264_mb_internal.h"

static uint8_t tx8_avg2(uint8_t a, uint8_t b) {
  return (uint8_t)(((uint32_t)a + (uint32_t)b + 1u) >> 1);
}

static uint8_t tx8_avg3(uint8_t a, uint8_t b, uint8_t c) {
  return (uint8_t)(((uint32_t)a + 2u * (uint32_t)b + (uint32_t)c + 2u) >> 2);
}

/* ITU-T H.264 Table 8-13 (4x4) and Table 8-14 (8x8) frame zig-zag scans. */
static const uint8_t k_zz4[16] = {
  0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15
};

static const uint8_t k_zz8[64] = {
   0,  1,  8, 16,  9,  2,  3, 10,
  17, 24, 32, 25, 18, 11,  4,  5,
  12, 19, 26, 33, 40, 48, 41, 34,
  27, 20, 13,  6,  7, 14, 21, 28,
  35, 42, 49, 56, 57, 50, 43, 36,
  29, 22, 15, 23, 30, 37, 44, 51,
  58, 59, 52, 45, 38, 31, 39, 46,
  53, 60, 61, 54, 47, 55, 62, 63
};

/* ITU-T H.264 Table 7-3 & Table 7-4 default scaling lists (scan order). */
static const uint8_t k_def_4x4_intra[16] = {
   6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42
};
static const uint8_t k_def_4x4_inter[16] = {
  10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34
};
static const uint8_t k_def_8x8_intra[64] = {
   6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23,
  23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27,
  27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
  31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42
};
static const uint8_t k_def_8x8_inter[64] = {
   9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21,
  21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24,
  24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
  27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35
};

/* ITU-T H.264 Table 8-15: 4x4 normAdjust & 8x8 normAdjust. */
static const uint8_t k_v4[6][3] = {
  {10, 16, 13}, {11, 18, 14}, {13, 20, 16},
  {14, 23, 18}, {16, 25, 20}, {18, 29, 23}
};
static const uint8_t k_v8[6][6] = {
  {20, 18, 32, 19, 25, 24},
  {22, 19, 35, 21, 28, 26},
  {26, 23, 42, 24, 33, 31},
  {28, 25, 45, 26, 35, 33},
  {32, 28, 51, 30, 40, 38},
  {36, 32, 58, 34, 46, 43}
};

/* ITU-T H.264 Table 9-43: frame-coded 8x8 sig/last ctxIdxInc (0..62). */
static const uint8_t k_sig8_inc[63] = {
   0,  1,  2,  3,  4,  5,  5,  4,
   4,  3,  3,  4,  4,  4,  5,  5,
   4,  4,  4,  4,  3,  3,  6,  7,
   7,  7,  8,  9, 10,  9,  8,  7,
   7,  6, 11, 12, 13, 11,  6,  7,
   8,  9, 14, 10,  9,  8,  6, 11,
  12, 13, 11,  6,  9, 14, 10,  9,
  11, 12, 13, 11, 14, 10, 12
};
static const uint8_t k_last8_inc[63] = {
  0, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1,
  2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2,
  3, 3, 3, 3, 3, 3, 3, 3,
  4, 4, 4, 4, 4, 4, 4, 4,
  5, 5, 5, 5, 6, 6, 6, 6,
  7, 7, 7, 7, 8, 8, 8
};

static void copy_scan_to_raster(uint8_t *dst, const uint8_t *src,
                                const uint8_t *zz, int sz) {
  int i;
  for (i = 0; i < sz; ++i) dst[zz[i]] = src[i];
}

void h264_fill_flat_scaling(uint8_t s4[6][16], uint8_t s8[2][64]) {
  int i, j;
  for (i = 0; i < 6; ++i) {
    for (j = 0; j < 16; ++j) s4[i][j] = 16u;
  }
  for (i = 0; i < 2; ++i) {
    for (j = 0; j < 64; ++j) s8[i][j] = 16u;
  }
}

void h264_parse_scaling_list(struct h264_bs *bs, uint8_t *dst, int sz,
                             int is_inter, int *use_default) {
  const uint8_t *zz = (sz == 16) ? k_zz4 : k_zz8;
  const uint8_t *def = (sz == 16) ? (is_inter ? k_def_4x4_inter : k_def_4x4_intra)
                                  : (is_inter ? k_def_8x8_inter : k_def_8x8_intra);
  int last = 8, next = 8, j;
  *use_default = 0;
  for (j = 0; j < sz && !bs->error; ++j) {
    if (next != 0) {
      int32_t delta = h264_bs_read_se(bs);
      next = (last + delta + 256) & 255;
      if (j == 0 && next == 0) {
        *use_default = 1;
        copy_scan_to_raster(dst, def, zz, sz);
        return;
      }
    }
    last = (next == 0) ? last : next;
    dst[zz[j]] = (uint8_t)last;
  }
}

void h264_apply_scaling_fallback(uint8_t s4[6][16], uint8_t s8[2][64],
                                 int idx, int has_sps_base,
                                 const uint8_t base4[6][16],
                                 const uint8_t base8[2][64]) {
  int j;
  if (has_sps_base) {
    if (idx < 6) {
      for (j = 0; j < 16; ++j) s4[idx][j] = base4[idx][j];
    } else {
      for (j = 0; j < 64; ++j) s8[idx - 6][j] = base8[idx - 6][j];
    }
    return;
  }
  if (idx == 0) copy_scan_to_raster(s4[0], k_def_4x4_intra, k_zz4, 16);
  else if (idx == 3) copy_scan_to_raster(s4[3], k_def_4x4_inter, k_zz4, 16);
  else if (idx < 6) {
    for (j = 0; j < 16; ++j) s4[idx][j] = s4[idx - 1][j];
  } else if (idx == 6) {
    copy_scan_to_raster(s8[0], k_def_8x8_intra, k_zz8, 64);
  } else if (idx == 7) {
    copy_scan_to_raster(s8[1], k_def_8x8_inter, k_zz8, 64);
  }
}

void h264_resolve_scaling_lists(struct h264_dec *dec,
                                const struct h264_sps *sps,
                                const struct h264_pps *pps) {
  int i, j;
  if (!pps->has_scaling_matrix && !sps->has_scaling_matrix) {
    dec->use_scaling_matrix = 0u;
    h264_fill_flat_scaling(dec->scale4x4, dec->scale8x8);
    return;
  }
  dec->use_scaling_matrix = 1u;
  if (sps->has_scaling_matrix) {
    for (i = 0; i < 6; ++i) {
      for (j = 0; j < 16; ++j) dec->scale4x4[i][j] = sps->scaling_list_4x4[i][j];
    }
    for (i = 0; i < 2; ++i) {
      for (j = 0; j < 64; ++j) dec->scale8x8[i][j] = sps->scaling_list_8x8[i][j];
    }
  } else {
    h264_fill_flat_scaling(dec->scale4x4, dec->scale8x8);
  }
  if (pps->has_scaling_matrix) {
    for (i = 0; i < 8; ++i) {
      if ((pps->scaling_list_present & (1u << i)) != 0u) {
        if (i < 6) {
          for (j = 0; j < 16; ++j) dec->scale4x4[i][j] = pps->scaling_list_4x4[i][j];
        } else {
          for (j = 0; j < 64; ++j) dec->scale8x8[i - 6][j] = pps->scaling_list_8x8[i - 6][j];
        }
      } else if (i == 0 || i == 3 || i >= 6) {
        h264_apply_scaling_fallback(dec->scale4x4, dec->scale8x8, i,
                                    sps->has_scaling_matrix,
                                    sps->scaling_list_4x4, sps->scaling_list_8x8);
      } else {
        for (j = 0; j < 16; ++j) dec->scale4x4[i][j] = dec->scale4x4[i - 1][j];
      }
    }
  }
}

/* ITU-T H.264 §8.3.2.2 Intra_8x8 prediction with [1,2,1] reference filtering. */
void h264_intra8x8_pred(uint8_t *dst, uint32_t stride, int mode, int has_top,
                        int has_left, int has_tr, int has_tl,
                        const uint8_t *top, const uint8_t *left, uint8_t tl) {
  uint8_t tr_raw[16], lr_raw[8], ft[16], fl[8], ftl = 128u;
  uint8_t p[17];
  int x, y;

  for (x = 0; x < 8; ++x) tr_raw[x] = has_top ? top[x] : 128u;
  for (x = 8; x < 16; ++x) tr_raw[x] = (has_top && has_tr) ? top[x] : tr_raw[7];
  for (y = 0; y < 8; ++y) lr_raw[y] = has_left ? left[y] : 128u;

  if (has_top) {
    uint8_t prev = (has_left && has_tl) ? tl : tr_raw[0];
    ft[0] = tx8_avg3(prev, tr_raw[0], tr_raw[1]);
    for (x = 1; x < 15; ++x) ft[x] = tx8_avg3(tr_raw[x - 1], tr_raw[x], tr_raw[x + 1]);
    ft[15] = tx8_avg3(tr_raw[14], tr_raw[15], tr_raw[15]);
  } else {
    for (x = 0; x < 16; ++x) ft[x] = 128u;
  }
  if (has_left) {
    uint8_t prev = (has_top && has_tl) ? tl : lr_raw[0];
    fl[0] = tx8_avg3(prev, lr_raw[0], lr_raw[1]);
    for (y = 1; y < 7; ++y) fl[y] = tx8_avg3(lr_raw[y - 1], lr_raw[y], lr_raw[y + 1]);
    fl[7] = tx8_avg3(lr_raw[6], lr_raw[7], lr_raw[7]);
  } else {
    for (y = 0; y < 8; ++y) fl[y] = 128u;
  }
  if (has_tl && has_top && has_left) {
    ftl = tx8_avg3(lr_raw[0], tl, tr_raw[0]);
  } else if (has_top && has_tl) {
    ftl = tx8_avg3(tl, tl, tr_raw[0]);
  } else if (has_left && has_tl) {
    ftl = tx8_avg3(lr_raw[0], tl, tl);
  } else {
    ftl = 128u;
  }

  for (y = 0; y < 8; ++y) p[7 - y] = fl[y];
  p[8] = ftl;
  for (x = 0; x < 8; ++x) p[9 + x] = ft[x];

  if (mode == 0) { /* Vertical */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = ft[x];
    }
  } else if (mode == 1) { /* Horizontal */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = fl[y];
    }
  } else if (mode == 2) { /* DC */
    uint32_t sum = 0u, dc = 128u;
    if (has_top && has_left) {
      for (x = 0; x < 8; ++x) sum += (uint32_t)ft[x] + (uint32_t)fl[x];
      dc = (sum + 8u) >> 4;
    } else if (has_top) {
      for (x = 0; x < 8; ++x) sum += (uint32_t)ft[x];
      dc = (sum + 4u) >> 3;
    } else if (has_left) {
      for (y = 0; y < 8; ++y) sum += (uint32_t)fl[y];
      dc = (sum + 4u) >> 3;
    }
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = (uint8_t)dc;
    }
  } else if (mode == 3) { /* Diagonal Down-Left */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int i = x + y;
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (x == 7 && y == 7) ? tx8_avg3(ft[14], ft[15], ft[15])
                               : tx8_avg3(ft[i], ft[i + 1], ft[i + 2]);
      }
    }
  } else if (mode == 4) { /* Diagonal Down-Right */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int k = 8 + x - y;
        dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(p[k - 1], p[k], p[k + 1]);
      }
    }
  } else if (mode == 5) { /* Vertical-Right */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int zvr = 2 * x - y;
        if (zvr >= 0 && (zvr & 1) == 0) {
          int k = 8 + (zvr >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg2(p[k], p[k + 1]);
        } else if (zvr > 0) {
          int k = 8 + ((zvr - 1) >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(p[k], p[k + 1], p[k + 2]);
        } else if (zvr == -1) {
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(fl[0], ftl, ft[0]);
        } else {
          int k = 8 + zvr;
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(p[k], p[k + 1], p[k + 2]);
        }
      }
    }
  } else if (mode == 6) { /* Horizontal-Down */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int zhd = 2 * y - x;
        if (zhd >= 0 && (zhd & 1) == 0) {
          int k = 8 - (zhd >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg2(p[k - 1], p[k]);
        } else if (zhd > 0) {
          int k = 8 - ((zhd + 1) >> 1);
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(p[k - 1], p[k], p[k + 1]);
        } else if (zhd == -1) {
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(fl[0], ftl, ft[0]);
        } else {
          int k = 8 - zhd;
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(p[k - 2], p[k - 1], p[k]);
        }
      }
    }
  } else if (mode == 7) { /* Vertical-Left */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int i = x + (y >> 1);
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (y & 1) ? tx8_avg3(ft[i], ft[i + 1], ft[i + 2])
                    : tx8_avg2(ft[i], ft[i + 1]);
      }
    }
  } else { /* mode == 8: Horizontal-Up */
    for (y = 0; y < 8; ++y) {
      for (x = 0; x < 8; ++x) {
        int zhu = x + 2 * y;
        if (zhu > 14) {
          dst[(uint32_t)y * stride + (uint32_t)x] = fl[7];
        } else if (zhu == 13) {
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(fl[6], fl[7], fl[7]);
        } else if ((zhu & 1) == 0) {
          int k = zhu >> 1;
          dst[(uint32_t)y * stride + (uint32_t)x] =
              (k == 7) ? fl[7] : tx8_avg2(fl[k], fl[k + 1]);
        } else {
          int k = zhu >> 1;
          dst[(uint32_t)y * stride + (uint32_t)x] = tx8_avg3(fl[k], fl[k + 1], fl[k + 2]);
        }
      }
    }
  }
}

void h264_idct4x4_add_scaled(uint8_t *dst, uint32_t stride,
                             const int16_t coeff[16], int32_t qp,
                             int has_dc_override, int16_t dc_val,
                             const uint8_t scale4[16]) {
  int32_t d[16], h[16];
  int r, c, qdiv = qp / 6, qrem = qp % 6;

  for (r = 0; r < 4; ++r) {
    for (c = 0; c < 4; ++c) {
      int idx = r * 4 + c;
      if (idx == 0 && has_dc_override) {
        d[0] = (int32_t)dc_val;
      } else {
        int pt = ((r & 1) == 0 && (c & 1) == 0) ? 0
                 : ((r & 1) == 1 && (c & 1) == 1) ? 1 : 2;
        int32_t s = (int32_t)coeff[idx] * (int32_t)k_v4[qrem][pt] * (int32_t)scale4[idx];
        if (qdiv >= 4) {
          d[idx] = (int32_t)((uint32_t)s << (qdiv - 4));
        } else {
          d[idx] = h264_asr(s + (1 << (3 - qdiv)), 4 - qdiv);
        }
      }
    }
  }
  for (r = 0; r < 4; ++r) {
    int32_t d0 = d[r * 4 + 0], d1 = d[r * 4 + 1];
    int32_t d2 = d[r * 4 + 2], d3 = d[r * 4 + 3];
    int32_t e0 = d0 + d2, e1 = d0 - d2;
    int32_t e2 = h264_asr(d1, 1) - d3, e3 = d1 + h264_asr(d3, 1);
    h[r * 4 + 0] = e0 + e3; h[r * 4 + 1] = e1 + e2;
    h[r * 4 + 2] = e1 - e2; h[r * 4 + 3] = e0 - e3;
  }
  for (c = 0; c < 4; ++c) {
    int32_t f0 = h[0 + c], f1 = h[4 + c], f2 = h[8 + c], f3 = h[12 + c];
    int32_t g0 = f0 + f2, g1 = f0 - f2;
    int32_t g2 = h264_asr(f1, 1) - f3, g3 = f1 + h264_asr(f3, 1);
    dst[0u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[0u * stride + (uint32_t)c] + h264_asr(g0 + g3 + 32, 6));
    dst[1u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[1u * stride + (uint32_t)c] + h264_asr(g1 + g2 + 32, 6));
    dst[2u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[2u * stride + (uint32_t)c] + h264_asr(g1 - g2 + 32, 6));
    dst[3u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[3u * stride + (uint32_t)c] + h264_asr(g0 - g3 + 32, 6));
  }
}

void h264_inv_hadamard_luma_dc_scaled(int16_t coeff[16], int32_t qp, uint8_t s0) {
  int32_t tmp[16], f[16];
  int i, qdiv = qp / 6, qrem = qp % 6;
  int32_t ls = (int32_t)k_v4[qrem][0] * (int32_t)s0;
  for (i = 0; i < 4; ++i) {
    int32_t c0 = coeff[i * 4 + 0], c1 = coeff[i * 4 + 1];
    int32_t c2 = coeff[i * 4 + 2], c3 = coeff[i * 4 + 3];
    int32_t a0 = c0 + c2, a1 = c0 - c2, a2 = c1 - c3, a3 = c1 + c3;
    tmp[i * 4 + 0] = a0 + a3; tmp[i * 4 + 1] = a1 + a2;
    tmp[i * 4 + 2] = a1 - a2; tmp[i * 4 + 3] = a0 - a3;
  }
  for (i = 0; i < 4; ++i) {
    int32_t c0 = tmp[i], c1 = tmp[4 + i], c2 = tmp[8 + i], c3 = tmp[12 + i];
    int32_t a0 = c0 + c2, a1 = c0 - c2, a2 = c1 - c3, a3 = c1 + c3;
    f[i] = a0 + a3; f[4 + i] = a1 + a2; f[8 + i] = a1 - a2; f[12 + i] = a0 - a3;
  }
  for (i = 0; i < 16; ++i) {
    int32_t val = (qp >= 36) ? (int32_t)((uint32_t)(f[i] * ls) << (qdiv - 6))
                             : h264_asr(f[i] * ls + (1 << (5 - qdiv)), 6 - qdiv);
    coeff[i] = (int16_t)h264_clip_i32(val, -32768, 32767);
  }
}

void h264_inv_hadamard_chroma_dc_scaled(int16_t coeff[4], int32_t qpc, uint8_t s0) {
  int32_t c0 = coeff[0], c1 = coeff[1], c2 = coeff[2], c3 = coeff[3];
  int32_t f[4];
  int i, qdiv = qpc / 6, qrem = qpc % 6;
  int32_t ls = (int32_t)k_v4[qrem][0] * (int32_t)s0;
  f[0] = c0 + c1 + c2 + c3; f[1] = c0 - c1 + c2 - c3;
  f[2] = c0 + c1 - c2 - c3; f[3] = c0 - c1 - c2 + c3;
  for (i = 0; i < 4; ++i) {
    int32_t val = (qpc >= 30) ? (int32_t)((uint32_t)(f[i] * ls) << (qdiv - 5))
                              : h264_asr(f[i] * ls, 5 - qdiv);
    coeff[i] = (int16_t)h264_clip_i32(val, -32768, 32767);
  }
}

static void idct8_1d(const int32_t x[8], int32_t y[8]) {
  int32_t e0 = x[0] + x[4], e1 = x[0] - x[4];
  int32_t e2 = h264_asr(x[2], 1) - x[6];
  int32_t e3 = x[2] + h264_asr(x[6], 1);
  int32_t g0 = e0 + e3, g1 = e1 + e2, g2 = e1 - e2, g3 = e0 - e3;
  int32_t a1 = x[5] - x[3] - x[7] - h264_asr(x[7], 1);
  int32_t a3 = x[1] + x[7] - x[3] - h264_asr(x[3], 1);
  int32_t a5 = -x[1] + x[7] + x[5] + h264_asr(x[5], 1);
  int32_t a7 = x[3] + x[5] + x[1] + h264_asr(x[1], 1);
  int32_t f1 = h264_asr(a7, 2) + a1;
  int32_t f3 = a3 + h264_asr(a5, 2);
  int32_t f5 = h264_asr(a3, 2) - a5;
  int32_t f7 = a7 - h264_asr(a1, 2);
  y[0] = g0 + f7; y[7] = g0 - f7;
  y[1] = g1 + f5; y[6] = g1 - f5;
  y[2] = g2 + f3; y[5] = g2 - f3;
  y[3] = g3 + f1; y[4] = g3 - f1;
}

/* ITU-T H.264 §8.5.12 8x8 dequant + inverse integer transform. */
void h264_idct8x8_add(uint8_t *dst, uint32_t stride, const int16_t coeff[64],
                      int32_t qp, const uint8_t scale8[64]) {
  int32_t d[64], h[64];
  int r, c, qdiv = qp / 6, qrem = qp % 6;

  for (r = 0; r < 8; ++r) {
    for (c = 0; c < 8; ++c) {
      int idx = r * 8 + c;
      int rm = r & 3, cm = c & 3;
      int pt;
      int32_t s;
      if (rm == 0 && cm == 0) pt = 0;
      else if ((rm & 1) == 1 && (cm & 1) == 1) pt = 1;
      else if (rm == 2 && cm == 2) pt = 2;
      else if ((rm == 0 && (cm & 1) == 1) || (cm == 0 && (rm & 1) == 1)) pt = 3;
      else if ((rm == 0 && cm == 2) || (cm == 0 && rm == 2)) pt = 4;
      else pt = 5;
      s = (int32_t)coeff[idx] * (int32_t)k_v8[qrem][pt] * (int32_t)scale8[idx];
      if (qdiv >= 6) d[idx] = (int32_t)((uint32_t)s << (qdiv - 6));
      else d[idx] = h264_asr(s + (1 << (5 - qdiv)), 6 - qdiv);
    }
  }
  for (r = 0; r < 8; ++r) {
    int32_t in[8], out[8];
    for (c = 0; c < 8; ++c) in[c] = d[r * 8 + c];
    idct8_1d(in, out);
    for (c = 0; c < 8; ++c) h[r * 8 + c] = out[c];
  }
  for (c = 0; c < 8; ++c) {
    int32_t in[8], out[8];
    for (r = 0; r < 8; ++r) in[r] = h[r * 8 + c];
    idct8_1d(in, out);
    for (r = 0; r < 8; ++r) {
      uint8_t *px = dst + (uint32_t)r * stride + (uint32_t)c;
      *px = h264_clip_u8((int32_t)*px + h264_asr(out[r] + 32, 6));
    }
  }
}

static int tx8_mb_avail(const struct h264_dec *dec, int32_t x, int32_t y) {
  if (x < 0 || y < 0 || (uint32_t)x >= dec->mb_w || (uint32_t)y >= dec->mb_h) return 0;
  return dec->mbs[(uint32_t)y * dec->mb_w + (uint32_t)x].slice_id == dec->cur_slice_id;
}

uint32_t h264_cabac_tx_size_8x8(struct h264_dec *dec, uint32_t mbx, uint32_t mby) {
  uint32_t inc = 0u;
  if (tx8_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby) &&
      dec->mbs[mby * dec->mb_w + mbx - 1u].tx_size_8x8) inc++;
  if (tx8_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1) &&
      dec->mbs[(mby - 1u) * dec->mb_w + mbx].tx_size_8x8) inc++;
  return h264_cabac_decode_bin(&dec->cabac, 399u + inc);
}

static uint32_t tx8_ueg0_bypass(struct h264_cabac *cab) {
  int k = 0;
  uint32_t pfx = 0u, sfx = 0u;
  while (k < 24 && h264_cabac_decode_bypass(cab)) {
    pfx += (1u << k);
    k++;
  }
  while (k-- > 0) sfx = (sfx << 1) | h264_cabac_decode_bypass(cab);
  return pfx + sfx;
}

int h264_cabac_decode_block_8x8(struct h264_dec *dec, int16_t out_level[64],
                                uint8_t *out_nz) {
  uint8_t sig_pos[64];
  int i, nz = 0;
  for (i = 0; i < 64; ++i) out_level[i] = 0;
  for (i = 0; i < 63; ++i) {
    if (h264_cabac_decode_bin(&dec->cabac, 402u + (uint32_t)k_sig8_inc[i])) {
      sig_pos[nz++] = (uint8_t)i;
      if (h264_cabac_decode_bin(&dec->cabac, 417u + (uint32_t)k_last8_inc[i])) {
        break;
      }
    }
  }
  if (i == 63) sig_pos[nz++] = 63u;
  {
    int num_gt1 = 0, num_eq1 = 0;
    for (i = nz - 1; i >= 0; --i) {
      uint32_t inc0 = (num_gt1 != 0) ? 0u : (uint32_t)(num_eq1 < 3 ? (num_eq1 + 1) : 4);
      uint32_t mag = 1u;
      if (h264_cabac_decode_bin(&dec->cabac, 426u + inc0)) {
        uint32_t inc1 = 5u + (uint32_t)(num_gt1 < 4 ? num_gt1 : 4);
        uint32_t cnt = 1u;
        while (cnt < 14u && h264_cabac_decode_bin(&dec->cabac, 426u + inc1)) cnt++;
        if (cnt == 14u) mag = 15u + tx8_ueg0_bypass(&dec->cabac);
        else mag = 1u + cnt;
        num_gt1++;
      } else {
        num_eq1++;
      }
      {
        uint32_t sgn = h264_cabac_decode_bypass(&dec->cabac);
        int16_t lv = sgn ? -(int16_t)mag : (int16_t)mag;
        out_level[k_zz8[sig_pos[i]]] = lv;
      }
    }
  }
  if (out_nz) *out_nz = (uint8_t)nz;
  return CAPY_VIDEO_OK;
}

int h264_cavlc_decode_block_8x8(struct h264_dec *dec, struct h264_bs *bs,
                                uint32_t mbx, uint32_t mby, int q8,
                                int16_t out_level[64], uint8_t *out_nz) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int qx = (q8 & 1) * 2, qy = (q8 >> 1) * 2;
  int sub, i, total_nz = 0;
  for (i = 0; i < 64; ++i) out_level[i] = 0;
  for (sub = 0; sub < 4; ++sub) {
    int bx = qx + (sub & 1), by = qy + (sub >> 1);
    int nC = h264_get_nc_luma(dec, mbx, mby, bx, by);
    int16_t tmp[16];
    uint8_t nz = 0u;
    int rc = h264_cavlc_decode_block(bs, nC, 16, tmp, &nz);
    if (rc != CAPY_VIDEO_OK) return rc;
    mb->nz_y[by * 4 + bx] = nz;
    mb->cbf_y[by * 4 + bx] = (nz > 0u) ? 1u : 0u;
    total_nz += (int)nz;
    for (i = 0; i < 16; ++i) {
      int16_t v = tmp[k_zz4[i]];
      if (v != 0) out_level[k_zz8[i * 4 + sub]] = v;
    }
  }
  if (out_nz) *out_nz = (uint8_t)(total_nz > 64 ? 64 : total_nz);
  return CAPY_VIDEO_OK;
}

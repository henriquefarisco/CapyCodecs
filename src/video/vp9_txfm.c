/*
 * src/video/vp9_txfm.c — Pure C11 freestanding VP9 inverse transforms
 * following VP9 Bitstream & Decoding Process Specification v0.6 §8.7.
 */
#include "vp9_txfm.h"
#include "vp9_probs.h"

#define VP9_SINPI_1_9 5283
#define VP9_SINPI_2_9 9929
#define VP9_SINPI_3_9 13377
#define VP9_SINPI_4_9 15212

static inline int32_t vp9_round2_64(int64_t x, int n) {
  return (int32_t)((x + ((int64_t)1 << (n - 1))) >> n);
}

static inline uint8_t vp9_clip_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static int32_t vp9_brev(int num_bits, int32_t x) {
  int32_t t = 0;
  int i;
  for (i = 0; i < num_bits; ++i) {
    t += ((x >> i) & 1) << (num_bits - 1 - i);
  }
  return t;
}

static int32_t vp9_cos64(int angle) {
  int a = angle & 127;
  if (a <= 32) return vp9_cos64_lookup[a];
  if (a <= 64) return -vp9_cos64_lookup[64 - a];
  if (a <= 96) return -vp9_cos64_lookup[a - 64];
  return vp9_cos64_lookup[128 - a];
}

static int32_t vp9_sin64(int angle) {
  return vp9_cos64(angle - 32);
}

static void vp9_bfly(int32_t *t, int a, int b, int angle, int flip) {
  int64_t c = (int64_t)vp9_cos64(angle);
  int64_t s = (int64_t)vp9_sin64(angle);
  int64_t x = (int64_t)t[a] * c - (int64_t)t[b] * s;
  int64_t y = (int64_t)t[a] * s + (int64_t)t[b] * c;
  int32_t ra = vp9_round2_64(x, 14);
  int32_t rb = vp9_round2_64(y, 14);
  if (flip) {
    t[a] = rb;
    t[b] = ra;
  } else {
    t[a] = ra;
    t[b] = rb;
  }
}

static void vp9_had(int32_t *t, int a, int b, int flip) {
  int ia = flip ? b : a;
  int ib = flip ? a : b;
  int32_t x = t[ia];
  int32_t y = t[ib];
  t[ia] = x + y;
  t[ib] = x - y;
}

static void vp9_sbfly(int32_t *t, int64_t *s, int a, int b, int angle, int flip) {
  int64_t cv = (int64_t)vp9_cos64(angle);
  int64_t sv = (int64_t)vp9_sin64(angle);
  int64_t x = (int64_t)t[a] * cv - (int64_t)t[b] * sv;
  int64_t y = (int64_t)t[a] * sv + (int64_t)t[b] * cv;
  if (flip) {
    s[a] = y;
    s[b] = x;
  } else {
    s[a] = x;
    s[b] = y;
  }
}

static void vp9_shad(int32_t *t, const int64_t *s, int a, int b) {
  t[a] = vp9_round2_64(s[a] + s[b], 14);
  t[b] = vp9_round2_64(s[a] - s[b], 14);
}

static void vp9_idct_perm(int32_t *t, int n) {
  int32_t copy[32];
  int n0 = 1 << n;
  int i;
  for (i = 0; i < n0; ++i) copy[i] = t[i];
  for (i = 0; i < n0; ++i) t[i] = copy[vp9_brev(n, i)];
}

static void vp9_idct_core(int32_t *t, int n) {
  int n0 = 1 << n;
  int n1 = 1 << (n - 1);
  int n2 = 1 << (n - 2);
  int n3 = (n >= 3) ? (1 << (n - 3)) : 0;
  int i, j;

  if (n == 2) {
    vp9_bfly(t, 0, 1, 16, 1);
  } else {
    vp9_idct_core(t, n - 1);
  }
  for (i = 0; i < n2; ++i) {
    vp9_bfly(t, n1 + i, n0 - 1 - i, 32 - vp9_brev(5, n1 + i), 0);
  }
  if (n >= 3) {
    for (i = 0; i < n3; ++i) {
      for (j = 0; j < 2; ++j) {
        vp9_had(t, n1 + 4 * i + 2 * j, n1 + 1 + 4 * i + 2 * j, j);
      }
    }
  }
  if (n == 5) {
    for (i = 0; i < 2; ++i) {
      for (j = 0; j < 2; ++j) {
        vp9_bfly(t, n0 - n + 3 - n2 * j - 4 * i,
                 n1 + n - 4 + n2 * j + 4 * i,
                 28 - 16 * i + 56 * j, 1);
      }
    }
    for (i = 0; i < 2; ++i) {
      for (j = 0; j < 4; ++j) {
        vp9_had(t, n1 + n3 * j + i, n1 + n2 - 5 + n3 * j - i, j & 1);
      }
    }
  }
  if (n >= 4) {
    int lim = (n == 5) ? 1 : 0;
    for (i = 0; i <= lim; ++i) {
      for (j = 0; j < 2; ++j) {
        vp9_bfly(t, n0 - n + 2 - i - n2 * j,
                 n1 + n - 3 + i + n2 * j, 24 + 48 * j, 1);
      }
    }
    for (i = 0; i <= (1 << (n - 3)) - 1 && i <= (2 * n - 7); ++i) {
      for (j = 0; j < 2; ++j) {
        vp9_had(t, n1 + n2 * j + i, n1 + n2 - 1 + n2 * j - i, j & 1);
      }
    }
  }
  if (n >= 3) {
    for (i = 0; i < n3; ++i) {
      vp9_bfly(t, n0 - n3 - 1 - i, n1 + n3 + i, 16, 1);
    }
  }
  for (i = 0; i < n1; ++i) {
    vp9_had(t, i, n0 - 1 - i, 0);
  }
}

static void vp9_idct_1d(int32_t *t, int n) {
  vp9_idct_perm(t, n);
  vp9_idct_core(t, n);
}

static void vp9_iadst_in_perm(int32_t *t, int n) {
  int32_t copy[16];
  int n0 = 1 << n;
  int n1 = 1 << (n - 1);
  int i;
  for (i = 0; i < n0; ++i) copy[i] = t[i];
  for (i = 0; i < n1; ++i) {
    t[2 * i] = copy[n0 - 1 - 2 * i];
    t[2 * i + 1] = copy[2 * i];
  }
}

static void vp9_iadst_out_perm(int32_t *t, int n) {
  int32_t copy[16];
  int n0 = 1 << n;
  int i, a, b, c, d;
  for (i = 0; i < n0; ++i) copy[i] = t[i];
  if (n == 4) {
    for (a = 0; a < 2; ++a)
      for (b = 0; b < 2; ++b)
        for (c = 0; c < 2; ++c)
          for (d = 0; d < 2; ++d)
            t[8 * a + 4 * b + 2 * c + d] =
                copy[8 * (d ^ c) + 4 * (c ^ b) + 2 * (b ^ a) + a];
  } else {
    for (a = 0; a < 2; ++a)
      for (b = 0; b < 2; ++b)
        for (c = 0; c < 2; ++c)
          t[4 * a + 2 * b + c] = copy[4 * (c ^ b) + 2 * (b ^ a) + a];
  }
}

static void vp9_iadst4_1d(int32_t *t) {
  int64_t s0 = (int64_t)VP9_SINPI_1_9 * t[0];
  int64_t s1 = (int64_t)VP9_SINPI_2_9 * t[0];
  int64_t s2 = (int64_t)VP9_SINPI_3_9 * t[1];
  int64_t s3 = (int64_t)VP9_SINPI_4_9 * t[2];
  int64_t s4 = (int64_t)VP9_SINPI_1_9 * t[2];
  int64_t s5 = (int64_t)VP9_SINPI_2_9 * t[3];
  int64_t s6 = (int64_t)VP9_SINPI_4_9 * t[3];
  int64_t v = (int64_t)t[0] - (int64_t)t[2] + (int64_t)t[3];
  int64_t s7 = (int64_t)VP9_SINPI_3_9 * v;
  int64_t x0 = s0 + s3 + s5;
  int64_t x1 = s1 - s4 - s6;
  int64_t x2 = s7;
  int64_t x3 = s2;
  t[0] = vp9_round2_64(x0 + x3, 14);
  t[1] = vp9_round2_64(x1 + x3, 14);
  t[2] = vp9_round2_64(x2, 14);
  t[3] = vp9_round2_64(x0 + x1 - x3, 14);
}

static void vp9_iadst8_1d(int32_t *t) {
  int64_t s[8];
  int i;
  vp9_iadst_in_perm(t, 3);
  for (i = 0; i < 4; ++i) vp9_sbfly(t, s, 2 * i, 1 + 2 * i, 30 - 8 * i, 1);
  for (i = 0; i < 4; ++i) vp9_shad(t, s, i, 4 + i);
  for (i = 0; i < 2; ++i) vp9_sbfly(t, s, 4 + 3 * i, 5 + i, 24 - 16 * i, 1);
  for (i = 0; i < 2; ++i) vp9_shad(t, s, 4 + i, 6 + i);
  for (i = 0; i < 2; ++i) vp9_had(t, i, 2 + i, 0);
  for (i = 0; i < 2; ++i) vp9_bfly(t, 2 + 4 * i, 3 + 4 * i, 16, 1);
  vp9_iadst_out_perm(t, 3);
  for (i = 0; i < 4; ++i) t[1 + 2 * i] = -t[1 + 2 * i];
}

static void vp9_iadst16_1d(int32_t *t) {
  int64_t s[16];
  int i, j;
  vp9_iadst_in_perm(t, 4);
  for (i = 0; i < 8; ++i) vp9_sbfly(t, s, 2 * i, 1 + 2 * i, 31 - 4 * i, 1);
  for (i = 0; i < 8; ++i) vp9_shad(t, s, i, 8 + i);
  for (i = 0; i < 4; ++i) vp9_sbfly(t, s, 8 + 2 * i, 9 + 2 * i, 28 - 16 * i, 1);
  for (i = 0; i < 4; ++i) vp9_shad(t, s, 8 + i, 12 + i);
  for (i = 0; i < 4; ++i) vp9_had(t, i, 4 + i, 0);
  for (i = 0; i < 2; ++i)
    for (j = 0; j < 2; ++j)
      vp9_sbfly(t, s, 4 + 8 * i + 3 * j, 5 + 8 * i + j, 24 - 16 * j, 1);
  for (i = 0; i < 2; ++i)
    for (j = 0; j < 2; ++j)
      vp9_shad(t, s, 4 + 8 * j + i, 6 + 8 * j + i);
  for (i = 0; i < 2; ++i)
    for (j = 0; j < 2; ++j)
      vp9_had(t, 8 * j + i, 2 + 8 * j + i, 0);
  for (i = 0; i < 2; ++i)
    for (j = 0; j < 2; ++j)
      vp9_bfly(t, 2 + 4 * j + 8 * i, 3 + 4 * j + 8 * i, 48 + 64 * (i ^ j), 0);
  vp9_iadst_out_perm(t, 4);
  for (i = 0; i < 2; ++i)
    for (j = 0; j < 2; ++j)
      t[1 + 12 * j + 2 * i] = -t[1 + 12 * j + 2 * i];
}

static void vp9_iadst_1d(int32_t *t, int n) {
  if (n == 2) vp9_iadst4_1d(t);
  else if (n == 3) vp9_iadst8_1d(t);
  else vp9_iadst16_1d(t);
}

static void vp9_iwht4_1d(int32_t *t, int shift) {
  int32_t a = t[0] >> shift;
  int32_t c = t[1] >> shift;
  int32_t d = t[2] >> shift;
  int32_t b = t[3] >> shift;
  int32_t e;
  a += c;
  d -= b;
  e = (a - d) >> 1;
  b = e - b;
  c = e - c;
  a -= b;
  d += c;
  t[0] = a;
  t[1] = b;
  t[2] = c;
  t[3] = d;
}

void vp9_itxfm_2d_add_8bit(int tx_sz, int tx_type, int lossless,
                           int32_t *dequant, uint8_t *dst, uint32_t stride) {
  int n = 2 + tx_sz;
  int n0 = 1 << n;
  int row_is_dct = (tx_type == VP9_DCT_DCT || tx_type == VP9_ADST_DCT);
  int col_is_dct = (tx_type == VP9_DCT_DCT || tx_type == VP9_DCT_ADST);
  int shift = (n + 2 < 6) ? (n + 2) : 6;
  int32_t t[32];
  int i, j;

  for (i = 0; i < n0; ++i) {
    for (j = 0; j < n0; ++j) t[j] = dequant[i * n0 + j];
    if (lossless) vp9_iwht4_1d(t, 2);
    else if (row_is_dct) vp9_idct_1d(t, n);
    else vp9_iadst_1d(t, n);
    for (j = 0; j < n0; ++j) dequant[i * n0 + j] = t[j];
  }
  for (j = 0; j < n0; ++j) {
    for (i = 0; i < n0; ++i) t[i] = dequant[i * n0 + j];
    if (lossless) {
      vp9_iwht4_1d(t, 0);
      for (i = 0; i < n0; ++i) {
        dst[(uint32_t)i * stride + (uint32_t)j] =
            vp9_clip_u8((int32_t)dst[(uint32_t)i * stride + (uint32_t)j] + t[i]);
      }
    } else {
      if (col_is_dct) vp9_idct_1d(t, n);
      else vp9_iadst_1d(t, n);
      for (i = 0; i < n0; ++i) {
        int32_t res = vp9_round2_64((int64_t)t[i], shift);
        dst[(uint32_t)i * stride + (uint32_t)j] =
            vp9_clip_u8((int32_t)dst[(uint32_t)i * stride + (uint32_t)j] + res);
      }
    }
  }
}

static inline uint16_t vp9_clip_hbd(int32_t v, int32_t max_val) {
  if (v < 0) return 0u;
  if (v > max_val) return (uint16_t)max_val;
  return (uint16_t)v;
}

void vp9_itxfm_2d_add_hbd(int tx_sz, int tx_type, int lossless, int bd,
                          int32_t *dequant, uint16_t *dst, uint32_t stride) {
  int n = 2 + tx_sz;
  int n0 = 1 << n;
  int row_is_dct = (tx_type == VP9_DCT_DCT || tx_type == VP9_ADST_DCT);
  int col_is_dct = (tx_type == VP9_DCT_DCT || tx_type == VP9_DCT_ADST);
  int shift = (n + 2 < 6) ? (n + 2) : 6;
  int32_t max_val = (1 << bd) - 1;
  int32_t t[32];
  int i, j;

  for (i = 0; i < n0; ++i) {
    for (j = 0; j < n0; ++j) t[j] = dequant[i * n0 + j];
    if (lossless) vp9_iwht4_1d(t, 2);
    else if (row_is_dct) vp9_idct_1d(t, n);
    else vp9_iadst_1d(t, n);
    for (j = 0; j < n0; ++j) dequant[i * n0 + j] = t[j];
  }
  for (j = 0; j < n0; ++j) {
    for (i = 0; i < n0; ++i) t[i] = dequant[i * n0 + j];
    if (lossless) {
      vp9_iwht4_1d(t, 0);
      for (i = 0; i < n0; ++i) {
        dst[(uint32_t)i * stride + (uint32_t)j] =
            vp9_clip_hbd((int32_t)dst[(uint32_t)i * stride + (uint32_t)j] + t[i], max_val);
      }
    } else {
      if (col_is_dct) vp9_idct_1d(t, n);
      else vp9_iadst_1d(t, n);
      for (i = 0; i < n0; ++i) {
        int32_t res = vp9_round2_64((int64_t)t[i], shift);
        dst[(uint32_t)i * stride + (uint32_t)j] =
            vp9_clip_hbd((int32_t)dst[(uint32_t)i * stride + (uint32_t)j] + res, max_val);
      }
    }
  }
}

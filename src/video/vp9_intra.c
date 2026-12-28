/*
 * src/video/vp9_intra.c — Pure C11 freestanding VP9 8-bit intra prediction
 * following VP9 Bitstream & Decoding Process Specification v0.6 §8.5.1.
 */
#include "vp9_intra.h"
#include "vp9_probs.h"

static inline uint32_t vp9_min_u32(uint32_t a, uint32_t b) {
  return (a < b) ? a : b;
}

static inline uint8_t vp9_clip_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static inline uint8_t vp9_avg2(int32_t a, int32_t b) {
  return (uint8_t)((a + b + 1) >> 1);
}

static inline uint8_t vp9_avg3(int32_t a, int32_t b, int32_t c) {
  return (uint8_t)((a + (b << 1) + c + 2) >> 2);
}

void vp9_intra_predict_8bit(int mode, int tx_sz, int have_left, int have_above,
                            int not_on_right, uint8_t *plane, uint32_t stride,
                            uint32_t x, uint32_t y, uint32_t max_x,
                            uint32_t max_y) {
  int log2_sz, sz;
  uint8_t above_buf[65]; /* index 0 holds aboveRow[-1]; i+1 holds aboveRow[i] */
  uint8_t *above = above_buf + 1;
  uint8_t left[32];
  uint8_t pred[32][32];
  int i, j;

  if (!plane || tx_sz < 0 || tx_sz > 3) return;
  log2_sz = tx_sz + 2;
  sz = 1 << log2_sz;

  for (i = 0; i < sz; ++i) {
    if (!have_above) {
      above[i] = 127u;
    } else {
      above[i] = plane[(y - 1u) * stride + vp9_min_u32(max_x, x + (uint32_t)i)];
    }
  }
  for (i = sz; i < 2 * sz; ++i) {
    if (have_above && not_on_right && tx_sz == 0) {
      above[i] = plane[(y - 1u) * stride + vp9_min_u32(max_x, x + (uint32_t)i)];
    } else {
      above[i] = above[sz - 1];
    }
  }
  if (have_above && have_left) {
    above[-1] = plane[(y - 1u) * stride + vp9_min_u32(max_x, x - 1u)];
  } else if (have_above) {
    above[-1] = 129u;
  } else {
    above[-1] = 127u;
  }
  for (i = 0; i < sz; ++i) {
    if (have_left) {
      left[i] = plane[vp9_min_u32(max_y, y + (uint32_t)i) * stride + (x - 1u)];
    } else {
      left[i] = 129u;
    }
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
      for (i = 0; i < sz - 1; ++i) pred[i][0] = vp9_avg2(left[i], left[i + 1]);
      for (i = 0; i < sz - 2; ++i) {
        pred[i][1] = vp9_avg3(left[i], left[i + 1], left[i + 2]);
      }
      pred[sz - 2][1] = vp9_avg3(left[sz - 2], left[sz - 1], left[sz - 1]);
      for (i = sz - 2; i >= 0; --i) {
        for (j = 2; j < sz; ++j) {
          pred[i][j] = pred[i + 1][j - 2];
        }
      }
      break;
    case VP9_D45_PRED:
      for (i = 0; i < sz; ++i) {
        for (j = 0; j < sz; ++j) {
          if (i + j + 2 < sz * 2) {
            pred[i][j] = vp9_avg3(above[i + j], above[i + j + 1], above[i + j + 2]);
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
          if (i & 1) {
            pred[i][j] = vp9_avg3(above[base + j], above[base + j + 1],
                                  above[base + j + 2]);
          } else {
            pred[i][j] = vp9_avg2(above[base + j], above[base + j + 1]);
          }
        }
      }
      break;
    case VP9_D117_PRED:
      for (j = 0; j < sz; ++j) pred[0][j] = vp9_avg2(above[j - 1], above[j]);
      pred[1][0] = vp9_avg3(left[0], above[-1], above[0]);
      for (j = 1; j < sz; ++j) {
        pred[1][j] = vp9_avg3(above[j - 2], above[j - 1], above[j]);
      }
      pred[2][0] = vp9_avg3(above[-1], left[0], left[1]);
      for (i = 3; i < sz; ++i) {
        pred[i][0] = vp9_avg3(left[i - 3], left[i - 2], left[i - 1]);
      }
      for (i = 2; i < sz; ++i) {
        for (j = 1; j < sz; ++j) {
          pred[i][j] = pred[i - 2][j - 1];
        }
      }
      break;
    case VP9_D135_PRED:
      pred[0][0] = vp9_avg3(left[0], above[-1], above[0]);
      for (j = 1; j < sz; ++j) {
        pred[0][j] = vp9_avg3(above[j - 2], above[j - 1], above[j]);
      }
      pred[1][0] = vp9_avg3(above[-1], left[0], left[1]);
      for (i = 2; i < sz; ++i) {
        pred[i][0] = vp9_avg3(left[i - 2], left[i - 1], left[i]);
      }
      for (i = 1; i < sz; ++i) {
        for (j = 1; j < sz; ++j) {
          pred[i][j] = pred[i - 1][j - 1];
        }
      }
      break;
    case VP9_D153_PRED:
      pred[0][0] = vp9_avg2(left[0], above[-1]);
      for (i = 1; i < sz; ++i) pred[i][0] = vp9_avg2(left[i - 1], left[i]);
      pred[0][1] = vp9_avg3(left[0], above[-1], above[0]);
      pred[1][1] = vp9_avg3(above[-1], left[0], left[1]);
      for (i = 2; i < sz; ++i) {
        pred[i][1] = vp9_avg3(left[i - 2], left[i - 1], left[i]);
      }
      for (j = 2; j < sz; ++j) {
        pred[0][j] = vp9_avg3(above[j - 3], above[j - 2], above[j - 1]);
      }
      for (i = 1; i < sz; ++i) {
        for (j = 2; j < sz; ++j) {
          pred[i][j] = pred[i - 1][j - 2];
        }
      }
      break;
    case VP9_TM_PRED:
      for (i = 0; i < sz; ++i) {
        for (j = 0; j < sz; ++j) {
          pred[i][j] = vp9_clip_u8((int32_t)above[j] + (int32_t)left[i] -
                                   (int32_t)above[-1]);
        }
      }
      break;
    default: /* VP9_DC_PRED */
      {
        int32_t sum = 0;
        uint8_t val = 128u;
        if (have_left && have_above) {
          for (i = 0; i < sz; ++i) sum += (int32_t)left[i] + (int32_t)above[i];
          val = (uint8_t)((sum + sz) >> (log2_sz + 1));
        } else if (have_left) {
          for (i = 0; i < sz; ++i) sum += (int32_t)left[i];
          val = (uint8_t)((sum + (1 << (log2_sz - 1))) >> log2_sz);
        } else if (have_above) {
          for (i = 0; i < sz; ++i) sum += (int32_t)above[i];
          val = (uint8_t)((sum + (1 << (log2_sz - 1))) >> log2_sz);
        }
        for (i = 0; i < sz; ++i)
          for (j = 0; j < sz; ++j) pred[i][j] = val;
      }
      break;
  }

  for (i = 0; i < sz; ++i) {
    uint8_t *row = plane + (y + (uint32_t)i) * stride + x;
    for (j = 0; j < sz; ++j) row[j] = pred[i][j];
  }
}

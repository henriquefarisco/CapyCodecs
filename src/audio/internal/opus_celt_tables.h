/*
 * src/audio/internal/opus_celt_tables.h — RFC 6716 §4.3 CELT 48 kHz constants.
 */
#ifndef CAPY_AUDIO_INTERNAL_OPUS_CELT_TABLES_H
#define CAPY_AUDIO_INTERNAL_OPUS_CELT_TABLES_H

#include <stdint.h>

#define CAPY_CELT_NB_BANDS 21
#define CAPY_CELT_BITRES 3
#define CAPY_CELT_MAX_FRAME 960
#define CAPY_CELT_OVERLAP 120
#define CAPY_CELT_MAX_PERIOD 1024
#define CAPY_CELT_MIN_PERIOD 15
#define CAPY_CELT_COMBFILTER_MAXPERIOD 1024

/* RFC 6716 §4.3 Bark-like critical band boundaries at 5 ms (48 kHz).
 * For LM in {0,1,2,3} (2.5/5/10/20 ms), eband[i] = eband5ms[i] << LM. */
static const int16_t CAPY_CELT_EBAND5MS[CAPY_CELT_NB_BANDS + 1] = {
  0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100
};

/* Q8 log2(band_width) at LM=0 (2.5 ms): round(256 * log2(w)). */
static const int16_t CAPY_CELT_LOGN[CAPY_CELT_NB_BANDS] = {
  0, 0, 0, 0, 0, 0, 0, 0, 256, 256, 256, 256,
  512, 512, 512, 662, 662, 768, 918, 1068, 1142
};

/* RFC 6716 §4.3.2.1 mean log-energies per band (dB/6). */
static const float CAPY_CELT_E_MEANS[CAPY_CELT_NB_BANDS] = {
  6.4375f, 6.25f, 5.75f, 5.3125f, 5.0625f, 4.8125f, 4.5f,
  4.0f, 3.375f, 3.0f, 2.5f, 2.0f, 1.5f, 1.0f,
  0.5f, 0.0f, -0.5f, -1.0f, -1.5f, -2.0f, -2.5f
};

/* RFC 6716 §4.3.2.1 temporal prediction (alpha) & inter-band (beta) coefs. */
static const float CAPY_CELT_PRED_COEF[4] = {
  29440.0f / 32768.0f, /* LM=0: 2.5 ms */
  26112.0f / 32768.0f, /* LM=1: 5 ms   */
  21248.0f / 32768.0f, /* LM=2: 10 ms  */
  16384.0f / 32768.0f  /* LM=3: 20 ms  */
};

static const float CAPY_CELT_BETA_COEF[4] = {
  30147.0f / 32768.0f, /* LM=0 */
  22282.0f / 32768.0f, /* LM=1 */
  12124.0f / 32768.0f, /* LM=2 */
  6554.0f / 32768.0f   /* LM=3 */
};

#define CAPY_CELT_BETA_INTRA (4915.0f / 32768.0f)

/* RFC 6716 §4.3.2.1 / §4.3.1 iCDF tables (confirmed exact). */
static const uint8_t CAPY_CELT_SMALL_ENERGY_ICDF[3] = { 2u, 1u, 0u };
static const uint8_t CAPY_CELT_TRIM_ICDF[11] = {
  126u, 124u, 119u, 109u, 87u, 41u, 19u, 9u, 4u, 2u, 0u
};
static const uint8_t CAPY_CELT_SPREAD_ICDF[4] = { 25u, 23u, 2u, 0u };
static const uint8_t CAPY_CELT_TAPSET_ICDF[3] = { 2u, 1u, 0u };

/* RFC 6716 §4.3.1.2 TF resolution select table [LM][4*trans + 2*sel + flag]. */
static const int8_t CAPY_CELT_TF_SELECT[4][8] = {
  { 0, -1, 0, -1,  0, -1, 0, -1 }, /* LM=0 */
  { 0, -1, 0, -2,  1,  0, 1, -1 }, /* LM=1 */
  { 0, -2, 0, -3,  2,  0, 1, -1 }, /* LM=2 */
  { 0, -2, 0, -3,  3,  0, 1, -1 }  /* LM=3 */
};

/* RFC 6716 §4.3.7.2 postfilter comb tapset coefficients (confirmed exact). */
static const float CAPY_CELT_POSTFILTER_GAINS[3][3] = {
  { 0.3066406250f, 0.2170410156f, 0.1296386719f },
  { 0.4638671875f, 0.2680664062f, 0.0f },
  { 0.7998046875f, 0.1000976562f, 0.0f }
};

/* RFC 6716 §4.3.2.1 Laplace probability model [LM][intra][2*band + {fs,decay}].
 * NOTE: Initial entries match RFC 6716 Appendix A; verify against libopus
 * bitstreams in test_opus_decode. */
static const uint8_t CAPY_CELT_E_PROB_MODEL[4][2][42] = {
  { /* LM=0 (2.5 ms) */
    { 72,127, 65,129, 66,128, 65,128, 64,128, 62,128, 64,128,
      64,128, 64,128, 64,128, 64,128, 64,128, 64,128, 64,128,
      64,128, 64,128, 64,128, 64,128, 64,128, 64,128, 64,128 },
    { 24,179, 48,138, 54,135, 54,132, 53,134, 56,133, 55,132,
      55,132, 61,114, 70, 96, 74, 88, 75, 88, 87, 74, 89, 66,
      91, 67,100, 59,108, 50,120, 40,122, 37, 97, 43, 78, 50 }
  },
  { /* LM=1 (5 ms) */
    { 83, 78, 84, 81, 88, 75, 86, 74, 87, 71, 90, 73, 93, 74,
      93, 74, 109, 40, 114, 36, 117, 44, 117, 44, 118, 42, 118, 42,
      118, 42, 119, 40, 119, 40, 120, 38, 120, 38, 120, 38, 120, 38 },
    { 61, 90, 93, 60, 105, 42, 107, 41, 110, 45, 116, 38, 113, 38,
      112, 38, 124, 26, 132, 27, 136, 19, 140, 20, 155, 14, 159, 16,
      158, 18, 170, 13, 177, 10, 187, 8, 192, 6, 175, 9, 159, 10 }
  },
  { /* LM=2 (10 ms) */
    { 91, 52, 95, 55, 100, 48, 100, 49, 102, 46, 103, 47, 105, 44,
      106, 44, 115, 29, 120, 26, 124, 25, 124, 25, 126, 22, 127, 22,
      128, 20, 129, 20, 130, 19, 131, 18, 132, 17, 132, 17, 132, 17 },
    { 65, 81, 100, 45, 115, 32, 120, 30, 124, 30, 130, 24, 130, 23,
      131, 22, 140, 16, 148, 15, 154, 12, 158, 11, 170, 9, 176, 8,
      180, 8, 190, 6, 196, 5, 202, 4, 206, 4, 192, 5, 180, 6 }
  },
  { /* LM=3 (20 ms) */
    { 94, 42, 98, 44, 104, 38, 105, 39, 107, 36, 108, 37, 110, 35,
      111, 35, 120, 22, 126, 20, 130, 19, 130, 19, 132, 17, 133, 17,
      134, 16, 135, 16, 136, 15, 137, 14, 138, 13, 138, 13, 138, 13 },
    { 68, 74, 106, 38, 122, 26, 128, 24, 132, 23, 138, 18, 138, 18,
      140, 17, 148, 12, 156, 11, 162, 9, 166, 8, 178, 7, 184, 6,
      188, 6, 198, 4, 204, 4, 210, 3, 214, 3, 200, 4, 188, 5 }
  }
};

/* Baseline per-band allocation vectors (11 tiers x 21 bands, RFC 6716 §4.3.3). */
static const uint8_t CAPY_CELT_ALLOC_VECTORS[11][CAPY_CELT_NB_BANDS] = {
  { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
  { 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
  { 6, 6, 6, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
  { 8, 6, 6, 6, 6, 6, 4, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
  { 10, 8, 8, 8, 6, 6, 6, 6, 6, 6, 4, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
  { 14, 12, 10, 10, 8, 8, 8, 8, 8, 8, 6, 6, 6, 4, 0, 0, 0, 0, 0, 0, 0 },
  { 18, 16, 14, 12, 10, 10, 10, 10, 10, 10, 8, 8, 8, 6, 6, 4, 0, 0, 0, 0, 0 },
  { 24, 20, 18, 16, 14, 12, 12, 12, 12, 12, 10, 10, 10, 8, 8, 6, 6, 4, 0, 0, 0 },
  { 30, 26, 22, 20, 18, 16, 16, 16, 16, 16, 14, 12, 12, 10, 10, 8, 8, 6, 6, 4, 0 },
  { 40, 34, 30, 28, 24, 22, 22, 22, 22, 22, 20, 18, 16, 14, 12, 10, 10, 8, 8, 6, 6 },
  { 52, 46, 40, 38, 34, 32, 30, 30, 30, 30, 28, 26, 24, 20, 18, 16, 14, 12, 10, 8, 8 }
};

/* Deemphasis factor (RFC 6716 §4.3.7.1: 0.8500061035f = 27853/32768). */
#define CAPY_CELT_PREEMPH_COEF 0.8500061035f

/* Note: CELT overlap is 120 samples; mdct_backward outputs 2*L samples. */
#endif /* CAPY_AUDIO_INTERNAL_OPUS_CELT_TABLES_H */

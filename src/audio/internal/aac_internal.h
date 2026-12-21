#ifndef CAPY_CODECS_AAC_INTERNAL_H
#define CAPY_CODECS_AAC_INTERNAL_H

#include "../aac_decode.h"

#define AAC_PI 3.14159265358979323846
#define AAC_TWO_PI 6.28318530717958647692

#define AAC_ZERO_HCB 0u
#define AAC_NOISE_HCB 13u
#define AAC_INTENSITY_HCB2 14u
#define AAC_INTENSITY_HCB 15u

#define AAC_WIN_ONLY_LONG 0u
#define AAC_WIN_LONG_START 1u
#define AAC_WIN_EIGHT_SHORT 2u
#define AAC_WIN_LONG_STOP 3u

#define AAC_ID_SCE 0u
#define AAC_ID_CPE 1u
#define AAC_ID_CCE 2u
#define AAC_ID_LFE 3u
#define AAC_ID_DSE 4u
#define AAC_ID_PCE 5u
#define AAC_ID_FIL 6u
#define AAC_ID_END 7u

struct aac_bs {
  const uint8_t *data;
  size_t size;
  size_t byte_pos;
  uint64_t buf;
  int bits;
  int err;
};

static inline double aac_fabs(double x) { return x < 0.0 ? -x : x; }

static inline double aac_sin(double x) {
  double x2, term, sum;
  int n;
  if (x > AAC_PI || x < -AAC_PI) {
    long k = (long)(x / AAC_TWO_PI + (x >= 0.0 ? 0.5 : -0.5));
    x -= (double)k * AAC_TWO_PI;
  }
  if (x > AAC_PI * 0.5) x = AAC_PI - x;
  else if (x < -AAC_PI * 0.5) x = -AAC_PI - x;
  x2 = x * x;
  term = x;
  sum = x;
  for (n = 1; n <= 9; ++n) {
    term *= -x2 / (double)((2 * n) * (2 * n + 1));
    sum += term;
  }
  return sum;
}

static inline double aac_cos(double x) { return aac_sin(x + AAC_PI * 0.5); }

static inline double aac_sqrt(double x) {
  double g;
  int i;
  if (x <= 0.0) return 0.0;
  g = x > 1.0 ? x : 1.0;
  for (i = 0; i < 24; ++i) {
    double ng = 0.5 * (g + x / g);
    if (aac_fabs(ng - g) <= 1e-13 * g) return ng;
    g = ng;
  }
  return g;
}

static inline double aac_cbrt(double x) {
  double g;
  int i;
  if (x <= 0.0) return 0.0;
  g = x > 1.0 ? x * 0.5 : 1.0;
  for (i = 0; i < 24; ++i) {
    double ng = (2.0 * g + x / (g * g)) / 3.0;
    if (aac_fabs(ng - g) <= 1e-13 * g) return ng;
    g = ng;
  }
  return g;
}

static inline float aac_pow2_q(int exp_q, const float gain_lut[4]) {
  int iexp = (exp_q >= 0) ? (exp_q / 4) : -(((-exp_q) + 3) / 4);
  int frac = exp_q - iexp * 4;
  float v = gain_lut[frac & 3];
  while (iexp > 0) {
    if (iexp >= 8) { v *= 256.0f; iexp -= 8; }
    else { v *= (float)(1u << (unsigned)iexp); iexp = 0; }
  }
  while (iexp < 0) {
    if (iexp <= -8) { v *= (1.0f / 256.0f); iexp += 8; }
    else { v *= 1.0f / (float)(1u << (unsigned)(-iexp)); iexp = 0; }
  }
  return v;
}

static inline float aac_pow43(const struct capy_aac_dec *dec, int q) {
  int aq = q < 0 ? -q : q;
  float v;
  if (aq == 0) return 0.0f;
  if (aq < 256) v = dec->pow43_lut[aq];
  else v = (float)((double)aq * aac_cbrt((double)aq));
  return q < 0 ? -v : v;
}

static inline uint32_t aac_xorshift32(uint32_t *state) {
  uint32_t x = *state ? *state : 0xA341316Cu;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *state = x;
  return x;
}

static inline void aac_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

void aac_bs_init(struct aac_bs *bs, const uint8_t *data, size_t size);
uint32_t aac_bs_read(struct aac_bs *bs, int n);
void aac_bs_align(struct aac_bs *bs);
uint8_t aac_sfreq_from_rate(uint32_t sr);
int aac_parse_ics_info(struct aac_bs *bs, struct capy_aac_dec *dec,
                       struct capy_aac_ics *ics, int common_window);
int aac_parse_ics(struct aac_bs *bs, struct capy_aac_dec *dec,
                  struct capy_aac_ics *ics, int common_window);
void aac_apply_pulse(struct capy_aac_dec *dec, struct capy_aac_ics *ics);
void aac_apply_pns(struct capy_aac_dec *dec, struct capy_aac_ics *ics);
void aac_apply_tns(struct capy_aac_dec *dec, struct capy_aac_ics *ics);
void aac_apply_cpe_stereo(struct capy_aac_dec *dec, struct capy_aac_ics *l,
                          struct capy_aac_ics *r, int ms_mask);

#endif /* CAPY_CODECS_AAC_INTERNAL_H */

/*
 * src/audio/aac_decode.c — Freestanding ISO/IEC 14496-3 AAC-LC decoder.
 * Zero <math.h>, zero malloc, zero stdio; uses aac_tables.h and mp4_demux.h.
 */
#include "aac_decode.h"
#include "aac_tables.h"
#include "../video/mp4_demux.h"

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

/* ---- Freestanding math helpers (double precision, zero <math.h>) ---- */

static double aac_fabs(double x) { return x < 0.0 ? -x : x; }

static double aac_sin(double x) {
  double x2, term, sum;
  int n;
  /* Reduce to [-pi, pi] */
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

static double aac_cos(double x) { return aac_sin(x + AAC_PI * 0.5); }

static double aac_sqrt(double x) {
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

static double aac_cbrt(double x) {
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

static double aac_bessel_i0(double x) {
  double h = 0.5 * x;
  double h2 = h * h;
  double term = 1.0;
  double sum = 1.0;
  int k;
  for (k = 1; k < 40; ++k) {
    term *= h2 / (double)(k * k);
    sum += term;
    if (term < 1e-15 * sum) break;
  }
  return sum;
}

static void aac_build_kbd(float *dst, uint32_t half, double alpha) {
  double denom = 0.0;
  double acc = 0.0;
  double tmp;
  uint32_t n;
  for (n = 0u; n <= half; ++n) {
    double r = (2.0 * (double)n / (double)half) - 1.0;
    double v = 1.0 - r * r;
    if (v < 0.0) v = 0.0;
    denom += aac_bessel_i0(AAC_PI * alpha * aac_sqrt(v));
  }
  for (n = 0u; n < half; ++n) {
    double r = (2.0 * (double)n / (double)half) - 1.0;
    double v = 1.0 - r * r;
    if (v < 0.0) v = 0.0;
    acc += aac_bessel_i0(AAC_PI * alpha * aac_sqrt(v));
    tmp = aac_sqrt(acc / denom);
    dst[n] = (float)tmp;
    dst[half * 2u - 1u - n] = (float)tmp;
  }
}

static float aac_pow2_q(int exp_q, const float gain_lut[4]) {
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

static float aac_pow43(const struct capy_aac_dec *dec, int q) {
  int aq = q < 0 ? -q : q;
  float v;
  if (aq == 0) return 0.0f;
  if (aq < 256) v = dec->pow43_lut[aq];
  else v = (float)((double)aq * aac_cbrt((double)aq));
  return q < 0 ? -v : v;
}

static uint32_t aac_xorshift32(uint32_t *state) {
  uint32_t x = *state ? *state : 0xA341316Cu;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *state = x;
  return x;
}

static void aac_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

/* ---- Bitstream reader (MSB-first, up to 32-bit peek) ---- */

struct aac_bs {
  const uint8_t *data;
  size_t size;
  size_t byte_pos;
  uint64_t buf;
  int bits;
  int err;
};

static void bs_init(struct aac_bs *bs, const uint8_t *data, size_t size) {
  bs->data = data;
  bs->size = size;
  bs->byte_pos = 0u;
  bs->buf = 0u;
  bs->bits = 0;
  bs->err = 0;
}

static void bs_refill(struct aac_bs *bs, int need) {
  while (bs->bits < need && bs->bits <= 56 && bs->byte_pos < bs->size) {
    bs->buf = (bs->buf << 8) | (uint64_t)bs->data[bs->byte_pos++];
    bs->bits += 8;
  }
}

static uint32_t bs_read(struct aac_bs *bs, int n) {
  uint32_t v;
  if (n <= 0) return 0u;
  bs_refill(bs, n);
  if (bs->bits < n) {
    bs->err = 1;
    bs->bits = 0;
    return 0u;
  }
  bs->bits -= n;
  v = (uint32_t)((bs->buf >> bs->bits) &
                 ((n == 32) ? 0xFFFFFFFFULL : (((uint64_t)1u << n) - 1u)));
  return v;
}

static uint32_t bs_peek_pad(struct aac_bs *bs, int n) {
  bs_refill(bs, n);
  if (bs->bits >= n) {
    return (uint32_t)((bs->buf >> (bs->bits - n)) &
                      (((uint64_t)1u << n) - 1u));
  }
  return (uint32_t)((bs->buf << (n - bs->bits)) &
                    (((uint64_t)1u << n) - 1u));
}

static void bs_drop(struct aac_bs *bs, int n) {
  bs_refill(bs, n);
  if (bs->bits < n) {
    bs->err = 1;
    bs->bits = 0;
    return;
  }
  bs->bits -= n;
}

static void bs_align(struct aac_bs *bs) {
  int rem = bs->bits & 7;
  if (rem > 0) bs->bits -= rem;
}

/* ---- Huffman codebook tables & decoder ---- */

struct aac_hcb {
  const uint8_t *lens;
  const uint16_t *codes;
  uint16_t count;
  uint8_t max_len;
  uint8_t dim;
  uint8_t is_signed;
  uint8_t lav;
};

static const struct aac_hcb k_aac_hcbs[12] = {
  { 0, 0, 0, 0, 0, 0, 0 },
  { k_aac_cb1_len,  k_aac_cb1_code,   81, 11, 4, 1, 1 },
  { k_aac_cb2_len,  k_aac_cb2_code,   81,  9, 4, 1, 1 },
  { k_aac_cb3_len,  k_aac_cb3_code,   81, 16, 4, 0, 2 },
  { k_aac_cb4_len,  k_aac_cb4_code,   81, 12, 4, 0, 2 },
  { k_aac_cb5_len,  k_aac_cb5_code,   81, 13, 2, 1, 4 },
  { k_aac_cb6_len,  k_aac_cb6_code,   81, 11, 2, 1, 4 },
  { k_aac_cb7_len,  k_aac_cb7_code,   64, 12, 2, 0, 7 },
  { k_aac_cb8_len,  k_aac_cb8_code,   64, 10, 2, 0, 7 },
  { k_aac_cb9_len,  k_aac_cb9_code,  169, 15, 2, 0, 12 },
  { k_aac_cb10_len, k_aac_cb10_code, 169, 12, 2, 0, 12 },
  { k_aac_cb11_len, k_aac_cb11_code, 289, 12, 2, 0, 16 }
};

static int hcb_decode_idx(struct aac_bs *bs, uint8_t cb) {
  const struct aac_hcb *h = &k_aac_hcbs[cb];
  uint32_t pk = bs_peek_pad(bs, (int)h->max_len);
  uint16_t i;
  for (i = 0u; i < h->count; ++i) {
    uint8_t l = h->lens[i];
    if ((pk >> (h->max_len - l)) == (uint32_t)h->codes[i]) {
      bs_drop(bs, (int)l);
      return bs->err ? -1 : (int)i;
    }
  }
  bs->err = 1;
  return -1;
}

static int sf_decode_delta(struct aac_bs *bs) {
  uint32_t pk = bs_peek_pad(bs, 19);
  int i;
  for (i = 0; i < 121; ++i) {
    uint8_t l = k_aac_sf_len[i];
    if ((pk >> (19 - (int)l)) == k_aac_sf_code[i]) {
      bs_drop(bs, (int)l);
      return bs->err ? 0 : (i - 60);
    }
  }
  bs->err = 1;
  return 0;
}

static const uint16_t *get_swb_offsets(uint8_t sfreq_idx, int is_short,
                                       uint8_t *out_num_swb) {
  if (is_short) {
    if (sfreq_idx <= 2u) { *out_num_swb = 12u; return k_aac_swb_offset_64k_short; }
    if (sfreq_idx <= 5u) { *out_num_swb = 14u; return k_aac_swb_offset_48k_short; }
    if (sfreq_idx <= 7u) { *out_num_swb = 15u; return k_aac_swb_offset_24k_short; }
    if (sfreq_idx == 8u) { *out_num_swb = 15u; return k_aac_swb_offset_16k_short; }
    *out_num_swb = 15u;
    return k_aac_swb_offset_8k_short;
  }
  if (sfreq_idx <= 1u) { *out_num_swb = 41u; return k_aac_swb_offset_96k_long; }
  if (sfreq_idx == 2u) { *out_num_swb = 47u; return k_aac_swb_offset_64k_long; }
  if (sfreq_idx <= 4u) { *out_num_swb = 49u; return k_aac_swb_offset_48k_long; }
  if (sfreq_idx == 5u) { *out_num_swb = 51u; return k_aac_swb_offset_32k_long; }
  if (sfreq_idx <= 7u) { *out_num_swb = 47u; return k_aac_swb_offset_24k_long; }
  if (sfreq_idx == 8u) { *out_num_swb = 43u; return k_aac_swb_offset_16k_long; }
  *out_num_swb = 40u;
  return k_aac_swb_offset_8k_long;
}

static uint8_t sfreq_from_rate(uint32_t sr) {
  static const uint32_t k_rates[12] = {
    96000u, 88200u, 64000u, 48000u, 44100u, 32000u,
    24000u, 22050u, 16000u, 12000u, 11025u, 8000u
  };
  uint8_t i;
  for (i = 0u; i < 12u; ++i) {
    if (k_rates[i] == sr) return i;
  }
  return 0xFFu;
}

/* ---- Radix-2 complex FFT & fast IMDCT ---- */

static void aac_fft_c(float *re, float *im, uint32_t n) {
  uint32_t i, j, len;
  /* Bit-reversal permutation */
  for (i = 1u, j = 0u; i < n; ++i) {
    uint32_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      float tr = re[i]; re[i] = re[j]; re[j] = tr;
      float ti = im[i]; im[i] = im[j]; im[j] = ti;
    }
  }
  for (len = 2u; len <= n; len <<= 1) {
    double ang = -AAC_TWO_PI / (double)len;
    float wlr = (float)aac_cos(ang);
    float wli = (float)aac_sin(ang);
    uint32_t half = len >> 1;
    for (i = 0u; i < n; i += len) {
      float wr = 1.0f, wi = 0.0f;
      for (j = 0u; j < half; ++j) {
        uint32_t u = i + j;
        uint32_t v = u + half;
        float vr = re[v] * wr - im[v] * wi;
        float vi = re[v] * wi + im[v] * wr;
        float nwr = wr * wlr - wi * wli;
        float nwi = wr * wli + wi * wlr;
        re[v] = re[u] - vr;
        im[v] = im[u] - vi;
        re[u] += vr;
        im[u] += vi;
        wr = nwr;
        wi = nwi;
      }
    }
  }
}

/* Exact N-point AAC IMDCT via N/4-point complex FFT (N = 2048 or 256). */
static void aac_imdct(struct capy_aac_dec *dec, const float *spec, float *out,
                      uint32_t n) {
  uint32_t n2 = n >> 1;
  uint32_t n4 = n >> 2;
  uint32_t n8 = n >> 3;
  float *re = (n == 2048u) ? dec->fft512_re : dec->fft64_re;
  float *im = (n == 2048u) ? dec->fft512_im : dec->fft64_im;
  double ang_step = AAC_TWO_PI / (double)n;
  float scale = 2.0f / (float)n;
  uint32_t k;

  for (k = 0u; k < n4; ++k) {
    double a = ang_step * ((double)k + 0.125);
    float c = (float)aac_cos(a);
    float s = (float)aac_sin(a);
    float xr = spec[2u * k];
    float xi = spec[n2 - 1u - 2u * k];
    re[k] = xr * c + xi * s;
    im[k] = xi * c - xr * s;
  }
  aac_fft_c(re, im, n4);
  for (k = 0u; k < n4; ++k) {
    double a = ang_step * ((double)k + 0.125);
    float c = (float)aac_cos(a);
    float s = (float)aac_sin(a);
    float tr = (re[k] * c + im[k] * s) * scale;
    float ti = (im[k] * c - re[k] * s) * scale;
    if (k < n8) {
      out[n2 + n4 - 1u - 2u * k] = -tr;
      out[n2 + n4 + 2u * k] = -tr;
      out[n4 - 1u - 2u * k] = -ti;
      out[n4 + 2u * k] = ti;
    } else {
      uint32_t m = k - n8;
      out[2u * m] = tr;
      out[n2 - 1u - 2u * m] = -tr;
      out[n2 + 2u * m] = ti;
      out[n - 1u - 2u * m] = ti;
    }
  }
}

/* ---- Initialization ---- */

int capy_aac_init(struct capy_aac_dec *dec, uint32_t sample_rate,
                  uint8_t channels) {
  uint32_t i;
  if (!dec || sample_rate == 0u || channels == 0u || channels > CAPY_AAC_MAX_CH)
    return CAPY_AAC_ERR_INVALID_ARGUMENT;
  uint8_t sfreq = sfreq_from_rate(sample_rate);
  if (sfreq == 0xFFu) return CAPY_AAC_ERR_UNSUPPORTED;
  aac_zero(dec, sizeof(*dec));
  dec->sample_rate = sample_rate;
  dec->sfreq_idx = sfreq;
  dec->channels = channels;
  dec->rng = 0x13579BDFu;
  dec->gain_lut[0] = 1.0f;
  dec->gain_lut[1] = 1.189207115f;
  dec->gain_lut[2] = 1.414213562f;
  dec->gain_lut[3] = 1.681792831f;
  for (i = 0u; i < 2048u; ++i) {
    dec->win_long_sin[i] = (float)aac_sin(AAC_PI * ((double)i + 0.5) / 2048.0);
  }
  for (i = 0u; i < 256u; ++i) {
    dec->win_short_sin[i] = (float)aac_sin(AAC_PI * ((double)i + 0.5) / 256.0);
  }
  aac_build_kbd(dec->win_long_kbd, 1024u, 4.0);
  aac_build_kbd(dec->win_short_kbd, 128u, 6.0);
  for (i = 0u; i < 256u; ++i) {
    dec->pow43_lut[i] = (float)((double)i * aac_cbrt((double)i));
  }
  dec->initialized = 1;
  return CAPY_AAC_OK;
}

/* ---- ICS syntax parsers ---- */

static int parse_ics_info(struct aac_bs *bs, struct capy_aac_dec *dec,
                          struct capy_aac_ics *ics, int common_window) {
  uint32_t g, i;
  (void)common_window;
  (void)bs_read(bs, 1); /* ics_reserved_bit */
  ics->window_sequence = (uint8_t)bs_read(bs, 2);
  ics->window_shape = (uint8_t)bs_read(bs, 1);
  if (ics->window_sequence == AAC_WIN_EIGHT_SHORT) {
    uint8_t grouping;
    ics->max_sfb = (uint8_t)bs_read(bs, 4);
    grouping = (uint8_t)bs_read(bs, 7);
    ics->num_windows = 8u;
    ics->num_window_groups = 1u;
    ics->group_len[0] = 1u;
    for (i = 0u; i < 7u; ++i) {
      if (grouping & (1u << (6u - i))) {
        ics->group_len[ics->num_window_groups - 1u]++;
      } else {
        ics->group_len[ics->num_window_groups++] = 1u;
      }
    }
    (void)get_swb_offsets(dec->sfreq_idx, 1, &ics->num_swb);
  } else {
    uint32_t pred;
    ics->max_sfb = (uint8_t)bs_read(bs, 6);
    ics->num_windows = 1u;
    ics->num_window_groups = 1u;
    ics->group_len[0] = 1u;
    (void)get_swb_offsets(dec->sfreq_idx, 0, &ics->num_swb);
    pred = bs_read(bs, 1);
    if (pred) return CAPY_AAC_ERR_UNSUPPORTED; /* Main profile LTP/pred not LC */
  }
  if (ics->max_sfb > ics->num_swb) return CAPY_AAC_ERR_CORRUPT;
  for (g = 0u; g < ics->num_window_groups; ++g) {
    ics->num_sec[g] = 0u;
  }
  return bs->err ? CAPY_AAC_ERR_TRUNCATED : CAPY_AAC_OK;
}

static int parse_section_data(struct aac_bs *bs, struct capy_aac_ics *ics) {
  uint32_t g;
  int sect_bits = (ics->window_sequence == AAC_WIN_EIGHT_SHORT) ? 3 : 5;
  uint32_t sect_esc = (1u << sect_bits) - 1u;
  for (g = 0u; g < ics->num_window_groups; ++g) {
    uint32_t k = 0u, sec = 0u;
    while (k < ics->max_sfb) {
      uint8_t cb = (uint8_t)bs_read(bs, 4);
      uint32_t len = 0u;
      uint32_t incr;
      if (cb == 12u) return CAPY_AAC_ERR_CORRUPT;
      do {
        incr = bs_read(bs, sect_bits);
        len += incr;
        if (bs->err) return CAPY_AAC_ERR_TRUNCATED;
      } while (incr == sect_esc);
      if (len == 0u || k + len > ics->max_sfb || sec >= 64u)
        return CAPY_AAC_ERR_CORRUPT;
      ics->sect_cb[g][sec] = cb;
      ics->sect_start[g][sec] = (uint8_t)k;
      ics->sect_end[g][sec] = (uint8_t)(k + len);
      {
        uint32_t sfb;
        for (sfb = k; sfb < k + len; ++sfb) ics->sfb_cb[g][sfb] = cb;
      }
      k += len;
      sec++;
    }
    ics->num_sec[g] = (uint8_t)sec;
  }
  return bs->err ? CAPY_AAC_ERR_TRUNCATED : CAPY_AAC_OK;
}

static int parse_sf_data(struct aac_bs *bs, struct capy_aac_ics *ics,
                         int global_gain) {
  uint32_t g, sfb;
  int sf = global_gain;
  int is_pos = 0;
  int noise_energy = global_gain - 90;
  int noise_pcm = 1;
  for (g = 0u; g < ics->num_window_groups; ++g) {
    for (sfb = 0u; sfb < ics->max_sfb; ++sfb) {
      uint8_t cb = ics->sfb_cb[g][sfb];
      if (cb == AAC_ZERO_HCB) {
        ics->sf[g][sfb] = 0;
      } else if (cb == AAC_INTENSITY_HCB || cb == AAC_INTENSITY_HCB2) {
        is_pos += sf_decode_delta(bs);
        ics->sf[g][sfb] = (int16_t)is_pos;
      } else if (cb == AAC_NOISE_HCB) {
        if (noise_pcm) {
          noise_pcm = 0;
          noise_energy += (int)bs_read(bs, 9) - 256;
        } else {
          noise_energy += sf_decode_delta(bs);
        }
        ics->sf[g][sfb] = (int16_t)noise_energy;
      } else {
        sf += sf_decode_delta(bs);
        if (sf < 0 || sf > 255) {
          if (sf < 0) sf = 0;
          else sf = 255;
        }
        ics->sf[g][sfb] = (int16_t)sf;
      }
      if (bs->err) return CAPY_AAC_ERR_TRUNCATED;
    }
  }
  return CAPY_AAC_OK;
}

static int parse_pulse_data(struct aac_bs *bs, struct capy_aac_ics *ics) {
  uint32_t i;
  ics->pulse_count = (uint8_t)(bs_read(bs, 2) + 1u);
  ics->pulse_start_sfb = (uint8_t)bs_read(bs, 6);
  if (ics->pulse_start_sfb >= ics->num_swb) return CAPY_AAC_ERR_CORRUPT;
  for (i = 0u; i < ics->pulse_count; ++i) {
    ics->pulse_offset[i] = (uint8_t)bs_read(bs, 5);
    ics->pulse_amp[i] = (uint8_t)bs_read(bs, 4);
  }
  return bs->err ? CAPY_AAC_ERR_TRUNCATED : CAPY_AAC_OK;
}

static int parse_tns_data(struct aac_bs *bs, struct capy_aac_ics *ics) {
  uint32_t w, f, i, j;
  int is_short = (ics->window_sequence == AAC_WIN_EIGHT_SHORT);
  int n_bits = is_short ? 1 : 2;
  int len_bits = is_short ? 4 : 6;
  int ord_bits = is_short ? 3 : 5;
  int max_ord = is_short ? 7 : 12;

  for (w = 0u; w < ics->num_windows; ++w) {
    uint8_t nf = (uint8_t)bs_read(bs, n_bits);
    ics->tns_n_filt[w] = nf;
    if (nf == 0u) continue;
    {
      uint8_t cres = (uint8_t)bs_read(bs, 1);
      int cbits_base = cres ? 4 : 3;
      double iq_fac = (double)(1u << (cres ? 3u : 2u));
      ics->tns_coef_res[w] = cres;
      for (f = 0u; f < nf; ++f) {
        uint8_t length = (uint8_t)bs_read(bs, len_bits);
        uint8_t order = (uint8_t)bs_read(bs, ord_bits);
        uint8_t dir = 0u, comp = 0u;
        float k_ref[21];
        float a[21], b[21];
        if (order > max_ord) return CAPY_AAC_ERR_CORRUPT;
        ics->tns_length[w][f] = length;
        ics->tns_order[w][f] = order;
        if (order > 0u) {
          int cbits, sign_bit, sign_mask;
          dir = (uint8_t)bs_read(bs, 1);
          comp = (uint8_t)bs_read(bs, 1);
          ics->tns_direction[w][f] = dir;
          cbits = cbits_base - (int)comp;
          sign_bit = 1 << (cbits - 1);
          sign_mask = (1 << cbits) - 1;
          for (i = 0u; i < order; ++i) {
            int raw = (int)bs_read(bs, cbits) & sign_mask;
            int sv = (raw & sign_bit) ? (raw - (1 << cbits)) : raw;
            double dval = (sv >= 0) ? ((double)sv / (iq_fac - 0.5))
                                    : ((double)sv / (iq_fac + 0.5));
            k_ref[i] = (float)aac_sin(dval * (AAC_PI * 0.5));
          }
          /* Convert reflection coefficients to LPC coefficients */
          for (i = 0u; i <= order; ++i) { a[i] = 0.0f; b[i] = 0.0f; }
          a[0] = 1.0f;
          for (i = 1u; i <= order; ++i) {
            a[i] = k_ref[i - 1u];
            for (j = 1u; j < i; ++j) b[j] = a[j] + k_ref[i - 1u] * a[i - j];
            for (j = 1u; j < i; ++j) a[j] = b[j];
          }
          for (i = 0u; i <= order; ++i) ics->tns_lpc[w][f][i] = a[i];
        }
      }
    }
  }
  return bs->err ? CAPY_AAC_ERR_TRUNCATED : CAPY_AAC_OK;
}

static int parse_spectral_data(struct aac_bs *bs, struct capy_aac_dec *dec,
                               struct capy_aac_ics *ics) {
  int is_short = (ics->window_sequence == AAC_WIN_EIGHT_SHORT);
  uint8_t nswb = 0u;
  const uint16_t *swb = get_swb_offsets(dec->sfreq_idx, is_short, &nswb);
  uint32_t g, s, win_base = 0u;
  aac_zero(ics->coef, sizeof(ics->coef));

  for (g = 0u; g < ics->num_window_groups; ++g) {
    uint32_t g_len = ics->group_len[g];
    uint32_t w;
    for (s = 0u; s < ics->num_sec[g]; ++s) {
      uint8_t cb = ics->sect_cb[g][s];
      uint32_t st = ics->sect_start[g][s];
      uint32_t en = ics->sect_end[g][s];
      if (cb == AAC_ZERO_HCB || cb >= AAC_NOISE_HCB) continue;
      if (cb > 11u) return CAPY_AAC_ERR_CORRUPT;
      for (w = 0u; w < g_len; ++w) {
        uint32_t sfb;
        uint32_t base = (win_base + w) * 128u;
        if (!is_short) base = 0u;
        for (sfb = st; sfb < en; ++sfb) {
          uint32_t bin0 = swb[sfb];
          uint32_t bin1 = swb[sfb + 1u];
          uint32_t bin;
          const struct aac_hcb *h = &k_aac_hcbs[cb];
          int sf = ics->sf[g][sfb];
          float gain = aac_pow2_q(sf - 100, dec->gain_lut);
          for (bin = bin0; bin < bin1; bin += h->dim) {
            int idx = hcb_decode_idx(bs, cb);
            int q[4] = { 0, 0, 0, 0 };
            int d;
            if (idx < 0) return CAPY_AAC_ERR_TRUNCATED;
            if (h->dim == 4u) {
              if (h->is_signed) {
                q[0] = (idx / 27) - 1;
                q[1] = ((idx / 9) % 3) - 1;
                q[2] = ((idx / 3) % 3) - 1;
                q[3] = (idx % 3) - 1;
              } else {
                q[0] = idx / 27;
                q[1] = (idx / 9) % 3;
                q[2] = (idx / 3) % 3;
                q[3] = idx % 3;
              }
            } else {
              int b = (int)h->lav * (h->is_signed ? 2 : 1) + 1;
              if (h->is_signed) {
                q[0] = (idx / b) - (int)h->lav;
                q[1] = (idx % b) - (int)h->lav;
              } else {
                q[0] = idx / b;
                q[1] = idx % b;
              }
            }
            if (!h->is_signed) {
              for (d = 0; d < (int)h->dim; ++d) {
                if (q[d] != 0) {
                  if (bs_read(bs, 1)) q[d] = -q[d];
                }
              }
            }
            if (cb == 11u) {
              for (d = 0; d < 2; ++d) {
                if (q[d] == 16 || q[d] == -16) {
                  int neg = q[d] < 0;
                  int esc_n = 0;
                  uint32_t mag;
                  while (esc_n < 16 && bs_read(bs, 1)) esc_n++;
                  mag = (1u << (esc_n + 4)) + bs_read(bs, esc_n + 4);
                  q[d] = neg ? -(int)mag : (int)mag;
                }
              }
            }
            for (d = 0; d < (int)h->dim; ++d) {
              if (base + bin + (uint32_t)d < 1024u) {
                ics->coef[base + bin + (uint32_t)d] = aac_pow43(dec, q[d]) * gain;
              }
            }
          }
        }
      }
    }
    win_base += g_len;
  }
  return bs->err ? CAPY_AAC_ERR_TRUNCATED : CAPY_AAC_OK;
}

static void aac_apply_pulse(struct capy_aac_dec *dec, struct capy_aac_ics *ics) {
  uint8_t nswb = 0u;
  const uint16_t *swb = get_swb_offsets(dec->sfreq_idx, 0, &nswb);
  uint32_t i, k;
  if (!ics->pulse_present || ics->window_sequence == AAC_WIN_EIGHT_SHORT) return;
  k = swb[ics->pulse_start_sfb];
  for (i = 0u; i < ics->pulse_count; ++i) {
    k += ics->pulse_offset[i];
    if (k < 1024u) {
      int q = (int)ics->pulse_amp[i];
      /* Simplified post-quant approximation for rare pulse blocks */
      float add = aac_pow43(dec, q) * 0.125f;
      ics->coef[k] += (ics->coef[k] >= 0.0f) ? add : -add;
    }
  }
}

static void aac_apply_pns(struct capy_aac_dec *dec, struct capy_aac_ics *ics) {
  int is_short = (ics->window_sequence == AAC_WIN_EIGHT_SHORT);
  uint8_t nswb = 0u;
  const uint16_t *swb = get_swb_offsets(dec->sfreq_idx, is_short, &nswb);
  uint32_t g, w, sfb, k, win_base = 0u;
  for (g = 0u; g < ics->num_window_groups; ++g) {
    for (w = 0u; w < ics->group_len[g]; ++w) {
      uint32_t base = is_short ? (win_base + w) * 128u : 0u;
      for (sfb = 0u; sfb < ics->max_sfb; ++sfb) {
        if (ics->sfb_cb[g][sfb] != AAC_NOISE_HCB) continue;
        {
          uint32_t b0 = swb[sfb], b1 = swb[sfb + 1u];
          double energy = 0.0;
          float scale = aac_pow2_q((int)ics->sf[g][sfb] - 100, dec->gain_lut);
          for (k = b0; k < b1; ++k) {
            float r = (float)((int32_t)(aac_xorshift32(&dec->rng) & 0xFFFFu) - 32768) /
                      32768.0f;
            ics->coef[base + k] = r;
            energy += (double)r * (double)r;
          }
          if (energy > 1e-12) {
            float norm = scale / (float)aac_sqrt(energy);
            for (k = b0; k < b1; ++k) ics->coef[base + k] *= norm;
          }
        }
      }
    }
    win_base += ics->group_len[g];
  }
}

static void aac_apply_tns(struct capy_aac_dec *dec, struct capy_aac_ics *ics) {
  int is_short = (ics->window_sequence == AAC_WIN_EIGHT_SHORT);
  uint8_t nswb = 0u;
  const uint16_t *swb = get_swb_offsets(dec->sfreq_idx, is_short, &nswb);
  uint32_t w, f, i;
  if (!ics->tns_present) return;
  for (w = 0u; w < ics->num_windows; ++w) {
    uint32_t base = is_short ? w * 128u : 0u;
    int bot = (int)ics->num_swb;
    if (bot > (int)ics->max_sfb) bot = (int)ics->max_sfb;
    for (f = 0u; f < ics->tns_n_filt[w]; ++f) {
      int top = bot;
      int start, end, inc, pos;
      uint8_t ord = ics->tns_order[w][f];
      bot = top - (int)ics->tns_length[w][f];
      if (bot < 0) bot = 0;
      if (ord == 0u || top <= bot) continue;
      start = (int)swb[bot];
      end = (int)swb[top];
      if (ics->tns_direction[w][f]) {
        int tmp = start;
        start = end - 1;
        end = tmp - 1;
        inc = -1;
      } else {
        inc = 1;
      }
      for (pos = start; pos != end; pos += inc) {
        double sum = (double)ics->coef[base + (uint32_t)pos];
        for (i = 1u; i <= ord; ++i) {
          int prev = pos - (int)i * inc;
          if (prev < 0 || prev >= (is_short ? 128 : 1024)) break;
          sum -= (double)ics->tns_lpc[w][f][i] *
                 (double)ics->coef[base + (uint32_t)prev];
        }
        ics->coef[base + (uint32_t)pos] = (float)sum;
      }
    }
  }
}

static void aac_apply_cpe_stereo(struct capy_aac_dec *dec,
                                 struct capy_aac_ics *l,
                                 struct capy_aac_ics *r, int ms_mask) {
  int is_short = (l->window_sequence == AAC_WIN_EIGHT_SHORT);
  uint8_t nswb = 0u;
  const uint16_t *swb = get_swb_offsets(dec->sfreq_idx, is_short, &nswb);
  uint32_t g, w, sfb, k, win_base = 0u;
  for (g = 0u; g < l->num_window_groups; ++g) {
    for (w = 0u; w < l->group_len[g]; ++w) {
      uint32_t base = is_short ? (win_base + w) * 128u : 0u;
      for (sfb = 0u; sfb < l->max_sfb; ++sfb) {
        uint8_t rcb = r->sfb_cb[g][sfb];
        uint32_t b0 = swb[sfb], b1 = swb[sfb + 1u];
        if (rcb == AAC_INTENSITY_HCB || rcb == AAC_INTENSITY_HCB2) {
          int inv = (rcb == AAC_INTENSITY_HCB) ? 1 : -1;
          float scale = aac_pow2_q(-(int)r->sf[g][sfb], dec->gain_lut);
          if (ms_mask == 1 && l->ms_used[g][sfb]) inv = -inv;
          for (k = b0; k < b1; ++k) {
            r->coef[base + k] = l->coef[base + k] * scale * (float)inv;
          }
        } else if ((ms_mask == 2 || (ms_mask == 1 && l->ms_used[g][sfb])) &&
                   l->sfb_cb[g][sfb] != AAC_NOISE_HCB &&
                   rcb != AAC_NOISE_HCB) {
          for (k = b0; k < b1; ++k) {
            float m = l->coef[base + k];
            float s = r->coef[base + k];
            l->coef[base + k] = m + s;
            r->coef[base + k] = m - s;
          }
        }
      }
    }
    win_base += l->group_len[g];
  }
}

static int parse_ics(struct aac_bs *bs, struct capy_aac_dec *dec,
                     struct capy_aac_ics *ics, int common_window) {
  int global_gain = (int)bs_read(bs, 8);
  int rc;
  if (!common_window) {
    rc = parse_ics_info(bs, dec, ics, 0);
    if (rc != CAPY_AAC_OK) return rc;
  }
  rc = parse_section_data(bs, ics);
  if (rc != CAPY_AAC_OK) return rc;
  rc = parse_sf_data(bs, ics, global_gain);
  if (rc != CAPY_AAC_OK) return rc;
  ics->pulse_present = (uint8_t)bs_read(bs, 1);
  if (ics->pulse_present) {
    rc = parse_pulse_data(bs, ics);
    if (rc != CAPY_AAC_OK) return rc;
  }
  ics->tns_present = (uint8_t)bs_read(bs, 1);
  if (ics->tns_present) {
    rc = parse_tns_data(bs, ics);
    if (rc != CAPY_AAC_OK) return rc;
  }
  if (bs_read(bs, 1)) return CAPY_AAC_ERR_UNSUPPORTED; /* gain_control */
  return parse_spectral_data(bs, dec, ics);
}

static int16_t aac_clip_i16(float v) {
  if (v >= 32767.0f) return 32767;
  if (v <= -32768.0f) return -32768;
  return (int16_t)(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
}

static void aac_filterbank(struct capy_aac_dec *dec, const struct capy_aac_ics *ics,
                           uint32_t ch, int16_t *pcm_out, uint32_t out_stride) {
  const float *wl_prev = dec->prev_win_shape[ch] ? dec->win_long_kbd : dec->win_long_sin;
  const float *wl_cur = ics->window_shape ? dec->win_long_kbd : dec->win_long_sin;
  const float *ws_prev = dec->prev_win_shape[ch] ? dec->win_short_kbd : dec->win_short_sin;
  const float *ws_cur = ics->window_shape ? dec->win_short_kbd : dec->win_short_sin;
  float *ov = dec->overlap[ch];
  float *tb = dec->time_buf;
  uint32_t i, w;

  if (ics->window_sequence == AAC_WIN_EIGHT_SHORT) {
    float sb[256];
    aac_zero(tb, sizeof(dec->time_buf));
    for (w = 0u; w < 8u; ++w) {
      const float *w_left = (w == 0u) ? ws_prev : ws_cur;
      aac_imdct(dec, ics->coef + w * 128u, sb, 256u);
      for (i = 0u; i < 128u; ++i) {
        tb[448u + w * 128u + i] += sb[i] * w_left[i];
        tb[576u + w * 128u + i] += sb[128u + i] * ws_cur[128u + i];
      }
    }
    for (i = 0u; i < 1024u; ++i) {
      float s = ov[i] + tb[i];
      pcm_out[(size_t)i * out_stride] = aac_clip_i16(s);
      ov[i] = tb[1024u + i];
    }
  } else {
    aac_imdct(dec, ics->coef, tb, 2048u);
    /* Left half windowing + overlap-add */
    if (dec->prev_win_seq[ch] == AAC_WIN_LONG_START ||
        dec->prev_win_seq[ch] == AAC_WIN_EIGHT_SHORT) {
      for (i = 0u; i < 448u; ++i) {
        pcm_out[(size_t)i * out_stride] = aac_clip_i16(ov[i]);
      }
      for (i = 0u; i < 128u; ++i) {
        pcm_out[(size_t)(448u + i) * out_stride] =
            aac_clip_i16(ov[448u + i] + tb[448u + i] * ws_prev[i]);
      }
      for (i = 576u; i < 1024u; ++i) {
        pcm_out[(size_t)i * out_stride] = aac_clip_i16(ov[i] + tb[i]);
      }
    } else {
      for (i = 0u; i < 1024u; ++i) {
        pcm_out[(size_t)i * out_stride] = aac_clip_i16(ov[i] + tb[i] * wl_prev[i]);
      }
    }
    /* Right half windowing -> overlap buffer */
    if (ics->window_sequence == AAC_WIN_LONG_START) {
      for (i = 0u; i < 448u; ++i) ov[i] = tb[1024u + i];
      for (i = 0u; i < 128u; ++i) ov[448u + i] = tb[1472u + i] * ws_cur[128u + i];
      for (i = 576u; i < 1024u; ++i) ov[i] = 0.0f;
    } else {
      for (i = 0u; i < 1024u; ++i) ov[i] = tb[1024u + i] * wl_cur[1024u + i];
    }
  }
  dec->prev_win_seq[ch] = ics->window_sequence;
  dec->prev_win_shape[ch] = ics->window_shape;
}

int capy_aac_decode_frame(struct capy_aac_dec *dec, const uint8_t *frame,
                          size_t len, int16_t *pcm_out, size_t pcm_cap_frames,
                          size_t *out_frames) {
  struct aac_bs bs;
  uint32_t out_ch = 0u;
  int done = 0;

  if (out_frames) *out_frames = 0u;
  if (!dec || !dec->initialized || !frame || len == 0u || !pcm_out ||
      pcm_cap_frames < CAPY_AAC_FRAME_SAMPLES) {
    return CAPY_AAC_ERR_INVALID_ARGUMENT;
  }
  bs_init(&bs, frame, len);
  while (!done && !bs.err) {
    uint32_t elem = bs_read(&bs, 3);
    if (bs.err) break;
    if (elem == AAC_ID_END) {
      done = 1;
      break;
    }
    if (elem == AAC_ID_SCE || elem == AAC_ID_LFE) {
      int rc;
      (void)bs_read(&bs, 4); /* tag */
      aac_zero(&dec->ics[0], sizeof(dec->ics[0]));
      rc = parse_ics(&bs, dec, &dec->ics[0], 0);
      if (rc != CAPY_AAC_OK) return rc;
      aac_apply_pulse(dec, &dec->ics[0]);
      aac_apply_pns(dec, &dec->ics[0]);
      aac_apply_tns(dec, &dec->ics[0]);
      if (elem == AAC_ID_SCE && out_ch < dec->channels) {
        aac_filterbank(dec, &dec->ics[0], out_ch, pcm_out + out_ch,
                       dec->channels);
        out_ch++;
      }
    } else if (elem == AAC_ID_CPE) {
      int common_win, ms_mask = 0, rc;
      uint32_t g, sfb;
      (void)bs_read(&bs, 4); /* tag */
      aac_zero(&dec->ics[0], sizeof(dec->ics[0]));
      aac_zero(&dec->ics[1], sizeof(dec->ics[1]));
      common_win = (int)bs_read(&bs, 1);
      if (common_win) {
        rc = parse_ics_info(&bs, dec, &dec->ics[0], 1);
        if (rc != CAPY_AAC_OK) return rc;
        ms_mask = (int)bs_read(&bs, 2);
        if (ms_mask == 1) {
          for (g = 0u; g < dec->ics[0].num_window_groups; ++g) {
            for (sfb = 0u; sfb < dec->ics[0].max_sfb; ++sfb) {
              dec->ics[0].ms_used[g][sfb] = (uint8_t)bs_read(&bs, 1);
            }
          }
        }
        dec->ics[1] = dec->ics[0];
      }
      rc = parse_ics(&bs, dec, &dec->ics[0], common_win);
      if (rc != CAPY_AAC_OK) return rc;
      rc = parse_ics(&bs, dec, &dec->ics[1], common_win);
      if (rc != CAPY_AAC_OK) return rc;
      aac_apply_pulse(dec, &dec->ics[0]);
      aac_apply_pulse(dec, &dec->ics[1]);
      aac_apply_pns(dec, &dec->ics[0]);
      aac_apply_pns(dec, &dec->ics[1]);
      if (common_win) aac_apply_cpe_stereo(dec, &dec->ics[0], &dec->ics[1], ms_mask);
      aac_apply_tns(dec, &dec->ics[0]);
      aac_apply_tns(dec, &dec->ics[1]);
      if (dec->channels == 1u) {
        uint32_t i;
        int16_t tmp_r[1024];
        aac_filterbank(dec, &dec->ics[0], 0u, pcm_out, 1u);
        aac_filterbank(dec, &dec->ics[1], 0u, tmp_r, 1u);
        for (i = 0u; i < 1024u; ++i) {
          pcm_out[i] = (int16_t)(((int32_t)pcm_out[i] + (int32_t)tmp_r[i]) >> 1);
        }
        out_ch = 1u;
      } else if (out_ch + 1u < dec->channels) {
        aac_filterbank(dec, &dec->ics[0], out_ch, pcm_out + out_ch, dec->channels);
        aac_filterbank(dec, &dec->ics[1], out_ch + 1u, pcm_out + out_ch + 1u,
                       dec->channels);
        out_ch += 2u;
      }
    } else if (elem == AAC_ID_DSE) {
      int byte_align;
      uint32_t cnt, i;
      (void)bs_read(&bs, 4);
      byte_align = (int)bs_read(&bs, 1);
      cnt = bs_read(&bs, 8);
      if (cnt == 255u) cnt += bs_read(&bs, 8);
      if (byte_align) bs_align(&bs);
      for (i = 0u; i < cnt && !bs.err; ++i) (void)bs_read(&bs, 8);
    } else if (elem == AAC_ID_FIL) {
      uint32_t cnt = bs_read(&bs, 4);
      uint32_t i;
      if (cnt == 15u) cnt += bs_read(&bs, 8) - 1u;
      for (i = 0u; i < cnt && !bs.err; ++i) (void)bs_read(&bs, 8);
    } else {
      return CAPY_AAC_ERR_UNSUPPORTED;
    }
  }
  if (!done) return CAPY_AAC_ERR_CORRUPT;
  if (out_frames) *out_frames = CAPY_AAC_FRAME_SAMPLES;
  return CAPY_AAC_OK;
}

static void put_le16(uint8_t *d, uint16_t v) {
  d[0] = (uint8_t)(v & 0xFFu);
  d[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *d, uint32_t v) {
  d[0] = (uint8_t)(v & 0xFFu);
  d[1] = (uint8_t)((v >> 8) & 0xFFu);
  d[2] = (uint8_t)((v >> 16) & 0xFFu);
  d[3] = (uint8_t)(v >> 24);
}

int capy_aac_decode_mp4_to_wav(struct capy_aac_dec *dec, const uint8_t *mp4,
                               size_t mp4_len, uint8_t *wav_out,
                               size_t wav_cap, size_t *wav_len_out,
                               uint32_t max_seconds) {
  struct mp4_audio_demux ad;
  uint32_t sr, out_sr, out_ch, decim = 1u, i, written_frames = 0u;
  uint32_t max_samples, target_frames, max_out_frames;
  size_t pcm_off = 44u;
  int16_t frame_pcm[2048];
  uint8_t src_ch;

  if (wav_len_out) *wav_len_out = 0u;
  if (!dec || !mp4 || mp4_len == 0u || !wav_out || wav_cap < 48u)
    return CAPY_AAC_ERR_INVALID_ARGUMENT;
  if (mp4_parse_audio_memory(mp4, mp4_len, 4096u, &ad) != 0)
    return CAPY_AAC_ERR_CORRUPT;
  sr = ad.sample_rate ? ad.sample_rate : 44100u;
  src_ch = (ad.channels == 1u) ? 1u : 2u;
  if (capy_aac_init(dec, sr, src_ch) != CAPY_AAC_OK)
    return CAPY_AAC_ERR_UNSUPPORTED;

  max_samples = ad.sample_count;
  if (max_seconds > 0u) {
    uint32_t lim_s = (uint32_t)(((uint64_t)max_seconds * sr) / 1024u) + 1u;
    if (lim_s < max_samples) max_samples = lim_s;
  }
  target_frames = max_samples * 1024u;
  out_ch = src_ch;
  out_sr = sr;
  if ((size_t)target_frames * out_ch * 2u + 44u > wav_cap) {
    out_ch = 1u;
  }
  if ((size_t)target_frames * out_ch * 2u + 44u > wav_cap) {
    decim = 2u;
    out_sr = sr / 2u;
  }
  max_out_frames = (uint32_t)((wav_cap - 44u) / (out_ch * 2u));

  for (i = 0u; i < max_samples && written_frames < max_out_frames; ++i) {
    struct mp4_sample_info samp;
    size_t nf = 0u;
    uint32_t f;
    if (mp4_get_audio_sample(mp4, mp4_len, &ad, i, &samp) != 0) break;
    if (capy_aac_decode_frame(dec, mp4 + samp.offset, samp.size, frame_pcm,
                              1024u, &nf) != CAPY_AAC_OK) {
      if (i == 0u) return CAPY_AAC_ERR_CORRUPT;
      break;
    }
    for (f = 0u; f < (uint32_t)nf && written_frames < max_out_frames; f += decim) {
      if (out_ch == 2u && src_ch == 2u) {
        put_le16(wav_out + pcm_off, (uint16_t)frame_pcm[f * 2u]);
        put_le16(wav_out + pcm_off + 2u, (uint16_t)frame_pcm[f * 2u + 1u]);
        pcm_off += 4u;
      } else if (src_ch == 2u) {
        int32_t s = ((int32_t)frame_pcm[f * 2u] + (int32_t)frame_pcm[f * 2u + 1u]) >> 1;
        put_le16(wav_out + pcm_off, (uint16_t)(int16_t)s);
        pcm_off += 2u;
      } else {
        put_le16(wav_out + pcm_off, (uint16_t)frame_pcm[f]);
        pcm_off += 2u;
      }
      written_frames++;
    }
  }
  if (written_frames == 0u) return CAPY_AAC_ERR_CORRUPT;

  {
    uint32_t data_bytes = (uint32_t)(pcm_off - 44u);
    uint32_t byte_rate = out_sr * out_ch * 2u;
    uint16_t block_align = (uint16_t)(out_ch * 2u);
    wav_out[0] = 'R'; wav_out[1] = 'I'; wav_out[2] = 'F'; wav_out[3] = 'F';
    put_le32(wav_out + 4u, 36u + data_bytes);
    wav_out[8] = 'W'; wav_out[9] = 'A'; wav_out[10] = 'V'; wav_out[11] = 'E';
    wav_out[12] = 'f'; wav_out[13] = 'm'; wav_out[14] = 't'; wav_out[15] = ' ';
    put_le32(wav_out + 16u, 16u);
    put_le16(wav_out + 20u, 1u);
    put_le16(wav_out + 22u, (uint16_t)out_ch);
    put_le32(wav_out + 24u, out_sr);
    put_le32(wav_out + 28u, byte_rate);
    put_le16(wav_out + 32u, block_align);
    put_le16(wav_out + 34u, 16u);
    wav_out[36] = 'd'; wav_out[37] = 'a'; wav_out[38] = 't'; wav_out[39] = 'a';
    put_le32(wav_out + 40u, data_bytes);
  }
  if (wav_len_out) *wav_len_out = pcm_off;
  return CAPY_AAC_OK;
}

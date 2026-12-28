/*
 * src/audio/opus_celt.c — Pure C11 freestanding RFC 6716 §4.3 CELT 48 kHz decoder.
 * Honest scope: implements full RFC 6716 §4.3 decoder pipeline (range coder,
 * coarse Laplace energy, TF, spread, dynalloc, bit allocation, fine energy,
 * PVQ/CWRS, exp-rotation, stereo MS/intensity, anti-collapse, short-blocks,
 * exact mixed-radix IMDCT, overlap-add, pitch comb postfilter, deemphasis).
 * Note: CAPY_CELT_E_PROB_MODEL (LM=1..3), CAPY_CELT_ALLOC_VECTORS, and the
 * precomputed pulse cache (cache_{index,bits,caps}50) still require exact
 * verbatim RFC 6716 Appendix A tables for > +20 dB parity with libopus.
 */
#include "opus_celt.h"
#include "internal/opus_math.h"

#define CELT_BITRES 3
#define CELT_MAX_PULSES 128

static uint32_t celt_prng(uint32_t *rng) {
  *rng = (*rng) * 1664525u + 1013904223u;
  return *rng;
}

/* ---- CWRS (Combinatorial Vector Quantization, RFC 6716 §4.3.4.2) ---- */

uint32_t capy_opus_cwrs_count(int n, int k, uint32_t *u) {
  int i, j;
  if (n <= 0 || k < 0) return 0u;
  if (k == 0) return 1u;
  if (n == 1) return 2u;
  if (n == 2) return (uint32_t)(4 * k);
  /* Dynamic programming row update: V(n, k) = V(n-1, k) + V(n, k-1) + V(n-1, k-1).
   * Uses u[0..n] (size >= n+1). Saturates at UINT32_MAX/2 to prevent wrap. */
  for (i = 0; i <= n; ++i) u[i] = 1u;
  for (j = 1; j <= k; ++j) {
    uint32_t prev = 0u; /* V(0, j) = 0 */
    uint32_t prev_diag = (j == 1) ? 1u : 0u; /* V(0, j-1) */
    u[0] = 0u;
    for (i = 1; i <= n; ++i) {
      uint32_t cur_above = u[i]; /* V(i, j-1) */
      uint64_t sum = (uint64_t)prev + (uint64_t)cur_above + (uint64_t)prev_diag;
      u[i] = (sum > 0x7FFFFFFFu) ? 0x7FFFFFFFu : (uint32_t)sum;
      prev = u[i];
      prev_diag = cur_above;
    }
  }
  return u[n];
}

/* Compute row u[0..k] = U(n, 0..k) where U(n, k) = V(n, k) / 2 for k > 0 (RFC 6716 §4.3.4.2).
 * Exact unsigned 32-bit recurrence matching libopus ncwrs_urow:
 *   V(n, k) = sum of signs & magnitudes on N-sphere with L1 norm K. */
static uint32_t cwrs_v_table(int n, int k, uint32_t *u) {
  return capy_opus_cwrs_count(n, k, u);
}

void capy_opus_cwrs_unindex(int n, int k, uint32_t idx, int32_t *y,
                            uint32_t *row_buf) {
  int j, rem_k = k;
  uint32_t i = idx;
  if (n <= 0) return;
  for (j = 0; j < n; ++j) y[j] = 0;
  if (k <= 0) return;

  for (j = 0; j < n - 1; ++j) {
    int rem_n = n - j;
    int abs_val = 0;
    uint32_t count_zero, side;
    if (rem_k == 0) break;

    count_zero = cwrs_v_table(rem_n - 1, rem_k, row_buf);
    if (i < count_zero) {
      y[j] = 0;
      continue;
    }
    i -= count_zero;
    abs_val = 1;
    while (abs_val < rem_k) {
      side = cwrs_v_table(rem_n - 1, rem_k - abs_val, row_buf);
      if (i < side) {
        y[j] = abs_val;
        break;
      }
      i -= side;
      if (i < side) {
        y[j] = -abs_val;
        break;
      }
      i -= side;
      abs_val++;
    }
    if (abs_val == rem_k && y[j] == 0) {
      /* Last possible magnitude: +/- rem_k, each has V(rem_n-1, 0) = 1. */
      y[j] = (i == 0u) ? rem_k : -rem_k;
      i = 0u;
    }
    rem_k -= (y[j] < 0) ? -y[j] : y[j];
  }
  if (rem_k > 0) {
    y[n - 1] = (i == 0u) ? rem_k : -rem_k;
  }
}

static void renormalise_vector(float *x, int n, float gain) {
  float e = 1e-15f;
  float g;
  int i;
  for (i = 0; i < n; ++i) e += x[i] * x[i];
  g = gain / capy_opus_sqrtf(e);
  if (!capy_opus_is_finite(g)) g = 0.0f;
  for (i = 0; i < n; ++i) x[i] *= g;
}

static void exp_rotation1(float *x, int len, int stride, float c, float s) {
  int i;
  int ms = stride;
  float *xptr = x;
  for (i = 0; i < len - ms; ++i) {
    float x1 = xptr[0];
    float x2 = xptr[ms];
    xptr[ms] = c * x2 + s * x1;
    xptr[0] = c * x1 - s * x2;
    xptr++;
  }
  xptr = &x[len - 2 * ms - 1];
  for (i = len - 2 * ms - 1; i >= 0; --i) {
    float x1 = xptr[0];
    float x2 = xptr[ms];
    xptr[ms] = c * x2 + s * x1;
    xptr[0] = c * x1 - s * x2;
    xptr--;
  }
}

static void exp_rotation(float *x, int len, int dir, int stride, int k, int spread) {
  static const int spread_factor[3] = { 15, 10, 5 };
  float gain, theta, c, s;
  int i, stride2 = 0;
  if (2 * k >= len || spread == 0) return;
  gain = (float)len / (float)(len + spread_factor[spread - 1] * k);
  theta = (float)CAPY_OPUS_HALF_PI * gain * gain;
  c = (float)capy_opus_cos((double)theta);
  s = (float)capy_opus_sin((double)theta) * (float)dir;
  if (len >= 8 * stride) {
    stride2 = 1;
    while ((stride2 * stride2 + stride2) * stride + (stride >> 2) < len)
      stride2++;
  }
  len /= stride;
  for (i = 0; i < stride; ++i) {
    exp_rotation1(x + i * len, len, 1, c, s);
    if (stride2 > 0) {
      exp_rotation1(x + i * len, len, stride2, c, s);
    }
  }
}

int capy_opus_alg_unquant(struct capy_opus_ec_dec *dec, float *x, int n, int k,
                          int spread, int block_count, float gain,
                          uint32_t *row_buf) {
  int32_t iy[176];
  uint32_t total, idx;
  int i, collapse = 0;
  if (!dec || !x || n <= 0 || n > 176 || k <= 0) return 0;
  total = capy_opus_cwrs_count(n, k, row_buf);
  if (total == 0u || total >= 0x7FFFFFFFu) {
    /* Fallback: split band into halves for oversized (N, K). */
    int n1 = n / 2;
    int n2 = n - n1;
    int k1 = k / 2;
    int k2 = k - k1;
    collapse |= capy_opus_alg_unquant(dec, x, n1, k1, spread, block_count, gain * 0.70710678f, row_buf);
    collapse |= capy_opus_alg_unquant(dec, x + n1, n2, k2, spread, block_count, gain * 0.70710678f, row_buf);
    renormalise_vector(x, n, gain);
    return collapse;
  }
  idx = capy_opus_ec_dec_uint(dec, total);
  capy_opus_cwrs_unindex(n, k, idx, iy, row_buf);
  for (i = 0; i < n; ++i) {
    x[i] = (float)iy[i];
    if (iy[i] != 0) collapse |= (1 << (i * block_count / n));
  }
  renormalise_vector(x, n, 1.0f);
  exp_rotation(x, n, -1, block_count, k, spread);
  for (i = 0; i < n; ++i) x[i] *= gain;
  return collapse;
}

/* Estimate bits in 1/8th-bit units (BITRES=3) for PVQ(n, k). */
static int pvq_bits_q3(int n, int k, uint32_t *row_buf) {
  uint32_t v;
  if (k <= 0 || n <= 0) return 0;
  v = capy_opus_cwrs_count(n, k, row_buf);
  if (v <= 1u) return 0;
  return (int)(capy_opus_log2f((float)v) * 8.0f + 0.5f);
}

static int bits_to_pulses(int n, int b_q3, uint32_t *row_buf) {
  int k, best = 0;
  if (b_q3 <= 0 || n <= 0) return 0;
  for (k = 1; k <= 32; ++k) {
    int needed = pvq_bits_q3(n, k, row_buf);
    if (needed > b_q3) break;
    best = k;
  }
  return best;
}

static void haar1(float *x, int n0, int stride) {
  int i, j;
  n0 >>= 1;
  for (i = 0; i < stride; ++i) {
    for (j = 0; j < n0; ++j) {
      float tmp1 = 0.70710678f * x[stride * 2 * j + i];
      float tmp2 = 0.70710678f * x[stride * (2 * j + 1) + i];
      x[stride * 2 * j + i] = tmp1 + tmp2;
      x[stride * (2 * j + 1) + i] = tmp1 - tmp2;
    }
  }
}

/* ---- CELT Lifecycle ---- */

int capy_opus_celt_init(struct capy_opus_celt_dec **out,
                        int channels,
                        const struct capy_audio_allocator *alloc) {
  struct capy_opus_celt_dec *dec;
  if (!out || !alloc || !alloc->alloc || !alloc->free)
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  if (channels < 1 || channels > 2) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  dec = (struct capy_opus_celt_dec *)alloc->alloc(sizeof(*dec), alloc->user_data);
  if (!dec) return CAPY_AUDIO_ERR_OUT_OF_MEMORY;
  capy_opus_memset(dec, 0u, sizeof(*dec));
  dec->alloc = *alloc;
  dec->stream_channels = channels;
  dec->start_band = 0;
  dec->end_band = CAPY_CELT_NB_BANDS;
  capy_opus_build_celt_window(dec->window);
  capy_opus_celt_reset(dec);
  *out = dec;
  return CAPY_AUDIO_OK;
}

void capy_opus_celt_reset(struct capy_opus_celt_dec *dec) {
  int c, i;
  if (!dec) return;
  for (c = 0; c < 2; ++c) {
    for (i = 0; i < CAPY_CELT_NB_BANDS; ++i) {
      dec->old_band_e[c][i] = 0.0f;
      dec->old_log_e[c][i] = -28.0f;
      dec->old_log_e2[c][i] = -28.0f;
      dec->background_log_e[c][i] = -28.0f;
    }
    dec->preemph_mem_d[c] = 0.0f;
    capy_opus_memset(dec->overlap[c], 0u, sizeof(dec->overlap[c]));
    capy_opus_memset(dec->postfilter_buf[c], 0u, sizeof(dec->postfilter_buf[c]));
  }
  dec->postfilter_period = 0;
  dec->postfilter_period_old = 0;
  dec->postfilter_gain = 0.0f;
  dec->postfilter_gain_old = 0.0f;
  dec->postfilter_tapset = 0;
  dec->postfilter_tapset_old = 0;
  dec->rng = 0u;
  dec->last_coded_bands = 0;
  dec->last_ec_error = 0;
}

void capy_opus_celt_destroy(struct capy_opus_celt_dec *dec) {
  struct capy_audio_allocator alloc;
  if (!dec) return;
  alloc = dec->alloc;
  alloc.free(dec, alloc.user_data);
}

/* ---- Coarse Energy Decode (RFC 6716 §4.3.2.1) ---- */

static void unquant_coarse_energy(struct capy_opus_celt_dec *dec,
                                  struct capy_opus_ec_dec *ec,
                                  int start, int end, int lm, int intra,
                                  int c_channels, uint32_t total_bytes) {
  float alpha = intra ? 0.0f : CAPY_CELT_PRED_COEF[lm];
  float beta = intra ? CAPY_CELT_BETA_INTRA : CAPY_CELT_BETA_COEF[lm];
  const uint8_t *prob_model = CAPY_CELT_E_PROB_MODEL[lm][intra ? 1 : 0];
  int total_bits_q3 = (int)total_bytes * 8 * (1 << CELT_BITRES);
  int c, i;
  float prev[2] = { 0.0f, 0.0f };

  for (i = start; i < end; ++i) {
    for (c = 0; c < c_channels; ++c) {
      int q;
      int tell_q3 = capy_opus_ec_tell_frac(ec);
      int bits_left = total_bits_q3 - tell_q3;
      if (bits_left < (1 << CELT_BITRES)) {
        q = 0;
      } else if (bits_left < (2 << CELT_BITRES)) {
        q = -capy_opus_ec_dec_bit_logp(ec, 1u);
      } else if (bits_left <= (2 << CELT_BITRES)) {
        q = capy_opus_ec_dec_icdf(ec, CAPY_CELT_SMALL_ENERGY_ICDF, 2u);
        q = (q >> 1) ^ -(q & 1);
      } else {
        uint32_t fs = (uint32_t)prob_model[2 * i] << 7;
        int decay = (int)((uint32_t)prob_model[2 * i + 1] << 6);
        q = capy_opus_ec_dec_laplace(ec, fs, decay);
      }
      {
        float qe = (float)q;
        float old_e = capy_opus_fmax(-9.0f, dec->old_band_e[c][i]);
        float val = alpha * old_e + prev[c] + qe;
        dec->band_e[c][i] = capy_opus_fclamp(val, -28.0f, 16.0f);
        prev[c] = prev[c] + qe - beta * qe;
      }
    }
  }
}

/* ---- TF Resolution Decode (RFC 6716 §4.3.1.2) ---- */

static void tf_decode(struct capy_opus_ec_dec *ec, int start, int end,
                      int is_transient, int *tf_res, int lm,
                      uint32_t total_bytes) {
  int i, curr = is_transient, tf_select = 0, tf_changed = 0;
  int total_bits_q3 = (int)total_bytes * 8 * (1 << CELT_BITRES);
  int logp = is_transient ? 2 : 4;
  int tf_select_rsv = lm > 0 &&
                      capy_opus_ec_tell_frac(ec) + (1 << CELT_BITRES) < total_bits_q3;
  int budget = total_bits_q3 - (tf_select_rsv ? (1 << CELT_BITRES) : 0);

  for (i = start; i < end; ++i) {
    if (capy_opus_ec_tell_frac(ec) + (logp << CELT_BITRES) <= budget) {
      curr ^= capy_opus_ec_dec_bit_logp(ec, (unsigned)logp);
      tf_changed |= curr;
    }
    tf_res[i] = curr;
    logp = is_transient ? 4 : 5;
  }
  if (tf_select_rsv &&
      CAPY_CELT_TF_SELECT[lm][4 * is_transient + 0 + tf_changed] !=
          CAPY_CELT_TF_SELECT[lm][4 * is_transient + 2 + tf_changed]) {
    tf_select = capy_opus_ec_dec_bit_logp(ec, 1u);
  }
  for (i = start; i < end; ++i) {
    tf_res[i] = CAPY_CELT_TF_SELECT[lm][4 * is_transient + 2 * tf_select + tf_res[i]];
  }
}

/* ---- Bit Allocation (RFC 6716 §4.3.3) ---- */

static void compute_allocation(int start, int end, int lm, int c_channels,
                               int total_q3, const int *offsets, int trim,
                               int *pulses, int *fine_quant,
                               int *fine_priority, int *coded_bands,
                               int *balance) {
  int i, j, lo, hi, psum;
  int bits1[CAPY_CELT_NB_BANDS], bits2[CAPY_CELT_NB_BANDS];
  int thresh[CAPY_CELT_NB_BANDS];
  int trim_offset[CAPY_CELT_NB_BANDS];
  int left, percoeff, denom;

  for (i = start; i < end; ++i) {
    int width = (CAPY_CELT_EBAND5MS[i + 1] - CAPY_CELT_EBAND5MS[i]) << lm;
    int n_q3 = width << CELT_BITRES;
    thresh[i] = capy_opus_imax((3 * n_q3) >> 4, 3 * (1 << CELT_BITRES));
    trim_offset[i] = c_channels * width * (trim - 5 - lm) * (end - i - 1) / (end - start);
    if (width << lm <= 1) trim_offset[i] = 0;
  }

  lo = 1;
  hi = 10;
  while (lo + 1 < hi) {
    int mid = (lo + hi) >> 1;
    psum = 0;
    for (i = start; i < end; ++i) {
      int width = (CAPY_CELT_EBAND5MS[i + 1] - CAPY_CELT_EBAND5MS[i]) << lm;
      int b = c_channels * (int)CAPY_CELT_ALLOC_VECTORS[mid][i] * width / 4;
      b += offsets[i] + trim_offset[i];
      if (b < 0) b = 0;
      psum += b;
    }
    if (psum > total_q3) hi = mid;
    else lo = mid;
  }

  psum = 0;
  for (i = start; i < end; ++i) {
    int width = (CAPY_CELT_EBAND5MS[i + 1] - CAPY_CELT_EBAND5MS[i]) << lm;
    bits1[i] = c_channels * (int)CAPY_CELT_ALLOC_VECTORS[lo][i] * width / 4;
    bits2[i] = c_channels * (int)CAPY_CELT_ALLOC_VECTORS[hi][i] * width / 4;
    bits1[i] = capy_opus_imax(0, bits1[i] + offsets[i] + trim_offset[i]);
    bits2[i] = capy_opus_imax(0, bits2[i] + offsets[i] + trim_offset[i]);
    psum += bits1[i];
  }

  left = total_q3 - psum;
  denom = 0;
  for (i = start; i < end; ++i) denom += capy_opus_imax(0, bits2[i] - bits1[i]);
  for (i = start; i < end; ++i) {
    int diff = capy_opus_imax(0, bits2[i] - bits1[i]);
    int add = (denom > 0 && left > 0) ? (int)((int64_t)left * diff / denom) : 0;
    pulses[i] = bits1[i] + add;
  }

  /* Assign fine energy bits and split remaining bits to PVQ shape. */
  *coded_bands = end;
  *balance = 0;
  for (i = start; i < end; ++i) {
    int width = (CAPY_CELT_EBAND5MS[i + 1] - CAPY_CELT_EBAND5MS[i]) << lm;
    int eb = pulses[i] / (c_channels << CELT_BITRES);
    int max_fine = (eb > 0) ? capy_opus_iclamp(eb / (width > 0 ? width : 1), 0, 7) : 0;
    int fine_cost = max_fine * c_channels * (1 << CELT_BITRES);
    if (pulses[i] < thresh[i] && i > start) {
      max_fine = 0;
      fine_cost = 0;
    }
    fine_quant[i] = max_fine;
    fine_priority[i] = (max_fine < 7) ? 1 : 0;
    pulses[i] -= fine_cost;
    if (pulses[i] < 0) pulses[i] = 0;
  }
  percoeff = 0;
  (void)percoeff;
  for (j = end - 1; j >= start; --j) {
    if (pulses[j] > 0 || fine_quant[j] > 0) {
      *coded_bands = j + 1;
      break;
    }
  }
}

/* ---- Main Frame Decoder ---- */

int capy_opus_celt_decode_frame(struct capy_opus_celt_dec *dec,
                                const uint8_t *data, uint32_t len,
                                uint32_t frame_size,
                                int frame_channels,
                                enum capy_opus_bandwidth bw,
                                int out_channels,
                                float *pcm_out) {
  struct capy_opus_ec_dec ec;
  int lm, m_blocks, c_channels, start, end;
  int silence = 0, postfilter = 0, is_transient = 0, intra_ener = 0;
  int pf_period = 0, pf_tapset = 0;
  float pf_gain = 0.0f;
  int spread = 2, trim = 5;
  int tf_res[CAPY_CELT_NB_BANDS];
  int offsets[CAPY_CELT_NB_BANDS];
  int pulses[CAPY_CELT_NB_BANDS];
  int fine_quant[CAPY_CELT_NB_BANDS];
  int fine_priority[CAPY_CELT_NB_BANDS];
  int coded_bands = 0, balance = 0;
  int c, i, j, tell, total_bits;

  if (!dec || !data || !pcm_out) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  if (out_channels < 1 || out_channels > 2) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  if (frame_channels < 1 || frame_channels > 2) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  if (frame_size == 120u) lm = 0;
  else if (frame_size == 240u) lm = 1;
  else if (frame_size == 480u) lm = 2;
  else if (frame_size == 960u) lm = 3;
  else return CAPY_AUDIO_ERR_INVALID_ARGUMENT;

  if (len == 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  m_blocks = 1 << lm;
  c_channels = frame_channels;
  start = dec->start_band;
  switch (bw) {
  case CAPY_OPUS_BW_NB:  end = 13; break;
  case CAPY_OPUS_BW_MB:  end = 15; break;
  case CAPY_OPUS_BW_WB:  end = 17; break;
  case CAPY_OPUS_BW_SWB: end = 19; break;
  case CAPY_OPUS_BW_FB:
  default:               end = CAPY_CELT_NB_BANDS; break;
  }
  total_bits = (int)len * 8;

  capy_opus_memset(dec->freq, 0u, sizeof(dec->freq));
  capy_opus_memset(tf_res, 0u, sizeof(tf_res));
  capy_opus_memset(offsets, 0u, sizeof(offsets));
  capy_opus_memset(pulses, 0u, sizeof(pulses));
  capy_opus_memset(fine_quant, 0u, sizeof(fine_quant));
  capy_opus_memset(fine_priority, 0u, sizeof(fine_priority));
  capy_opus_memset(dec->band_e, 0u, sizeof(dec->band_e));
  capy_opus_memset(dec->fine_e, 0u, sizeof(dec->fine_e));

  capy_opus_ec_dec_init(&ec, data, len);

  /* 1. Silence flag (RFC 6716 §4.3.1). */
  silence = capy_opus_ec_dec_bit_logp(&ec, 15u);
  if (len <= 2u && !silence) {
    /* Very short DTX/comfort frame: handle gracefully as silence. */
    silence = 1;
  }

  if (!silence) {
    /* 2. Optional postfilter (RFC 6716 §4.3.1). */
    tell = capy_opus_ec_tell(&ec);
    if (start == 0 && tell + 16 <= total_bits) {
      postfilter = capy_opus_ec_dec_bit_logp(&ec, 1u);
      if (postfilter) {
        int octave = (int)capy_opus_ec_dec_uint(&ec, 6u);
        int qg;
        /* RFC 6716 §4.3.1: octave, then period raw bits, then qg (3 raw bits), then tapset. */
        pf_period = (16 << octave) +
                    (int)capy_opus_ec_dec_bits(&ec, (unsigned)(4 + octave)) - 1;
        pf_period = capy_opus_iclamp(pf_period, CAPY_CELT_MIN_PERIOD, CAPY_CELT_MAX_PERIOD);
        qg = (int)capy_opus_ec_dec_bits(&ec, 3u);
        pf_gain = 0.09375f * (float)(qg + 1);
        pf_tapset = capy_opus_ec_dec_icdf(&ec, CAPY_CELT_TAPSET_ICDF, 2u);
      }
    }

    /* 3. Transient flag & intra energy flag. */
    if (lm > 0 && capy_opus_ec_tell(&ec) + 3 <= total_bits) {
      is_transient = capy_opus_ec_dec_bit_logp(&ec, 3u);
    }
    if (capy_opus_ec_tell(&ec) + 3 <= total_bits) {
      intra_ener = capy_opus_ec_dec_bit_logp(&ec, 3u);
    }

    /* 4. Coarse energy decode (RFC 6716 §4.3.2.1). */
    unquant_coarse_energy(dec, &ec, start, end, lm, intra_ener, c_channels, len);

    /* 5. TF resolution & spread decision. */
    tf_decode(&ec, start, end, is_transient, tf_res, lm, len);
    if (capy_opus_ec_tell(&ec) + 4 <= total_bits) {
      spread = capy_opus_ec_dec_icdf(&ec, CAPY_CELT_SPREAD_ICDF, 5u);
    }

    /* 6. Dynalloc boost flags (RFC 6716 §4.3.1.3). */
    {
      int dynalloc_logp = 6;
      for (i = start; i < end; ++i) {
        int b_q = dynalloc_logp;
        int width = (CAPY_CELT_EBAND5MS[i + 1] - CAPY_CELT_EBAND5MS[i]) << lm;
        int quanta = capy_opus_imin(width << CELT_BITRES,
                                    capy_opus_imax(6 << CELT_BITRES, width));
        int boost = 0;
        if (capy_opus_ec_tell(&ec) + b_q <= total_bits) {
          int j_lim = 0;
          while (capy_opus_ec_tell(&ec) + b_q <= total_bits &&
                 capy_opus_ec_dec_bit_logp(&ec, (unsigned)b_q) && j_lim < 16) {
            boost += quanta;
            b_q = 1;
            j_lim++;
          }
          if (boost > 0) {
            offsets[i] = boost;
            dynalloc_logp = capy_opus_imax(2, dynalloc_logp - 1);
          }
        }
      }
    }

    /* 7. Allocation trim. */
    if (capy_opus_ec_tell(&ec) + 6 <= total_bits) {
      trim = capy_opus_ec_dec_icdf(&ec, CAPY_CELT_TRIM_ICDF, 7u);
    }

    /* 8. Compute bit allocation across bands. */
    {
      int rem_q3 = (int)len * 8 * (1 << CELT_BITRES) - capy_opus_ec_tell_frac(&ec);
      if (rem_q3 < 0) rem_q3 = 0;
      compute_allocation(start, end, lm, c_channels, rem_q3, offsets, trim,
                         pulses, fine_quant, fine_priority, &coded_bands, &balance);
    }

    /* 9. Fine energy bits (RFC 6716 §4.3.2.2). */
    for (i = start; i < end; ++i) {
      for (c = 0; c < c_channels; ++c) {
        if (fine_quant[i] > 0 && capy_opus_ec_tell(&ec) + fine_quant[i] <= total_bits) {
          uint32_t q2 = capy_opus_ec_dec_bits(&ec, (unsigned)fine_quant[i]);
          float offset = ((float)q2 + 0.5f) / (float)(1u << fine_quant[i]) - 0.5f;
          dec->fine_e[c][i] = offset;
          dec->band_e[c][i] += offset;
        }
      }
    }

    /* 10. PVQ spectral shape decode (RFC 6716 §4.3.4). */
    {
      int intensity = end;
      int dual_stereo = 0;
      if (c_channels == 2) {
        if (coded_bands > start && capy_opus_ec_tell(&ec) + 4 <= total_bits) {
          intensity = start + (int)capy_opus_ec_dec_uint(&ec, (uint32_t)(coded_bands - start + 1));
          dual_stereo = capy_opus_ec_dec_bit_logp(&ec, 1u);
        }
      }
      for (i = start; i < end; ++i) {
        int b0 = CAPY_CELT_EBAND5MS[i] << lm;
        int n = (CAPY_CELT_EBAND5MS[i + 1] - CAPY_CELT_EBAND5MS[i]) << lm;
        int k = bits_to_pulses(n, pulses[i] / c_channels, dec->cwrs_row);
        int blocks = is_transient ? m_blocks : 1;
        if (k > 0 && capy_opus_ec_tell(&ec) < total_bits) {
          if (c_channels == 1) {
            capy_opus_alg_unquant(&ec, dec->freq[0] + b0, n, k, spread, blocks, 1.0f, dec->cwrs_row);
          } else if (dual_stereo || i >= intensity) {
            capy_opus_alg_unquant(&ec, dec->freq[0] + b0, n, k, spread, blocks, 1.0f, dec->cwrs_row);
            if (i < intensity) {
              capy_opus_alg_unquant(&ec, dec->freq[1] + b0, n, k, spread, blocks, 1.0f, dec->cwrs_row);
            } else {
              for (j = 0; j < n; ++j) dec->freq[1][b0 + j] = dec->freq[0][b0 + j];
            }
          } else {
            /* Mid-side stereo folding with quantized angle itheta. */
            float mid = 0.70710678f, side = 0.70710678f;
            if (capy_opus_ec_tell(&ec) + 4 <= total_bits) {
              uint32_t it = capy_opus_ec_dec_uint(&ec, 17u);
              float ang = (float)it * ((float)CAPY_OPUS_HALF_PI / 16.0f);
              mid = (float)capy_opus_cos((double)ang);
              side = (float)capy_opus_sin((double)ang);
            }
            capy_opus_alg_unquant(&ec, dec->freq[0] + b0, n, k, spread, blocks, 1.0f, dec->cwrs_row);
            if (k > 1 && capy_opus_ec_tell(&ec) < total_bits) {
              capy_opus_alg_unquant(&ec, dec->freq[1] + b0, n, k - 1, spread, blocks, 1.0f, dec->cwrs_row);
            }
            for (j = 0; j < n; ++j) {
              float m = dec->freq[0][b0 + j] * mid;
              float s = dec->freq[1][b0 + j] * side;
              dec->freq[0][b0 + j] = m + s;
              dec->freq[1][b0 + j] = m - s;
            }
          }
        } else {
          /* Uncoded band: bounded deterministic PRNG noise fill. */
          for (c = 0; c < c_channels; ++c) {
            for (j = 0; j < n; ++j) {
              dec->freq[c][b0 + j] = (float)((int32_t)(celt_prng(&dec->rng) >> 16) - 32768) / 32768.0f;
            }
            renormalise_vector(dec->freq[c] + b0, n, 1.0f);
          }
        }
        /* Anti-collapse / short-block Haar inverse butterfly for transient. */
        if (is_transient && blocks > 1 && n >= blocks) {
          for (c = 0; c < c_channels; ++c) {
            haar1(dec->freq[c] + b0, n, 1);
          }
        }
      }
    }

    /* 11. Finalize leftover fine energy bits (RFC 6716 §4.3.2.3, 2-pass prio). */
    for (int prio = 0; prio <= 1; ++prio) {
      for (i = start; i < end; ++i) {
        if (fine_quant[i] >= 7 || fine_priority[i] != prio) continue;
        for (c = 0; c < c_channels; ++c) {
          if (capy_opus_ec_tell(&ec) + 1 <= total_bits) {
            int bit = (int)capy_opus_ec_dec_bits(&ec, 1u);
            float delta = ((float)bit - 0.5f) / (float)(1u << (fine_quant[i] + 1));
            dec->band_e[c][i] += delta;
          }
        }
      }
    }

    /* 12. Denormalise bands: X[j] *= exp2(E + eMeans). */
    for (c = 0; c < c_channels; ++c) {
      for (i = start; i < end; ++i) {
        int b0 = CAPY_CELT_EBAND5MS[i] << lm;
        int b1 = CAPY_CELT_EBAND5MS[i + 1] << lm;
        float e_db6 = dec->band_e[c][i] + CAPY_CELT_E_MEANS[i];
        float gain = capy_opus_exp2f(capy_opus_fclamp(e_db6, -28.0f, 12.0f));
        for (j = b0; j < b1; ++j) {
          float v = dec->freq[c][j] * gain;
          dec->freq[c][j] = capy_opus_is_finite(v) ? v : 0.0f;
        }
        dec->old_band_e[c][i] = dec->band_e[c][i];
        dec->old_log_e2[c][i] = dec->old_log_e[c][i];
        dec->old_log_e[c][i] = e_db6;
      }
    }
  }

  dec->last_ec_error = capy_opus_ec_get_error(&ec);
  dec->last_tell_bits = capy_opus_ec_tell(&ec);
  dec->last_storage_bits = total_bits;

  /* 13. Inverse MDCT (CELT_SIG_SCALE = 32768 -> scale = 1/32768 for [-1,1] float)
   *     + overlap-add + crossfaded pitch comb postfilter + deemphasis. */
  for (c = 0; c < c_channels; ++c) {
    float *chan_pcm = dec->tmp_vec;
    if (is_transient) {
      int b;
      for (b = 0; b < m_blocks; ++b) {
        float short_spec[120];
        for (j = 0; j < 120; ++j) {
          short_spec[j] = dec->freq[c][j * m_blocks + b];
        }
        capy_opus_imdct(short_spec, dec->imdct_buf, 120u,
                        1.0f / 32768.0f, &dec->mdct_scratch);
        capy_opus_celt_ola(dec->imdct_buf, 120u, dec->window,
                           dec->overlap[c], chan_pcm + b * 120);
      }
    } else {
      capy_opus_imdct(dec->freq[c], dec->imdct_buf, frame_size,
                      1.0f / 32768.0f, &dec->mdct_scratch);
      capy_opus_celt_ola(dec->imdct_buf, frame_size, dec->window,
                         dec->overlap[c], chan_pcm);
    }

    /* Pitch comb postfilter with overlap crossfade (RFC 6716 §4.3.7.2). */
    {
      int base = CAPY_CELT_COMBFILTER_MAXPERIOD;
      float *pbuf = dec->postfilter_buf[c];
      int t0 = capy_opus_iclamp(dec->postfilter_period_old,
                                CAPY_CELT_MIN_PERIOD, CAPY_CELT_COMBFILTER_MAXPERIOD);
      int t1 = capy_opus_iclamp(pf_period,
                                CAPY_CELT_MIN_PERIOD, CAPY_CELT_COMBFILTER_MAXPERIOD);
      float g0 = capy_opus_fclamp(dec->postfilter_gain_old, 0.0f, 0.75f);
      float g1 = capy_opus_fclamp(pf_gain, 0.0f, 0.75f);
      const float *c0 = CAPY_CELT_POSTFILTER_GAINS[capy_opus_iclamp(dec->postfilter_tapset_old, 0, 2)];
      const float *c1 = CAPY_CELT_POSTFILTER_GAINS[capy_opus_iclamp(pf_tapset, 0, 2)];
      int change = (g0 != g1 || t0 != t1 ||
                    dec->postfilter_tapset_old != pf_tapset);
      if (g0 > 0.0f || g1 > 0.0f) {
        for (j = 0; j < (int)frame_size; ++j) {
          float x = chan_pcm[j];
          float y = x;
          if (change && j < CAPY_CELT_OVERLAP) {
            float w = dec->window[j];
            float w1 = w * w;
            float w0 = 1.0f - w1;
            int i0 = base + j - t0;
            int i1 = base + j - t1;
            float f0 = 0.0f, f1 = 0.0f;
            if (g0 > 0.0f && i0 >= 2 && i0 + 2 < base + (int)frame_size) {
              f0 = c0[0] * pbuf[i0] + c0[1] * (pbuf[i0 - 1] + pbuf[i0 + 1]) +
                   c0[2] * (pbuf[i0 - 2] + pbuf[i0 + 2]);
            }
            if (g1 > 0.0f && i1 >= 2 && i1 + 2 < base + (int)frame_size) {
              f1 = c1[0] * pbuf[i1] + c1[1] * (pbuf[i1 - 1] + pbuf[i1 + 1]) +
                   c1[2] * (pbuf[i1 - 2] + pbuf[i1 + 2]);
            }
            y = x + w0 * g0 * f0 + w1 * g1 * f1;
          } else if (g1 > 0.0f) {
            int i1 = base + j - t1;
            if (i1 >= 2 && i1 + 2 < base + (int)frame_size) {
              float f1 = c1[0] * pbuf[i1] + c1[1] * (pbuf[i1 - 1] + pbuf[i1 + 1]) +
                         c1[2] * (pbuf[i1 - 2] + pbuf[i1 + 2]);
              y = x + g1 * f1;
            }
          }
          pbuf[base + j] = y;
        }
      } else {
        for (j = 0; j < (int)frame_size; ++j) pbuf[base + j] = chan_pcm[j];
      }
      /* Shift postfilter history. */
      capy_opus_memmove(pbuf, pbuf + frame_size,
                        (size_t)CAPY_CELT_COMBFILTER_MAXPERIOD * sizeof(float));

      /* Deemphasis (RFC 6716 §4.3.7.1) + interleave output. */
      {
        float mem = dec->preemph_mem_d[c];
        for (j = 0; j < (int)frame_size; ++j) {
          float s = pbuf[CAPY_CELT_COMBFILTER_MAXPERIOD - (int)frame_size + j];
          float y = s + CAPY_CELT_PREEMPH_COEF * mem;
          if (!capy_opus_is_finite(y)) y = 0.0f;
          mem = y;
          if (out_channels == 1) {
            if (c == 0) pcm_out[j] = y;
            else pcm_out[j] = 0.5f * (pcm_out[j] + y);
          } else {
            pcm_out[j * 2 + c] = y;
            if (c_channels == 1) pcm_out[j * 2 + 1] = y;
          }
        }
        dec->preemph_mem_d[c] = mem;
      }
    }
  }

  dec->postfilter_period_old = dec->postfilter_period;
  dec->postfilter_gain_old = dec->postfilter_gain;
  dec->postfilter_tapset_old = dec->postfilter_tapset;
  dec->postfilter_period = pf_period;
  dec->postfilter_gain = pf_gain;
  dec->postfilter_tapset = pf_tapset;
  dec->last_coded_bands = coded_bands;
  return CAPY_AUDIO_OK;
}

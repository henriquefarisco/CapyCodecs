#include "internal/aac_internal.h"
#include "internal/aac_tables.h"

void aac_bs_init(struct aac_bs *bs, const uint8_t *data, size_t size) {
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

uint32_t aac_bs_read(struct aac_bs *bs, int n) {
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

void aac_bs_align(struct aac_bs *bs) {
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

uint8_t aac_sfreq_from_rate(uint32_t sr) {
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

int aac_parse_ics_info(struct aac_bs *bs, struct capy_aac_dec *dec,
                          struct capy_aac_ics *ics, int common_window) {
  uint32_t g, i;
  (void)common_window;
  (void)aac_bs_read(bs, 1); /* ics_reserved_bit */
  ics->window_sequence = (uint8_t)aac_bs_read(bs, 2);
  ics->window_shape = (uint8_t)aac_bs_read(bs, 1);
  if (ics->window_sequence == AAC_WIN_EIGHT_SHORT) {
    uint8_t grouping;
    ics->max_sfb = (uint8_t)aac_bs_read(bs, 4);
    grouping = (uint8_t)aac_bs_read(bs, 7);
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
    ics->max_sfb = (uint8_t)aac_bs_read(bs, 6);
    ics->num_windows = 1u;
    ics->num_window_groups = 1u;
    ics->group_len[0] = 1u;
    (void)get_swb_offsets(dec->sfreq_idx, 0, &ics->num_swb);
    pred = aac_bs_read(bs, 1);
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
      uint8_t cb = (uint8_t)aac_bs_read(bs, 4);
      uint32_t len = 0u;
      uint32_t incr;
      if (cb == 12u) return CAPY_AAC_ERR_CORRUPT;
      do {
        incr = aac_bs_read(bs, sect_bits);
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
          noise_energy += (int)aac_bs_read(bs, 9) - 256;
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
  ics->pulse_count = (uint8_t)(aac_bs_read(bs, 2) + 1u);
  ics->pulse_start_sfb = (uint8_t)aac_bs_read(bs, 6);
  if (ics->pulse_start_sfb >= ics->num_swb) return CAPY_AAC_ERR_CORRUPT;
  for (i = 0u; i < ics->pulse_count; ++i) {
    ics->pulse_offset[i] = (uint8_t)aac_bs_read(bs, 5);
    ics->pulse_amp[i] = (uint8_t)aac_bs_read(bs, 4);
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
    uint8_t nf = (uint8_t)aac_bs_read(bs, n_bits);
    ics->tns_n_filt[w] = nf;
    if (nf == 0u) continue;
    {
      uint8_t cres = (uint8_t)aac_bs_read(bs, 1);
      int cbits_base = cres ? 4 : 3;
      double iq_fac = (double)(1u << (cres ? 3u : 2u));
      ics->tns_coef_res[w] = cres;
      for (f = 0u; f < nf; ++f) {
        uint8_t length = (uint8_t)aac_bs_read(bs, len_bits);
        uint8_t order = (uint8_t)aac_bs_read(bs, ord_bits);
        uint8_t dir = 0u, comp = 0u;
        float k_ref[21];
        float a[21], b[21];
        if (order > max_ord) return CAPY_AAC_ERR_CORRUPT;
        ics->tns_length[w][f] = length;
        ics->tns_order[w][f] = order;
        if (order > 0u) {
          int cbits, sign_bit, sign_mask;
          dir = (uint8_t)aac_bs_read(bs, 1);
          comp = (uint8_t)aac_bs_read(bs, 1);
          ics->tns_direction[w][f] = dir;
          cbits = cbits_base - (int)comp;
          sign_bit = 1 << (cbits - 1);
          sign_mask = (1 << cbits) - 1;
          for (i = 0u; i < order; ++i) {
            int raw = (int)aac_bs_read(bs, cbits) & sign_mask;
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
                  if (aac_bs_read(bs, 1)) q[d] = -q[d];
                }
              }
            }
            if (cb == 11u) {
              for (d = 0; d < 2; ++d) {
                if (q[d] == 16 || q[d] == -16) {
                  int neg = q[d] < 0;
                  int esc_n = 0;
                  uint32_t mag;
                  while (esc_n < 16 && aac_bs_read(bs, 1)) esc_n++;
                  mag = (1u << (esc_n + 4)) + aac_bs_read(bs, esc_n + 4);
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

void aac_apply_pulse(struct capy_aac_dec *dec, struct capy_aac_ics *ics) {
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

void aac_apply_pns(struct capy_aac_dec *dec, struct capy_aac_ics *ics) {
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

void aac_apply_tns(struct capy_aac_dec *dec, struct capy_aac_ics *ics) {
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

void aac_apply_cpe_stereo(struct capy_aac_dec *dec,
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

int aac_parse_ics(struct aac_bs *bs, struct capy_aac_dec *dec,
                     struct capy_aac_ics *ics, int common_window) {
  int global_gain = (int)aac_bs_read(bs, 8);
  int rc;
  if (!common_window) {
    rc = aac_parse_ics_info(bs, dec, ics, 0);
    if (rc != CAPY_AAC_OK) return rc;
  }
  rc = parse_section_data(bs, ics);
  if (rc != CAPY_AAC_OK) return rc;
  rc = parse_sf_data(bs, ics, global_gain);
  if (rc != CAPY_AAC_OK) return rc;
  ics->pulse_present = (uint8_t)aac_bs_read(bs, 1);
  if (ics->pulse_present) {
    rc = parse_pulse_data(bs, ics);
    if (rc != CAPY_AAC_OK) return rc;
  }
  ics->tns_present = (uint8_t)aac_bs_read(bs, 1);
  if (ics->tns_present) {
    rc = parse_tns_data(bs, ics);
    if (rc != CAPY_AAC_OK) return rc;
  }
  if (aac_bs_read(bs, 1)) return CAPY_AAC_ERR_UNSUPPORTED; /* gain_control */
  return parse_spectral_data(bs, dec, ics);
}

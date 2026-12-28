#include "aac_decode.h"
#include "internal/aac_internal.h"
#include "../video/internal/mp4_demux.h"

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

int capy_aac_codec_supported(void) { return 1; }

int capy_aac_init(struct capy_aac_dec *dec, uint32_t sample_rate,
                  uint8_t channels) {
  uint32_t i;
  if (!dec || sample_rate == 0u || channels == 0u || channels > CAPY_AAC_MAX_CH)
    return CAPY_AAC_ERR_INVALID_ARGUMENT;
  uint8_t sfreq = aac_sfreq_from_rate(sample_rate);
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
  aac_bs_init(&bs, frame, len);
  while (!done && !bs.err) {
    uint32_t elem = aac_bs_read(&bs, 3);
    if (bs.err) break;
    if (elem == AAC_ID_END) {
      done = 1;
      break;
    }
    if (elem == AAC_ID_SCE || elem == AAC_ID_LFE) {
      int rc;
      (void)aac_bs_read(&bs, 4); /* tag */
      aac_zero(&dec->ics[0], sizeof(dec->ics[0]));
      rc = aac_parse_ics(&bs, dec, &dec->ics[0], 0);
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
      (void)aac_bs_read(&bs, 4); /* tag */
      aac_zero(&dec->ics[0], sizeof(dec->ics[0]));
      aac_zero(&dec->ics[1], sizeof(dec->ics[1]));
      common_win = (int)aac_bs_read(&bs, 1);
      if (common_win) {
        rc = aac_parse_ics_info(&bs, dec, &dec->ics[0], 1);
        if (rc != CAPY_AAC_OK) return rc;
        ms_mask = (int)aac_bs_read(&bs, 2);
        if (ms_mask == 1) {
          for (g = 0u; g < dec->ics[0].num_window_groups; ++g) {
            for (sfb = 0u; sfb < dec->ics[0].max_sfb; ++sfb) {
              dec->ics[0].ms_used[g][sfb] = (uint8_t)aac_bs_read(&bs, 1);
            }
          }
        }
        dec->ics[1] = dec->ics[0];
      }
      rc = aac_parse_ics(&bs, dec, &dec->ics[0], common_win);
      if (rc != CAPY_AAC_OK) return rc;
      rc = aac_parse_ics(&bs, dec, &dec->ics[1], common_win);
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
      (void)aac_bs_read(&bs, 4);
      byte_align = (int)aac_bs_read(&bs, 1);
      cnt = aac_bs_read(&bs, 8);
      if (cnt == 255u) cnt += aac_bs_read(&bs, 8);
      if (byte_align) aac_bs_align(&bs);
      for (i = 0u; i < cnt && !bs.err; ++i) (void)aac_bs_read(&bs, 8);
    } else if (elem == AAC_ID_FIL) {
      uint32_t cnt = aac_bs_read(&bs, 4);
      uint32_t i;
      if (cnt == 15u) cnt += aac_bs_read(&bs, 8) - 1u;
      for (i = 0u; i < cnt && !bs.err; ++i) (void)aac_bs_read(&bs, 8);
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

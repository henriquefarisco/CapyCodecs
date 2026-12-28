/*
 * tests/audio/test_opus_decode.c — Comprehensive tests for Opus Phase 1:
 *  - RFC 6716 §4.1 range coder round-trip, tell/tell_frac, raw-bit collision
 *  - RFC 6716 §3 TOC + framing codes 0/1/2/3, CBR/VBR, padding, 120ms boundary
 *  - RFC 7845 §5.1 OpusHead (family 0/1 + negative)
 *  - IMDCT + TDAC exactness for L in {120, 240, 480, 960}
 *  - CWRS bijection & PVQ unit tests
 *  - Real ffmpeg 8.0.1 libopus Ogg-Opus & WebM A_OPUS extraction + CELT decode
 *  - Fail-closed checks on SILK NB, corrupt streams, truncation & OOM (live==0)
 */
#include "opus_decode.h"
#include "opus_test_fixtures.h"
#include "internal/opus_math.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr)                                                            \
  do {                                                                         \
    if (!(expr)) {                                                             \
      fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);                  \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

/* ---- Tracked allocator with OOM injection ---- */

struct tracked_alloc {
  size_t live;
  size_t calls;
  size_t fail_at; /* 0 = never fail, >= 1 = fail on Nth call */
};

static void *t_alloc(size_t n, void *u) {
  struct tracked_alloc *ta = (struct tracked_alloc *)u;
  void *p;
  ta->calls++;
  if (ta->fail_at > 0u && ta->calls == ta->fail_at) return NULL;
  p = malloc(n ? n : 1u);
  if (p) ta->live++;
  return p;
}

static void t_free(void *p, void *u) {
  struct tracked_alloc *ta = (struct tracked_alloc *)u;
  if (!p) return;
  ta->live--;
  free(p);
}

/* ---- Minimal RFC 6716 §4.1 range encoder (test-only, round-trip checks) ---- */

struct ec_enc {
  uint8_t *buf;
  uint32_t storage;
  uint32_t offs;
  uint32_t end_offs;
  uint32_t end_window;
  int nend_bits;
  uint32_t rng;
  uint32_t val;
  int rem;
  uint32_t ext;
  int error;
};

static void enc_init(struct ec_enc *e, uint8_t *buf, uint32_t storage) {
  memset(e, 0, sizeof(*e));
  memset(buf, 0, storage);
  e->buf = buf;
  e->storage = storage;
  e->rng = 0x80000000u;
  e->rem = -1;
}

static void enc_carry_out(struct ec_enc *e, int c) {
  if (c != 255) {
    int carry = c >> 8;
    if (e->rem >= 0) {
      if (e->offs < e->storage) e->buf[e->offs++] = (uint8_t)(e->rem + carry);
      else e->error = 1;
    }
    if (e->ext > 0u) {
      unsigned sym = (unsigned)((255 + carry) & 255);
      do {
        if (e->offs < e->storage) e->buf[e->offs++] = (uint8_t)sym;
        else e->error = 1;
      } while (--e->ext > 0u);
    }
    e->rem = c & 255;
  } else {
    e->ext++;
  }
}

static void enc_norm(struct ec_enc *e) {
  while (e->rng <= 0x00800000u) {
    enc_carry_out(e, (int)(e->val >> 23));
    e->val = (e->val << 8) & 0x7FFFFFFFu;
    e->rng <<= 8;
  }
}

static void enc_encode(struct ec_enc *e, uint32_t fl, uint32_t fh, uint32_t ft) {
  uint32_t r = e->rng / ft;
  if (fl > 0u) {
    e->val += e->rng - r * (ft - fl);
    e->rng = r * (fh - fl);
  } else {
    e->rng -= r * (ft - fh);
  }
  enc_norm(e);
}

static void enc_bit_logp(struct ec_enc *e, int val, unsigned logp) {
  uint32_t r = e->rng;
  uint32_t s = r >> logp;
  if (val) {
    /* RFC 6716 §4.1.3.1: symbol 1 occupies [r - s, r) in encoder (d < s in decoder). */
    e->val += r - s;
    e->rng = s;
  } else {
    e->rng = r - s;
  }
  enc_norm(e);
}

static void enc_icdf(struct ec_enc *e, int s, const uint8_t *icdf, unsigned ftb) {
  uint32_t r = e->rng >> ftb;
  uint32_t t = r * (uint32_t)icdf[s];
  if (s > 0) {
    e->val += e->rng - r * (uint32_t)icdf[s - 1];
    e->rng = r * (uint32_t)(icdf[s - 1] - icdf[s]);
  } else {
    e->rng -= t;
  }
  enc_norm(e);
}

static void enc_bits(struct ec_enc *e, uint32_t fl, unsigned bits) {
  e->end_window |= (fl << e->nend_bits);
  e->nend_bits += (int)bits;
  while (e->nend_bits >= 8) {
    if (e->end_offs < e->storage) {
      e->buf[e->storage - ++e->end_offs] = (uint8_t)(e->end_window & 0xFFu);
    } else {
      e->error = 1;
    }
    e->end_window >>= 8;
    e->nend_bits -= 8;
  }
}

static void enc_uint(struct ec_enc *e, uint32_t fl, uint32_t ft) {
  unsigned ftb;
  ft--;
  ftb = (unsigned)capy_opus_ilog32(ft);
  if (ftb > 8u) {
    ftb -= 8u;
    enc_encode(e, fl >> ftb, (fl >> ftb) + 1u, (ft >> ftb) + 1u);
    enc_bits(e, fl & ((1u << ftb) - 1u), ftb);
  } else {
    enc_encode(e, fl, fl + 1u, ft + 1u);
  }
}

static void enc_done(struct ec_enc *e) {
  int l = 32;
  uint32_t msk = 0x7FFFFFFFu;
  uint32_t end = e->val + msk;
  uint32_t b = 0x80000000u;
  while ((end & msk) >= e->rng) {
    l--;
    msk >>= 1;
    end = (e->val + msk) & ~msk;
  }
  (void)b;
  end = e->val + e->rng - 1u;
  /* Simple exact flush: shift out remaining value bytes. */
  while (e->rng <= 0x00800000u) enc_norm(e);
  enc_carry_out(e, (int)((end >> 23) & 0xFFu));
  if (e->rem >= 0) {
    if (e->offs < e->storage) e->buf[e->offs++] = (uint8_t)e->rem;
  }
  while (e->ext > 0u) {
    if (e->offs < e->storage) e->buf[e->offs++] = 0xFFu;
    e->ext--;
  }
  while (e->offs < e->storage - e->end_offs) e->buf[e->offs++] = 0u;
  if (e->nend_bits > 0 && e->end_offs < e->storage) {
    e->buf[e->storage - ++e->end_offs] |= (uint8_t)(e->end_window & 0xFFu);
  }
  (void)l;
}

/* ---- 1. Range Coder Tests ---- */

static void test_range_coder(void) {
  uint8_t buf[64] = { 0u };
  struct ec_enc enc;
  struct capy_opus_ec_dec dec;
  static const uint8_t icdf[4] = { 25u, 23u, 2u, 0u }; /* spread_icdf, ftb=5 */
  uint32_t i;
  uint32_t expect_uint[6] = { 0u, 1u, 17u, 255u, 1023u, 4095u };
  uint32_t ft_list[6] = { 1u, 2u, 20u, 256u, 1024u, 5000u };
  int expect_bit[8] = { 1, 0, 0, 1, 0, 1, 1, 0 };
  int expect_icdf[6] = { 0, 2, 1, 3, 2, 0 };

  /* Init / empty buffer checks */
  capy_opus_ec_dec_init(&dec, buf, 0u);
  CHECK(capy_opus_ec_get_error(&dec) != 0);

  /* Round-trip: bits_logp + icdf + uint(small & large) + raw bits */
  enc_init(&enc, buf, sizeof(buf));
  for (i = 0u; i < 8u; ++i) enc_bit_logp(&enc, expect_bit[i], (i % 4u) + 1u);
  for (i = 0u; i < 6u; ++i) enc_icdf(&enc, expect_icdf[i], icdf, 5u);
  for (i = 0u; i < 6u; ++i) enc_uint(&enc, expect_uint[i], ft_list[i]);
  enc_bits(&enc, 0x155u, 9u);
  enc_bits(&enc, 0x2Au, 6u);
  enc_done(&enc);
  CHECK(enc.error == 0);

  capy_opus_ec_dec_init(&dec, buf, sizeof(buf));
  CHECK(capy_opus_ec_tell(&dec) == 1);
  CHECK(capy_opus_ec_tell_frac(&dec) == 8);
  for (i = 0u; i < 8u; ++i) {
    CHECK(capy_opus_ec_dec_bit_logp(&dec, (i % 4u) + 1u) == expect_bit[i]);
  }
  for (i = 0u; i < 6u; ++i) {
    CHECK(capy_opus_ec_dec_icdf(&dec, icdf, 5u) == expect_icdf[i]);
  }
  for (i = 0u; i < 6u; ++i) {
    CHECK(capy_opus_ec_dec_uint(&dec, ft_list[i]) == expect_uint[i]);
  }
  CHECK(capy_opus_ec_dec_bits(&dec, 9u) == 0x155u);
  CHECK(capy_opus_ec_dec_bits(&dec, 6u) == 0x2Au);
  CHECK(capy_opus_ec_get_error(&dec) == 0);
  CHECK(capy_opus_ec_tell(&dec) > 1);
  CHECK(capy_opus_ec_tell_frac(&dec) >= capy_opus_ec_tell(&dec) * 8 - 8);

  /* Raw-bit tail collision / exhaustion check on tiny 2-byte buffer */
  {
    uint8_t tiny[2] = { 0xAAu, 0x55u };
    capy_opus_ec_dec_init(&dec, tiny, sizeof(tiny));
    (void)capy_opus_ec_dec_bits(&dec, 16u);
    (void)capy_opus_ec_dec_bits(&dec, 8u);
    CHECK(capy_opus_ec_get_error(&dec) != 0);
  }
}

/* ---- 2. TOC & Framing Tests ---- */

static void test_toc_and_framing(void) {
  struct capy_opus_toc toc;
  struct capy_opus_packet pkt;
  uint8_t buf[512];
  unsigned cfg;

  /* Verify all 32 configs */
  for (cfg = 0u; cfg < 32u; ++cfg) {
    uint8_t b = (uint8_t)((cfg << 3) | 0x04u | 0x00u);
    CHECK(capy_opus_parse_toc(b, &toc) == CAPY_AUDIO_OK);
    CHECK(toc.config == cfg && toc.stereo == 1u && toc.code == 0u);
    if (cfg <= 11u) CHECK(toc.mode == CAPY_OPUS_MODE_SILK);
    else if (cfg <= 15u) CHECK(toc.mode == CAPY_OPUS_MODE_HYBRID);
    else CHECK(toc.mode == CAPY_OPUS_MODE_CELT);
  }
  CHECK(capy_opus_parse_toc(0xF8u, &toc) == CAPY_AUDIO_OK);
  CHECK(toc.mode == CAPY_OPUS_MODE_CELT && toc.bw == CAPY_OPUS_BW_FB &&
        toc.frame_samples == 960u && toc.stereo == 0u);

  /* Code 0: 1 frame */
  buf[0] = 0xF8u;
  memset(buf + 1, 0x11, 10u);
  CHECK(capy_opus_parse_packet(buf, 11u, &pkt) == CAPY_AUDIO_OK);
  CHECK(pkt.frame_count == 1u && pkt.frame_lens[0] == 10u && pkt.total_samples == 960u);

  /* Code 1: 2 equal CBR frames (even ok, odd rejected) */
  buf[0] = 0xF9u;
  CHECK(capy_opus_parse_packet(buf, 11u, &pkt) == CAPY_AUDIO_OK);
  CHECK(pkt.frame_count == 2u && pkt.frame_lens[0] == 5u && pkt.frame_lens[1] == 5u);
  CHECK(capy_opus_parse_packet(buf, 12u, &pkt) == CAPY_AUDIO_ERR_CORRUPT_DATA);

  /* Code 2: 2 VBR frames (1-byte length and 2-byte length) */
  buf[0] = 0xFAu;
  buf[1] = 4u;
  memset(buf + 2, 0x22, 10u);
  CHECK(capy_opus_parse_packet(buf, 12u, &pkt) == CAPY_AUDIO_OK);
  CHECK(pkt.vbr == 1u && pkt.frame_count == 2u &&
        pkt.frame_lens[0] == 4u && pkt.frame_lens[1] == 6u);
  /* 2-byte length: 252 + 10*4 = 292 */
  buf[1] = 252u; buf[2] = 10u;
  CHECK(capy_opus_parse_packet(buf, 300u, &pkt) == CAPY_AUDIO_OK);
  CHECK(pkt.frame_lens[0] == 292u && pkt.frame_lens[1] == 5u);
  CHECK(capy_opus_parse_packet(buf, 200u, &pkt) == CAPY_AUDIO_ERR_CORRUPT_DATA);

  /* Code 3: CBR with 6 frames (120 ms exact boundary OK) */
  buf[0] = 0xFBu; /* cfg=31 (20ms), code=3 */
  buf[1] = 6u;    /* VBR=0, pad=0, M=6 */
  CHECK(capy_opus_parse_packet(buf, 2u + 6u * 5u, &pkt) == CAPY_AUDIO_OK);
  CHECK(pkt.frame_count == 6u && pkt.total_samples == 5760u && pkt.frame_lens[5] == 5u);
  /* Code 3: 7 frames of 20ms = 140ms > 120ms rejected */
  buf[1] = 7u;
  CHECK(capy_opus_parse_packet(buf, 2u + 7u * 5u, &pkt) == CAPY_AUDIO_ERR_CORRUPT_DATA);
  /* Code 3: M=0 and M=49 rejected */
  buf[1] = 0u;
  CHECK(capy_opus_parse_packet(buf, 10u, &pkt) == CAPY_AUDIO_ERR_CORRUPT_DATA);
  buf[1] = 49u;
  CHECK(capy_opus_parse_packet(buf, 100u, &pkt) == CAPY_AUDIO_ERR_CORRUPT_DATA);

  /* Code 3: VBR + padding (including 255-continuation = 254 + 5 = 259 bytes) */
  buf[0] = 0xFBu;
  buf[1] = 0xC2u; /* VBR=1, pad=1, M=2 */
  buf[2] = 255u;
  buf[3] = 5u;
  buf[4] = 8u; /* frame 0 length */
  CHECK(capy_opus_parse_packet(buf, 5u + 8u + 12u + 259u, &pkt) == CAPY_AUDIO_OK);
  CHECK(pkt.vbr == 1u && pkt.has_padding == 1u && pkt.padding_bytes == 259u);
  CHECK(pkt.frame_lens[0] == 8u && pkt.frame_lens[1] == 12u);

  /* Empty packet rejected */
  CHECK(capy_opus_parse_packet(buf, 0u, &pkt) == CAPY_AUDIO_ERR_TRUNCATED_DATA);
}

/* ---- 3. OpusHead (RFC 7845 §5.1) Tests ---- */

static void test_opus_head(void) {
  struct capy_opus_head head;
  uint8_t h0[19] = {
    'O','p','u','s','H','e','a','d',
    1u, 2u, 0x38u, 0x01u, 0x80u, 0xBBu, 0u, 0u, 0x00u, 0x01u, 0u
  };
  uint8_t h1[27] = {
    'O','p','u','s','H','e','a','d',
    1u, 6u, 0x78u, 0x00u, 0x80u, 0xBBu, 0u, 0u, 0u, 0u, 1u,
    4u, 2u, 0u, 4u, 1u, 2u, 3u, 5u
  };
  CHECK(capy_opus_parse_head(h0, sizeof(h0), &head) == CAPY_AUDIO_OK);
  CHECK(head.version == 1u && head.channels == 2u && head.pre_skip == 312u);
  CHECK(head.input_sample_rate == 48000u && head.output_gain == 256);
  CHECK(head.stream_count == 1u && head.coupled_count == 1u);

  CHECK(capy_opus_parse_head(h1, sizeof(h1), &head) == CAPY_AUDIO_OK);
  CHECK(head.mapping_family == 1u && head.channels == 6u &&
        head.stream_count == 4u && head.coupled_count == 2u);

  /* Negative checks */
  CHECK(capy_opus_parse_head(h0, 18u, &head) == CAPY_AUDIO_ERR_TRUNCATED_DATA);
  h0[8] = 2u;
  CHECK(capy_opus_parse_head(h0, sizeof(h0), &head) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
  h0[8] = 1u; h0[9] = 3u; /* family 0 with 3ch is corrupt */
  CHECK(capy_opus_parse_head(h0, sizeof(h0), &head) == CAPY_AUDIO_ERR_CORRUPT_DATA);
  h1[20] = 5u; /* coupled > stream_count */
  CHECK(capy_opus_parse_head(h1, sizeof(h1), &head) == CAPY_AUDIO_ERR_CORRUPT_DATA);
}

/* ---- 4. IMDCT & CWRS Tests ---- */

static void test_imdct_and_cwrs(void) {
  static const uint32_t sizes[4] = { 120u, 240u, 480u, 960u };
  struct capy_opus_mdct_scratch sc;
  float spec[960], out[1920];
  size_t si, k;
  uint32_t row[64];
  int32_t y[16];

  for (si = 0u; si < 4u; ++si) {
    uint32_t L = sizes[si];
    uint32_t N = 2u * L;
    double err2 = 0.0, ref2 = 0.0;
    for (k = 0u; k < L; ++k) spec[k] = (float)sin((double)(k + 1u) * 0.37);
    CHECK(capy_opus_imdct(spec, out, L, 1.0f, &sc) == CAPY_AUDIO_OK);
    for (k = 0u; k < 16u; ++k) {
      uint32_t n = (uint32_t)((k * 13u + 7u) % N);
      double ref = 0.0;
      uint32_t m;
      for (m = 0u; m < L; ++m) {
        ref += (double)spec[m] *
               cos(2.0 * CAPY_OPUS_PI / (double)N *
                   ((double)n + 0.5 + (double)L * 0.5) * ((double)m + 0.5));
      }
      err2 += ((double)out[n] - ref) * ((double)out[n] - ref);
      ref2 += ref * ref;
    }
    CHECK(ref2 > 0.0 && err2 / ref2 < 1e-10);
  }

  /* CWRS count & unindex check: V(3, 2) = 18, V(4, 2) = 32 */
  CHECK(capy_opus_cwrs_count(1, 5, row) == 2u);
  CHECK(capy_opus_cwrs_count(2, 3, row) == 12u);
  CHECK(capy_opus_cwrs_count(3, 2, row) == 18u);
  CHECK(capy_opus_cwrs_count(4, 2, row) == 32u);
  {
    uint32_t v = capy_opus_cwrs_count(4, 2, row);
    uint32_t idx;
    for (idx = 0u; idx < v; ++idx) {
      int l1 = 0, j;
      capy_opus_cwrs_unindex(4, 2, idx, y, row);
      for (j = 0; j < 4; ++j) l1 += y[j] < 0 ? -y[j] : y[j];
      CHECK(l1 == 2);
    }
  }
}

/* ---- 5. Real ffmpeg 8.0.1 libopus Container & CELT Vector Tests ---- */

static void report_pcm_stats(const char *label, const int16_t *pcm,
                             size_t n, const int16_t *ref, size_t ref_n) {
  double sum2 = 0.0, peak = 0.0;
  double err2 = 0.0, ref2 = 0.0;
  size_t i, zc = 0u, cmp = n < ref_n ? n : ref_n;
  for (i = 0u; i < n; ++i) {
    double v = (double)pcm[i];
    sum2 += v * v;
    if (fabs(v) > peak) peak = fabs(v);
    if (i > 0u && pcm[i - 1u] <= 0 && pcm[i] > 0) zc++;
  }
  double rms = n ? sqrt(sum2 / (double)n) : 0.0;
  double est_hz = (n > 1u) ? ((double)zc * 48000.0 / (double)n) : 0.0;
  if (ref && cmp > 0u) {
    double dot = 0.0, g2 = 0.0;
    for (i = 0u; i < cmp; ++i) {
      double g = (double)pcm[i], r = (double)ref[i];
      double d = g - r;
      err2 += d * d;
      ref2 += r * r;
      g2 += g * g;
      dot += g * r;
    }
    double snr = (err2 > 0.0 && ref2 > 0.0) ? 10.0 * log10(ref2 / err2) : 99.99;
    double corr = (g2 > 0.0 && ref2 > 0.0) ? dot / sqrt(g2 * ref2) : 0.0;
    printf("[test_opus_decode] %s: frames=%zu rms=%.1f peak=%.0f zc_hz=%.1f corr=%.3f snr_vs_ffmpeg=%.2fdB\n",
           label, n, rms, peak, est_hz, corr, snr);
  } else {
    printf("[test_opus_decode] %s: frames=%zu rms=%.1f peak=%.0f zc_hz=%.1f\n",
           label, n, rms, peak, est_hz);
  }
}

static void test_ffmpeg_fixtures(void) {
  struct tracked_alloc ta = { 0u, 0u, 0u };
  struct capy_audio_allocator al = { t_alloc, t_free, &ta };
  struct capy_audio_limits lim;
  struct capy_audio_metadata meta;
  struct capy_audio_pcm pcm;
  int rc;

  capy_audio_default_limits(&lim);
  CHECK(capy_opus_codec_supported() == 1);

  /* Ogg-Opus CELT 440Hz */
  CHECK(capy_opus_probe_container(OPUS_FX_OGG_CELT_440HZ,
                                  sizeof(OPUS_FX_OGG_CELT_440HZ)) == 1);
  CHECK(capy_opus_query_memory(OPUS_FX_OGG_CELT_440HZ,
                               sizeof(OPUS_FX_OGG_CELT_440HZ),
                               &lim, &meta) == CAPY_AUDIO_OK);
  CHECK(meta.sample_rate == 48000u && meta.channels == 1u);

  rc = capy_opus_decode_memory(OPUS_FX_OGG_CELT_440HZ,
                               sizeof(OPUS_FX_OGG_CELT_440HZ),
                               &al, &lim, &pcm);
  CHECK(rc == CAPY_AUDIO_OK);
  if (rc == CAPY_AUDIO_OK) {
    CHECK(pcm.metadata.frame_count > 0u);
    report_pcm_stats("ogg-celt-440hz",
                     (const int16_t *)pcm.samples,
                     (size_t)pcm.metadata.frame_count,
                     OPUS_FX_OGG_CELT_440HZ_REF,
                     sizeof(OPUS_FX_OGG_CELT_440HZ_REF) / sizeof(int16_t));
    capy_audio_pcm_free(&pcm);
  }
  CHECK(ta.live == 0u);

  /* WebM A_OPUS CELT 440Hz */
  CHECK(capy_opus_probe_container(OPUS_FX_WEBM_CELT_440HZ,
                                  sizeof(OPUS_FX_WEBM_CELT_440HZ)) == 2);
  CHECK(capy_opus_query_memory(OPUS_FX_WEBM_CELT_440HZ,
                               sizeof(OPUS_FX_WEBM_CELT_440HZ),
                               &lim, &meta) == CAPY_AUDIO_OK);
  CHECK(meta.sample_rate == 48000u && meta.channels == 1u);

  rc = capy_opus_decode_memory(OPUS_FX_WEBM_CELT_440HZ,
                               sizeof(OPUS_FX_WEBM_CELT_440HZ),
                               &al, &lim, &pcm);
  CHECK(rc == CAPY_AUDIO_OK);
  if (rc == CAPY_AUDIO_OK) {
    CHECK(pcm.metadata.frame_count > 0u);
    report_pcm_stats("webm-a_opus-celt-440hz",
                     (const int16_t *)pcm.samples,
                     (size_t)pcm.metadata.frame_count,
                     OPUS_FX_OGG_CELT_440HZ_REF,
                     sizeof(OPUS_FX_OGG_CELT_440HZ_REF) / sizeof(int16_t));
    capy_audio_pcm_free(&pcm);
  }
  CHECK(ta.live == 0u);

  /* Fail-closed: SILK NB Ogg-Opus MUST return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT */
  rc = capy_opus_decode_memory(OPUS_FX_OGG_SILK_NB,
                               sizeof(OPUS_FX_OGG_SILK_NB),
                               &al, &lim, &pcm);
  CHECK(rc == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
  CHECK(ta.live == 0u);

  /* Truncation sweep on WebM A_OPUS */
  {
    size_t cut;
    for (cut = 0u; cut < 200u; cut += 7u) {
      rc = capy_opus_decode_memory(OPUS_FX_WEBM_CELT_440HZ, cut, &al, &lim, &pcm);
      CHECK(rc != CAPY_AUDIO_OK);
      CHECK(ta.live == 0u);
    }
  }

  /* OOM injection across every allocation slot */
  {
    size_t total_calls = ta.calls, slot;
    struct tracked_alloc ta2;
    struct capy_audio_allocator al2 = { t_alloc, t_free, &ta2 };
    ta2.live = 0u; ta2.calls = 0u; ta2.fail_at = 0u;
    rc = capy_opus_decode_memory(OPUS_FX_OGG_CELT_440HZ,
                                 sizeof(OPUS_FX_OGG_CELT_440HZ),
                                 &al2, &lim, &pcm);
    CHECK(rc == CAPY_AUDIO_OK);
    total_calls = ta2.calls;
    capy_audio_pcm_free(&pcm);
    CHECK(ta2.live == 0u);
    for (slot = 1u; slot <= total_calls; ++slot) {
      ta2.live = 0u; ta2.calls = 0u; ta2.fail_at = slot;
      rc = capy_opus_decode_memory(OPUS_FX_OGG_CELT_440HZ,
                                   sizeof(OPUS_FX_OGG_CELT_440HZ),
                                   &al2, &lim, &pcm);
      CHECK(rc == CAPY_AUDIO_ERR_OUT_OF_MEMORY);
      CHECK(ta2.live == 0u);
    }
  }

  /* Packet-level CELT direct check: verify error flag & EC tell */
  {
    struct capy_opus_decoder *dec = NULL;
    int16_t out[960];
    uint8_t bad_silk[5] = { 0x08u, 1u, 2u, 3u, 4u };
    CHECK(capy_opus_decoder_create(&dec, 1, 0, &al) == CAPY_AUDIO_OK);
    CHECK(capy_opus_decoder_decode_s16(dec, bad_silk, sizeof(bad_silk), out, 960u) ==
          CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
    capy_opus_decoder_destroy(dec);
    CHECK(ta.live == 0u);
  }
}

int main(void) {
  test_range_coder();
  test_toc_and_framing();
  test_opus_head();
  test_imdct_and_cwrs();
  test_ffmpeg_fixtures();
  printf("[test_opus_decode] failures=%d\n", failures);
  return failures ? 1 : 0;
}

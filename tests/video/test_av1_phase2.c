/*
 * tests/video/test_av1_phase2.c — AV1 Phase 2 Uncompressed Frame Header (§5.9.2),
 * multi-tile Tile Group framing (§5.11.1), and 15-bit multi-symbol CDF
 * arithmetic entropy decoder (§8.2) verification against real ffmpeg 8.0.1
 * libaom-av1 fixtures (incl. 2x2 multi-tile & lossless) plus an independent
 * §8.2 reference encoder round-trip. AV1 canPlayType MUST stay honestly 0.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "av1_entropy.h"
#include "av1_foundation_fixtures.h"
#include "av1_frame.h"
#include "av1_obu.h"
#include "av1_phase2_fixtures.h"
#include "capy_video.h"
#include "internal/mp4_demux.h"
#include "internal/webm_demux.h"

static int g_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      g_failures++;                                                          \
    }                                                                        \
  } while (0)

/* Minimal reference AV1 §8.2 inverted-domain range encoder for round-trip tests. */
struct ref_ec_enc {
  uint32_t rng;
  uint64_t low;
  int32_t bits; /* total bits currently buffered in `low` (starts at 15) */
  uint8_t out[4096];
  size_t len;
};

static uint32_t ref_fl2(uint32_t x) {
  uint32_t s = 0u;
  while (x > 1u) { x >>= 1; s++; }
  return s;
}

static void ref_enc_init(struct ref_ec_enc *e) {
  memset(e, 0, sizeof(*e));
  e->rng = AV1_CDF_PROB_TOP;
  e->low = 0u;
  e->bits = 15;
}

static void ref_enc_emit_byte(struct ref_ec_enc *e, uint8_t b) {
  if (e->len < sizeof(e->out)) e->out[e->len++] = b;
}

static void ref_enc_carry(struct ref_ec_enc *e, uint64_t c) {
  size_t i = e->len;
  while (c && i > 0u) {
    uint64_t v = (uint64_t)e->out[i - 1u] + c;
    e->out[i - 1u] = (uint8_t)v;
    c = v >> 8;
    i--;
  }
}

static void ref_enc_norm(struct ref_ec_enc *e) {
  while (e->rng < AV1_CDF_PROB_TOP) {
    uint32_t d = 15u - ref_fl2(e->rng);
    e->rng <<= d;
    e->low <<= d;
    e->bits += (int32_t)d;
    while (e->bits >= 24) {
      int32_t shift = e->bits - 8;
      uint64_t carry = e->low >> (shift + 8);
      uint8_t byte = (uint8_t)((e->low >> shift) & 0xFFu);
      if (carry) ref_enc_carry(e, carry);
      ref_enc_emit_byte(e, byte);
      e->low &= (1ULL << shift) - 1ULL;
      e->bits -= 8;
    }
  }
}

static void ref_enc_put_symbol(struct ref_ec_enc *e, uint16_t *cdf, uint32_t n,
                               uint32_t sym, int update) {
  uint32_t cur = e->rng, prev = cur, i, lo = 0u, hi = cur;
  for (i = 0u; i < n; ++i) {
    prev = cur;
    if (i + 1u >= n) {
      cur = 0u;
    } else {
      uint32_t c = (uint32_t)cdf[i];
      uint32_t f = (c >= AV1_CDF_PROB_TOP) ? 0u : (AV1_CDF_PROB_TOP - c);
      cur = (((e->rng >> 8) * (f >> AV1_EC_PROB_SHIFT)) >>
             (7u - AV1_EC_PROB_SHIFT)) +
            AV1_EC_MIN_PROB * (n - i - 1u);
      if (cur > prev) cur = prev;
    }
    if (i == sym) { lo = cur; hi = prev; break; }
  }
  e->low += lo;
  e->rng = hi - lo;
  ref_enc_norm(e);
  if (update) av1_ec_update_cdf(cdf, n, sym);
}

static void ref_enc_put_bool(struct ref_ec_enc *e, uint32_t bit) {
  uint32_t v = ((e->rng >> 8) << 7) + AV1_EC_MIN_PROB;
  if (v > e->rng) v = e->rng;
  if (bit == 0u) {
    e->low += v;
    e->rng -= v;
  } else {
    e->rng = v;
  }
  ref_enc_norm(e);
}

static void ref_enc_put_lit(struct ref_ec_enc *e, uint32_t val, uint32_t n) {
  int32_t i;
  for (i = (int32_t)n - 1; i >= 0; --i) {
    ref_enc_put_bool(e, (val >> i) & 1u);
  }
}

static void ref_enc_put_ns(struct ref_ec_enc *e, uint32_t val, uint32_t n) {
  uint32_t w, m;
  if (n <= 1u) return;
  w = ref_fl2(n) + 1u;
  m = (1u << w) - n;
  if (val < m) {
    ref_enc_put_lit(e, val, w - 1u);
  } else {
    ref_enc_put_lit(e, (val + m) >> 1, w - 1u);
    ref_enc_put_bool(e, (val + m) & 1u);
  }
}

static void ref_enc_finish(struct ref_ec_enc *e) {
  uint64_t end_val = e->low + (uint64_t)(e->rng >> 1);
  size_t i;
  uint64_t carry = (e->bits < 64) ? (end_val >> e->bits) : 0u;
  if (carry) ref_enc_carry(e, carry);
  end_val &= (1ULL << e->bits) - 1ULL;
  while (e->bits >= 8) {
    e->bits -= 8;
    ref_enc_emit_byte(e, (uint8_t)((end_val >> e->bits) & 0xFFu));
  }
  if (e->bits > 0) {
    ref_enc_emit_byte(e, (uint8_t)((end_val << (8 - e->bits)) & 0xFFu));
  }
  /* Pad 2 bytes and invert all bytes to match AV1 §8.2.1 SymbolValue = ~stream. */
  ref_enc_emit_byte(e, 0u);
  ref_enc_emit_byte(e, 0u);
  for (i = 0u; i < e->len; ++i) e->out[i] ^= 0xFFu;
}

static void test_entropy_roundtrip(void) {
  /* Multi-symbol adaptive CDF round-trip across N=2,3,4,8,16 */
  static const uint32_t ns_list[5] = {2u, 3u, 4u, 8u, 16u};
  size_t ni;
  for (ni = 0u; ni < 5u; ++ni) {
    uint32_t N = ns_list[ni];
    uint16_t cdf_e[AV1_EC_MAX_SYMS], cdf_d[AV1_EC_MAX_SYMS];
    uint32_t seq[64], i, rng_s = 0x12345678u + N * 97u;
    struct ref_ec_enc enc;
    struct av1_ec dec;
    memset(cdf_e, 0, sizeof(cdf_e));
    for (i = 0u; i < N - 1u; ++i) {
      cdf_e[i] = (uint16_t)(((i + 1u) * AV1_CDF_PROB_TOP) / N);
    }
    cdf_e[N - 1u] = 0u;
    memcpy(cdf_d, cdf_e, sizeof(cdf_e));
    ref_enc_init(&enc);
    for (i = 0u; i < 64u; ++i) {
      rng_s = rng_s * 1664525u + 1013904223u;
      seq[i] = (i < 16u) ? (i % N) : ((rng_s >> 16) % N);
      ref_enc_put_symbol(&enc, cdf_e, N, seq[i], 1);
    }
    ref_enc_finish(&enc);
    CHECK(av1_ec_init(&dec, enc.out, enc.len, 0) == CAPY_VIDEO_OK);
    for (i = 0u; i < 64u; ++i) {
      uint32_t got = av1_ec_read_symbol(&dec, cdf_d, N);
      CHECK(got == seq[i]);
    }
    CHECK(memcmp(cdf_e, cdf_d, N * sizeof(uint16_t)) == 0);
    CHECK(av1_ec_exit(&dec) == CAPY_VIDEO_OK);
  }

  /* Bool + Literal + Non-symmetric uint round-trip */
  {
    struct ref_ec_enc enc;
    struct av1_ec dec;
    uint32_t i;
    static const uint32_t ns_mods[7] = {1u, 2u, 3u, 5u, 7u, 13u, 31u};
    ref_enc_init(&enc);
    for (i = 0u; i < 64u; ++i) ref_enc_put_bool(&enc, (i & 3u) == 0u ? 1u : 0u);
    ref_enc_put_lit(&enc, 0xA5u, 8u);
    ref_enc_put_lit(&enc, 0x123456u, 24u);
    ref_enc_put_lit(&enc, 0xDEADBEEFu, 32u);
    for (i = 0u; i < 7u; ++i) {
      uint32_t m = ns_mods[i], v;
      for (v = 0u; v < m; ++v) ref_enc_put_ns(&enc, v, m);
    }
    ref_enc_finish(&enc);
    CHECK(av1_ec_init(&dec, enc.out, enc.len, 1) == CAPY_VIDEO_OK);
    for (i = 0u; i < 64u; ++i) {
      CHECK(av1_ec_read_bool(&dec) == ((i & 3u) == 0u ? 1u : 0u));
    }
    CHECK(av1_ec_read_literal(&dec, 8u) == 0xA5u);
    CHECK(av1_ec_read_literal(&dec, 24u) == 0x123456u);
    CHECK(av1_ec_read_literal(&dec, 32u) == 0xDEADBEEFu);
    for (i = 0u; i < 7u; ++i) {
      uint32_t m = ns_mods[i], v;
      for (v = 0u; v < m; ++v) CHECK(av1_ec_read_ns(&dec, m) == v);
    }
    CHECK(av1_ec_exit(&dec) == CAPY_VIDEO_OK);
  }

  /* Negative / bounds checks */
  {
    struct av1_ec dec;
    uint16_t bad_cdf[2] = {16384u, 0u};
    uint8_t z[4] = {0u, 0u, 0u, 0u};
    CHECK(av1_ec_init(NULL, z, 4u, 0) == CAPY_VIDEO_ERR_INVALID_ARGUMENT);
    CHECK(av1_ec_init(&dec, NULL, 4u, 0) == CAPY_VIDEO_ERR_INVALID_ARGUMENT);
    CHECK(av1_ec_init(&dec, z, 0u, 0) == CAPY_VIDEO_ERR_INVALID_ARGUMENT);
    CHECK(av1_ec_init(&dec, z, 4u, 0) == CAPY_VIDEO_OK);
    (void)av1_ec_read_symbol(&dec, bad_cdf, 1u);
    CHECK(dec.err == 1);
    CHECK(av1_ec_exit(&dec) == CAPY_VIDEO_ERR_CORRUPT_DATA);
  }
}

static void check_packet_av1(const uint8_t *buf, size_t len,
                             struct av1_seq_header *seq,
                             struct av1_frame_state *st,
                             uint32_t exp_w, uint32_t exp_h,
                             uint16_t exp_tc, uint16_t exp_tr,
                             int exp_lossless, int is_first,
                             uint32_t *out_frames, uint32_t *out_tiles) {
  size_t off = 0u;
  struct av1_frame_header fh;
  int have_fh = 0;
  memset(&fh, 0, sizeof(fh));
  while (off < len) {
    struct av1_obu_header h;
    CHECK(av1_parse_obu_header(buf, len, off, &h) == CAPY_VIDEO_OK);
    if (h.type == AV1_OBU_SEQUENCE_HEADER) {
      CHECK(av1_parse_sequence_header(buf + h.payload_off, h.payload_len, seq) ==
            CAPY_VIDEO_OK);
    } else if (h.type == AV1_OBU_FRAME || h.type == AV1_OBU_FRAME_HEADER) {
      CHECK(av1_parse_frame_header(buf + h.payload_off, h.payload_len,
                                   seq, st, &fh) == CAPY_VIDEO_OK);
      have_fh = 1;
      CHECK(fh.valid == 1u);
      CHECK(fh.frame_width == exp_w && fh.frame_height == exp_h);
      CHECK(fh.tile_cols == exp_tc && fh.tile_rows == exp_tr);
      if (is_first) CHECK(fh.frame_type == AV1_KEY_FRAME);
      if (exp_lossless) {
        CHECK(fh.base_q_idx == 0u && fh.coded_lossless == 1u &&
              fh.all_lossless == 1u && fh.tx_mode == AV1_TX_ONLY_4X4);
      }
      if (h.type == AV1_OBU_FRAME) {
        struct av1_tile_slice ts[16];
        uint32_t nt = 0u, k;
        size_t tg_len = h.payload_len - fh.header_bytes;
        const uint8_t *tg = buf + h.payload_off + fh.header_bytes;
        CHECK(fh.header_bytes > 0u && fh.header_bytes < h.payload_len);
        CHECK(av1_parse_tile_group_tiles(tg, tg_len, &fh, ts, 16u, &nt) ==
              CAPY_VIDEO_OK);
        CHECK(nt == (uint32_t)exp_tc * (uint32_t)exp_tr);
        for (k = 0u; k < nt; ++k) {
          struct av1_ec ec;
          CHECK(ts[k].offset + ts[k].size <= tg_len);
          CHECK(av1_ec_init(&ec, tg + ts[k].offset, ts[k].size,
                            fh.disable_cdf_update) == CAPY_VIDEO_OK);
          (void)av1_ec_read_bool(&ec);
          CHECK(ec.err == 0);
        }
        *out_tiles += nt;
      }
      (*out_frames)++;
    } else if (h.type == AV1_OBU_TILE_GROUP && have_fh) {
      struct av1_tile_slice ts[16];
      uint32_t nt = 0u;
      CHECK(av1_parse_tile_group_tiles(buf + h.payload_off, h.payload_len,
                                       &fh, ts, 16u, &nt) == CAPY_VIDEO_OK);
      *out_tiles += nt;
    }
    off += h.total_len;
  }
}

static void test_real_ivf(const uint8_t *buf, size_t len, uint32_t exp_w,
                          uint32_t exp_h, uint16_t exp_tc, uint16_t exp_tr,
                          uint32_t exp_frames, int exp_lossless) {
  size_t pos = 32u;
  struct av1_seq_header seq;
  struct av1_frame_state st;
  uint32_t frames = 0u, tiles = 0u;
  memset(&seq, 0, sizeof(seq));
  av1_frame_state_init(&st);
  while (pos + 12u <= len) {
    uint32_t fsz = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1u] << 8) |
                   ((uint32_t)buf[pos + 2u] << 16) |
                   ((uint32_t)buf[pos + 3u] << 24);
    pos += 12u;
    CHECK(pos + fsz <= len);
    check_packet_av1(buf + pos, fsz, &seq, &st, exp_w, exp_h, exp_tc, exp_tr,
                     exp_lossless, frames == 0u, &frames, &tiles);
    pos += fsz;
  }
  CHECK(frames == exp_frames);
  CHECK(tiles == exp_frames * (uint32_t)exp_tc * (uint32_t)exp_tr);
}

static void test_real_mp4(const uint8_t *buf, size_t len, uint32_t exp_w,
                          uint32_t exp_h, uint16_t exp_tc, uint16_t exp_tr,
                          uint32_t exp_samples) {
  struct mp4_demux md;
  struct av1_seq_header seq;
  struct av1_frame_state st;
  uint32_t i, frames = 0u, tiles = 0u;
  memset(&seq, 0, sizeof(seq));
  av1_frame_state_init(&st);
  CHECK(mp4_parse_memory(buf, len, 64u, &md) == CAPY_VIDEO_OK);
  CHECK(md.codec == MP4_CODEC_AV1 && md.sample_count == exp_samples);
  if (md.av1_config_obus_len > 0u) {
    CHECK(av1_parse_obu_stream(buf + md.av1_config_obus_off,
                               md.av1_config_obus_len, &seq,
                               NULL, NULL, NULL) == CAPY_VIDEO_OK);
  }
  for (i = 0u; i < md.sample_count; ++i) {
    struct mp4_sample_info si;
    CHECK(mp4_get_sample(buf, len, &md, i, &si) == CAPY_VIDEO_OK);
    check_packet_av1(buf + si.offset, si.size, &seq, &st, exp_w, exp_h,
                     exp_tc, exp_tr, 0, i == 0u, &frames, &tiles);
  }
  CHECK(frames == exp_samples);
  CHECK(tiles == exp_samples * (uint32_t)exp_tc * (uint32_t)exp_tr);
}

static void test_real_webm(void) {
  struct webm_demux wd;
  struct av1_seq_header seq;
  struct av1_frame_state st;
  uint32_t i, frames = 0u, tiles = 0u;
  memset(&seq, 0, sizeof(seq));
  av1_frame_state_init(&st);
  CHECK(webm_parse_memory(k_av1_8b_webm, sizeof(k_av1_8b_webm), 64u, &wd) ==
        CAPY_VIDEO_OK);
  CHECK(wd.codec == WEBM_CODEC_AV1 && wd.frame_count == 4u);
  for (i = 0u; i < wd.frame_count; ++i) {
    struct webm_frame_info fi;
    CHECK(webm_get_frame(k_av1_8b_webm, sizeof(k_av1_8b_webm), &wd, i, &fi) ==
          CAPY_VIDEO_OK);
    check_packet_av1(k_av1_8b_webm + fi.offset, fi.size, &seq, &st, 64u, 64u,
                     1u, 1u, 0, i == 0u, &frames, &tiles);
  }
  CHECK(frames == 4u && tiles == 4u);
}

int main(void) {
  /* Honest AV1 caps stay 0 until Phase 3 pixel reconstruction passes oracle. */
  CHECK(capy_video_codec_supported("av1") == 0);
  CHECK(capy_video_codec_supported("av01.0.04M.08") == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"av01.0.04M.08\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"av01.0.04M.08\"", NULL) == 0);

  test_entropy_roundtrip();
  test_real_ivf(k_av1_8b_ivf, sizeof(k_av1_8b_ivf), 64u, 64u, 1u, 1u, 4u, 0);
  test_real_ivf(k_av1_2x2_tiles_ivf, sizeof(k_av1_2x2_tiles_ivf), 128u, 128u, 2u, 2u, 4u, 0);
  test_real_ivf(k_av1_2x2_lossless_ivf, sizeof(k_av1_2x2_lossless_ivf), 128u, 128u, 2u, 2u, 2u, 1);
  test_real_mp4(k_av1_8b_mp4, sizeof(k_av1_8b_mp4), 64u, 64u, 1u, 1u, 4u);
  test_real_mp4(k_av1_10b_mp4, sizeof(k_av1_10b_mp4), 64u, 64u, 1u, 1u, 3u);
  test_real_mp4(k_av1_444_8b_mp4, sizeof(k_av1_444_8b_mp4), 64u, 64u, 1u, 1u, 2u);
  test_real_mp4(k_av1_2x2_tiles_mp4, sizeof(k_av1_2x2_tiles_mp4), 128u, 128u, 2u, 2u, 4u);
  test_real_webm();

  /* Negative / truncation on frame header */
  {
    struct av1_seq_header seq;
    struct av1_frame_state st;
    struct av1_frame_header fh;
    memset(&seq, 0, sizeof(seq));
    av1_frame_state_init(&st);
    CHECK(av1_parse_frame_header(NULL, 0u, &seq, &st, &fh) ==
          CAPY_VIDEO_ERR_INVALID_ARGUMENT);
    seq.valid = 1u;
    CHECK(av1_parse_frame_header(k_av1_8b_ivf, 0u, &seq, &st, &fh) ==
          CAPY_VIDEO_ERR_TRUNCATED_DATA);
  }
  printf("[test_av1_phase2] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

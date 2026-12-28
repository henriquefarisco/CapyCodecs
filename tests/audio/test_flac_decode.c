/*
 * Self-contained unit, negative, truncation, and streaming tests for
 * freestanding RFC 9639 FLAC decoder (flac_decode.c).
 */
#include "flac_decode.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(expr)                                                            \
  do {                                                                         \
    if (!(expr)) {                                                             \
      fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);                  \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

static void *test_alloc(size_t n, void *u) { (void)u; return malloc(n ? n : 1u); }
static void test_free(void *p, void *u) { (void)u; free(p); }

static uint8_t crc8_calc(const uint8_t *d, size_t n) {
  uint8_t c = 0u;
  for (size_t i = 0; i < n; ++i) {
    c ^= d[i];
    for (int b = 0; b < 8; ++b)
      c = (c & 0x80u) ? (uint8_t)((c << 1) ^ 0x07u) : (uint8_t)(c << 1);
  }
  return c;
}

static uint16_t crc16_calc(const uint8_t *d, size_t n) {
  uint16_t c = 0u;
  for (size_t i = 0; i < n; ++i) {
    c ^= (uint16_t)((uint16_t)d[i] << 8);
    for (int b = 0; b < 8; ++b)
      c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x8005u) : (uint16_t)(c << 1);
  }
  return c;
}

struct bw { uint8_t *buf; size_t cap, byte; int bit; };
static void bw_put(struct bw *w, uint32_t v, int n) {
  for (int i = n - 1; i >= 0; --i) {
    if (w->byte >= w->cap) return;
    if (w->bit == 0) w->buf[w->byte] = 0u;
    w->buf[w->byte] |= (uint8_t)(((v >> i) & 1u) << (7 - w->bit));
    if (++w->bit == 8) { w->bit = 0; w->byte++; }
  }
}
static void bw_put_s(struct bw *w, int32_t v, int n) {
  uint32_t mask = (n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1u);
  bw_put(w, (uint32_t)v & mask, n);
}
static void bw_align(struct bw *w) {
  if (w->bit != 0) { w->bit = 0; w->byte++; }
}

static size_t build_streaminfo(uint8_t *buf, uint16_t bs, uint32_t sr,
                               uint16_t ch, uint16_t bps, uint64_t total) {
  memcpy(buf, "fLaC", 4u);
  buf[4] = 0x80u; /* is_last=1, type=STREAMINFO */
  buf[5] = 0u; buf[6] = 0u; buf[7] = 34u;
  buf[8] = (uint8_t)(bs >> 8); buf[9] = (uint8_t)bs;
  buf[10] = (uint8_t)(bs >> 8); buf[11] = (uint8_t)bs;
  memset(buf + 12u, 0, 6u);
  buf[18] = (uint8_t)(sr >> 12);
  buf[19] = (uint8_t)(sr >> 4);
  buf[20] = (uint8_t)(((sr & 0x0Fu) << 4) | (((ch - 1u) & 0x07u) << 1) | (((bps - 1u) >> 4) & 1u));
  buf[21] = (uint8_t)((((bps - 1u) & 0x0Fu) << 4) | ((total >> 32) & 0x0Fu));
  buf[22] = (uint8_t)(total >> 24);
  buf[23] = (uint8_t)(total >> 16);
  buf[24] = (uint8_t)(total >> 8);
  buf[25] = (uint8_t)total;
  memset(buf + 26u, 0, 16u);
  return 42u;
}

static size_t finish_frame(struct bw *w, size_t fstart) {
  bw_align(w);
  uint16_t c16 = crc16_calc(w->buf + fstart, w->byte - fstart);
  bw_put(w, c16, 16);
  return w->byte;
}

static size_t build_flac_const_verbatim(uint8_t *buf, size_t cap, int unknown_len) {
  size_t pos = build_streaminfo(buf, 16u, 48000u, 2u, 16u, unknown_len ? 0u : 16u);
  struct bw w = { buf, cap, pos, 0 };
  size_t fs = pos;
  bw_put(&w, 0x3FFEu, 14); bw_put(&w, 0u, 1); bw_put(&w, 0u, 1);
  bw_put(&w, 6u, 4); /* 8-bit blocksize - 1 */
  bw_put(&w, 10u, 4); /* 48000 Hz */
  bw_put(&w, 1u, 4); /* 2ch independent */
  bw_put(&w, 4u, 3); /* 16-bit */
  bw_put(&w, 0u, 1);
  bw_put(&w, 0u, 8); /* frame 0 */
  bw_put(&w, 15u, 8); /* blocksize 16 */
  bw_put(&w, crc8_calc(buf + fs, w.byte - fs), 8);
  /* ch0: CONSTANT 1234 */
  bw_put(&w, 0u, 1); bw_put(&w, 0u, 6); bw_put(&w, 0u, 1);
  bw_put_s(&w, 1234, 16);
  /* ch1: VERBATIM 0..-15 */
  bw_put(&w, 0u, 1); bw_put(&w, 1u, 6); bw_put(&w, 0u, 1);
  for (int i = 0; i < 16; ++i) bw_put_s(&w, -i, 16);
  return finish_frame(&w, fs);
}

static size_t build_flac_left_right_mid_side(uint8_t *buf, size_t cap, uint32_t ch_assign,
                                             int16_t ch0, int16_t ch1, int wasted) {
  size_t pos = build_streaminfo(buf, 16u, 44100u, 2u, 16u, 16u);
  struct bw w = { buf, cap, pos, 0 };
  size_t fs = pos;
  int eff0 = (ch_assign == 9u) ? 17 : 16;
  int eff1 = (ch_assign == 8u || ch_assign == 10u) ? 17 : 16;
  bw_put(&w, 0x3FFEu, 14); bw_put(&w, 0u, 1); bw_put(&w, 0u, 1);
  bw_put(&w, 6u, 4); bw_put(&w, 9u, 4); bw_put(&w, ch_assign, 4);
  bw_put(&w, 4u, 3); bw_put(&w, 0u, 1); bw_put(&w, 0u, 8);
  bw_put(&w, 15u, 8);
  bw_put(&w, crc8_calc(buf + fs, w.byte - fs), 8);
  /* ch0 CONSTANT (optionally with wasted bits) */
  bw_put(&w, 0u, 1); bw_put(&w, 0u, 6);
  if (wasted > 0) {
    bw_put(&w, 1u, 1);
    for (int z = 0; z < wasted - 1; ++z) bw_put(&w, 0u, 1);
    bw_put(&w, 1u, 1);
    bw_put_s(&w, ch0 >> wasted, eff0 - wasted);
  } else {
    bw_put(&w, 0u, 1);
    bw_put_s(&w, ch0, eff0);
  }
  /* ch1 CONSTANT */
  bw_put(&w, 0u, 1); bw_put(&w, 0u, 6); bw_put(&w, 0u, 1);
  bw_put_s(&w, ch1, eff1);
  return finish_frame(&w, fs);
}

static size_t build_flac_fixed_rice(uint8_t *buf, size_t cap) {
  size_t pos = build_streaminfo(buf, 16u, 48000u, 1u, 16u, 16u);
  struct bw w = { buf, cap, pos, 0 };
  size_t fs = pos;
  bw_put(&w, 0x3FFEu, 14); bw_put(&w, 0u, 1); bw_put(&w, 0u, 1);
  bw_put(&w, 6u, 4); bw_put(&w, 10u, 4); bw_put(&w, 0u, 4);
  bw_put(&w, 4u, 3); bw_put(&w, 0u, 1); bw_put(&w, 0u, 8);
  bw_put(&w, 15u, 8);
  bw_put(&w, crc8_calc(buf + fs, w.byte - fs), 8);
  /* FIXED order 1, warmup=100, Rice method 0, porder 0, k=2, residual=+1 for all 15 samples */
  bw_put(&w, 0u, 1); bw_put(&w, 9u, 6); bw_put(&w, 0u, 1);
  bw_put_s(&w, 100, 16);
  bw_put(&w, 0u, 2); bw_put(&w, 0u, 4); bw_put(&w, 2u, 4);
  for (int i = 0; i < 15; ++i) {
    /* zigzag(+1) = 2 -> q=0 (1), r=2 (10) */
    bw_put(&w, 1u, 1); bw_put(&w, 2u, 2);
  }
  return finish_frame(&w, fs);
}

static int16_t rd16(const uint8_t *p) {
  return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int main(void) {
  struct capy_audio_allocator al = { test_alloc, test_free, NULL };
  struct capy_audio_limits lim;
  struct capy_audio_metadata meta;
  struct capy_audio_pcm pcm;
  enum capy_audio_container cont;
  uint8_t buf[512];
  size_t n;

  capy_audio_default_limits(&lim);
  CHECK(capy_flac_codec_supported() == 1);
  CHECK(capy_audio_codec_supported("flac") == 1);
  CHECK((capy_audio_codec_features() & CAPY_AUDIO_FEATURE_FLAC_DECODE) != 0u);

  /* 1. CONSTANT + VERBATIM (known length + unknown total_samples=0) */
  n = build_flac_const_verbatim(buf, sizeof(buf), 0);
  CHECK(capy_audio_detect_memory(buf, n, &cont) == CAPY_AUDIO_OK);
  CHECK(cont == CAPY_AUDIO_CONTAINER_FLAC);
  CHECK(capy_audio_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_OK);
  CHECK(meta.sample_rate == 48000u && meta.channels == 2u && meta.frame_count == 16u);
  CHECK(capy_audio_decode_memory_limited(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_OK);
  for (int i = 0; i < 16; ++i) {
    CHECK(rd16(pcm.samples + i * 4) == 1234);
    CHECK(rd16(pcm.samples + i * 4 + 2) == -i);
  }
  capy_audio_pcm_free(&pcm);

  /* Unknown total_samples=0 dynamic grow path */
  n = build_flac_const_verbatim(buf, sizeof(buf), 1);
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_OK);
  CHECK(pcm.metadata.frame_count == 16u && rd16(pcm.samples) == 1234);
  capy_audio_pcm_free(&pcm);

  /* 2. Truncation at every prefix + CRC-16 corruption */
  for (size_t cut = 0u; cut < n; ++cut) {
    CHECK(capy_flac_decode_memory(buf, cut, &al, &lim, &pcm) != CAPY_AUDIO_OK);
  }
  buf[n - 1u] ^= 0x55u;
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_ERR_CORRUPT_DATA);

  /* 3. Left/side, right/side, mid/side + wasted bits */
  /* Left/side: L=500, S=200 -> R=300; wasted=2 on L */
  n = build_flac_left_right_mid_side(buf, sizeof(buf), 8u, 500, 200, 2);
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_OK);
  CHECK(rd16(pcm.samples) == 500 && rd16(pcm.samples + 2) == 300);
  capy_audio_pcm_free(&pcm);
  /* Right/side: S=100, R=250 -> L=350 */
  n = build_flac_left_right_mid_side(buf, sizeof(buf), 9u, 100, 250, 0);
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_OK);
  CHECK(rd16(pcm.samples) == 350 && rd16(pcm.samples + 2) == 250);
  capy_audio_pcm_free(&pcm);
  /* Mid/side: M=100, S=3 -> odd side: mid=201, L=(201+3)>>1=102, R=(201-3)>>1=99 */
  n = build_flac_left_right_mid_side(buf, sizeof(buf), 10u, 100, 3, 0);
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_OK);
  CHECK(rd16(pcm.samples) == 102 && rd16(pcm.samples + 2) == 99);
  capy_audio_pcm_free(&pcm);

  /* 4. FIXED order 1 + Rice residual */
  n = build_flac_fixed_rice(buf, sizeof(buf));
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_OK);
  for (int i = 0; i < 16; ++i) CHECK(rd16(pcm.samples + i * 2) == 100 + i);
  capy_audio_pcm_free(&pcm);

  /* 5. CRC-8 corruption + resource limit rejection */
  buf[50] ^= 0x01u;
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_ERR_CORRUPT_DATA);
  lim.max_frames = 4u;
  n = build_flac_fixed_rice(buf, sizeof(buf));
  CHECK(capy_flac_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_ERR_RESOURCE_LIMIT);

  printf("[test_flac_decode] failures=%d\n", failures);
  return failures ? 1 : 0;
}

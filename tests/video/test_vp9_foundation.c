/*
 * Unit, negative, truncation, and fuzz tests for freestanding VP9 Profile 0-3
 * boolean range decoder (vp9_bool.c) and frame header parser (vp9_header.c).
 * Note: VP9 full frame decode is NOT claimed yet (canPlayType stays 0).
 */
#include "capy_video.h"
#include "vp9_bool.h"
#include "vp9_header.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(expr)                                                            \
  do {                                                                         \
    if (!(expr)) {                                                             \
      fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);                  \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

struct bw { uint8_t *b; size_t cap, bit; };
static void bw_u(struct bw *w, uint32_t v, unsigned n) {
  for (int i = (int)n - 1; i >= 0; --i) {
    size_t bi = w->bit >> 3;
    if (bi >= w->cap) return;
    if ((w->bit & 7u) == 0u) w->b[bi] = 0u;
    w->b[bi] |= (uint8_t)(((v >> i) & 1u) << (7u - (w->bit & 7u)));
    w->bit++;
  }
}

static size_t build_vp9_keyframe(uint8_t *buf, size_t cap, uint8_t profile,
                                 uint32_t w, uint32_t h, uint16_t chdr_sz,
                                 int use_10bit) {
  struct bw bw = { buf, cap, 0u };
  bw_u(&bw, 2u, 2u);                 /* frame_marker */
  bw_u(&bw, profile & 1u, 1u);       /* profile_low_bit */
  bw_u(&bw, (profile >> 1) & 1u, 1u);/* profile_high_bit */
  if (profile == 3u) bw_u(&bw, 0u, 1u);
  bw_u(&bw, 0u, 1u);                 /* show_existing_frame */
  bw_u(&bw, 0u, 1u);                 /* frame_type = KEY_FRAME */
  bw_u(&bw, 1u, 1u);                 /* show_frame */
  bw_u(&bw, 0u, 1u);                 /* error_resilient_mode */
  bw_u(&bw, 0x498342u, 24u);         /* frame_sync_code */
  if (profile >= 2u) bw_u(&bw, use_10bit ? 0u : 1u, 1u);
  bw_u(&bw, 1u, 3u);                 /* color_space = BT_601 */
  bw_u(&bw, 0u, 1u);                 /* full_range = limited */
  if (profile == 1u || profile == 3u) {
    bw_u(&bw, 0u, 1u);               /* subsampling_x = 0 (4:4:4) */
    bw_u(&bw, 0u, 1u);               /* subsampling_y = 0 */
    bw_u(&bw, 0u, 1u);               /* reserved = 0 */
  }
  bw_u(&bw, w - 1u, 16u);
  bw_u(&bw, h - 1u, 16u);
  bw_u(&bw, 0u, 1u);                 /* render_and_frame_size_different */
  bw_u(&bw, 0u, 1u);                 /* refresh_frame_context */
  bw_u(&bw, 1u, 1u);                 /* frame_parallel_decoding_mode */
  bw_u(&bw, 0u, 2u);                 /* frame_context_idx */
  bw_u(&bw, 20u, 6u);                /* loop_filter_level */
  bw_u(&bw, 2u, 3u);                 /* loop_filter_sharpness */
  bw_u(&bw, 0u, 1u);                 /* loop_filter_delta_enabled */
  bw_u(&bw, 80u, 8u);                /* base_q_idx */
  bw_u(&bw, 0u, 1u);                 /* delta_q_y_dc */
  bw_u(&bw, 0u, 1u);                 /* delta_q_uv_dc */
  bw_u(&bw, 0u, 1u);                 /* delta_q_uv_ac */
  bw_u(&bw, 0u, 1u);                 /* seg_enabled */
  bw_u(&bw, 0u, 1u);                 /* tile_rows_log2 */
  bw_u(&bw, chdr_sz, 16u);           /* header_size_in_bytes */
  size_t hdr_bytes = (bw.bit + 7u) >> 3;
  if (hdr_bytes + chdr_sz <= cap) memset(buf + hdr_bytes, 0, chdr_sz);
  return hdr_bytes + chdr_sz;
}

int main(void) {
  struct vp9_bool_dec bd;
  struct vp9_uncompressed_header uh;
  struct vp9_compressed_header ch;
  struct vp9_superframe_info sf;
  uint8_t buf[256];

  /* 1. VP9 capability honesty invariant (gated behind CAPYOS_HAVE_CAPYCODECS_VP9) */
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  CHECK(capy_video_codec_supported("vp9") == 1);
  CHECK(capy_video_codec_supported("vp09.00.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.01.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.02.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.12") == 1);
  CHECK(capy_video_codec_supported("vp09.04.10.08") == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp9\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.00.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.02.10.10\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.10\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.01.10.08\"", NULL) == 2);
#else
  CHECK(capy_video_codec_supported("vp9") == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp9\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08\"", NULL) == 0);
#endif

  /* 2. Boolean range decoder bounds, literals, signed, uniform, marker, tree */
  {
    const uint8_t z[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(vp9_bool_init(&bd, NULL, 0u) == -1);
    CHECK(vp9_bool_error(&bd) == 1);
    CHECK(vp9_bool_init(&bd, z, sizeof(z)) == 0);
    CHECK(vp9_bool_check_marker(&bd) == 0);
    CHECK(vp9_bool_read_bit(&bd) == 0);
    CHECK(vp9_bool_read_literal(&bd, 5) == 0u);
    CHECK(vp9_bool_read_signed(&bd, 4) == 0);
    CHECK(vp9_bool_read_uniform(&bd, 5u) == 0u);
    CHECK(vp9_bool_error(&bd) == 0);

    static const uint8_t ff[4] = {0xFFu, 0xFFu, 0xFFu, 0xFFu};
    CHECK(vp9_bool_init(&bd, ff, sizeof(ff)) == 0);
    CHECK(vp9_bool_check_marker(&bd) == -1);
    CHECK(vp9_bool_error(&bd) == 1);

    /* Literal/signed/over-read safety */
    CHECK(vp9_bool_init(&bd, z, 1u) == 0);
    CHECK(vp9_bool_read_literal(&bd, 33) == 0u);
    CHECK(vp9_bool_error(&bd) == 1);

    /* Tree decode */
    static const int8_t tree[4] = { -1, 2, -2, -3 };
    static const uint8_t probs[2] = { 255u, 1u };
    const uint8_t pat[4] = { 0x80u, 0u, 0u, 0u };
    CHECK(vp9_bool_init(&bd, pat, sizeof(pat)) == 0);
    int sym = vp9_bool_read_tree(&bd, tree, probs, 0);
    CHECK(!vp9_bool_error(&bd) && sym >= 1 && sym <= 3);

    /* Exhaustion triggers error rather than UB */
    CHECK(vp9_bool_init(&bd, z, 1u) == 0);
    for (int i = 0; i < 32; ++i) (void)vp9_bool_read_bit(&bd);
    CHECK(vp9_bool_error(&bd) == 1);
  }

  /* 3. Uncompressed + compressed headers across Profiles 0, 1, 2, 3 */
  for (uint8_t prof = 0u; prof < 4u; ++prof) {
    size_t n = build_vp9_keyframe(buf, sizeof(buf), prof, 320u, 180u, 8u, 1);
    CHECK(vp9_parse_uncompressed_header(buf, n, NULL, NULL, &uh) == CAPY_VIDEO_OK);
    CHECK(uh.profile == prof && uh.is_keyframe == 1 && uh.show_frame == 1);
    CHECK(uh.width == 320u && uh.height == 180u);
    CHECK(uh.bit_depth == (prof >= 2u ? 10u : 8u));
    CHECK(uh.loop_filter_level == 20u && uh.loop_filter_sharpness == 2u);
    CHECK(uh.base_q_idx == 80u && uh.lossless == 0);
    CHECK(uh.compressed_header_size == 8u);
    CHECK(vp9_parse_compressed_header(buf, n, &uh, &ch) == CAPY_VIDEO_OK);
    CHECK(ch.tx_mode == VP9_ONLY_4X4 && ch.bytes_consumed <= 8u);

    /* Truncation at every prefix must fail closed */
    for (size_t cut = 0u; cut < n; ++cut) {
      CHECK(vp9_parse_uncompressed_header(buf, cut, NULL, NULL, &uh) != CAPY_VIDEO_OK);
    }
  }

  /* 4. Bad marker / bad sync code */
  buf[0] &= 0x3Fu;
  CHECK(vp9_parse_uncompressed_header(buf, 32u, NULL, NULL, &uh) == CAPY_VIDEO_ERR_CORRUPT_DATA);
  {
    size_t n = build_vp9_keyframe(buf, sizeof(buf), 0u, 320u, 180u, 8u, 0);
    buf[1] ^= 0xFFu;
    CHECK(vp9_parse_uncompressed_header(buf, n, NULL, NULL, &uh) == CAPY_VIDEO_ERR_CORRUPT_DATA);
  }

  /* 5. Superframe index parsing (valid 2-frame + malformed) */
  {
    static const uint8_t sf_ok[] = {
      0xAA, 0xBB, 0xCC,       /* frame 0: 3 bytes */
      0xDD, 0xEE,             /* frame 1: 2 bytes */
      0xC1, 0x03, 0x02, 0xC1  /* marker: 1 byte/sz, 2 frames */
    };
    CHECK(vp9_parse_superframe_index(sf_ok, sizeof(sf_ok), &sf) == CAPY_VIDEO_OK);
    CHECK(sf.is_superframe == 1 && sf.frame_count == 2u);
    CHECK(sf.offsets[0] == 0u && sf.sizes[0] == 3u);
    CHECK(sf.offsets[1] == 3u && sf.sizes[1] == 2u);

    static const uint8_t sf_bad[] = { 0xAA, 0xC1, 0x05, 0x02, 0xC1 };
    CHECK(vp9_parse_superframe_index(sf_bad, sizeof(sf_bad), &sf) == CAPY_VIDEO_ERR_CORRUPT_DATA);
  }

  /* 6. Lightweight deterministic fuzz on header parser */
  {
    uint32_t s = 0x12345678u;
    for (int it = 0; it < 2000; ++it) {
      size_t flen = (size_t)(it % 64);
      for (size_t j = 0u; j < flen; ++j) {
        s = s * 1664525u + 1013904223u;
        buf[j] = (uint8_t)(s >> 24);
      }
      if (vp9_parse_uncompressed_header(buf, flen, NULL, NULL, &uh) == CAPY_VIDEO_OK &&
          !uh.show_existing_frame) {
        (void)vp9_parse_compressed_header(buf, flen, &uh, &ch);
      }
      (void)vp9_parse_superframe_index(buf, flen, &sf);
    }
  }

  printf("[test_vp9_foundation] failures=%d\n", failures);
  return failures ? 1 : 0;
}

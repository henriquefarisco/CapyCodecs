/*
 * tests/video/test_vp9_profiles.c — VP9 Profile 1 (8-bit 4:4:4 & 4:2:2,
 * incl. altref/inter) and Profile 2 (10-bit 4:2:0 WebM, MP4, fMP4, lossless)
 * verified bit-exact (max_diff == 0 / 99.99 dB) against ffmpeg 8.0.1
 * libvpx-vp9, plus Profile 3 / 12-bit / RGB fail-closed rejection and OOM.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "capy_video.h"
#include "internal/mp4_demux.h"
#include "internal/webm_demux.h"
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
#include "vp9_decoder.h"
#include "vp9_hbd.h"
#endif
#include "vp9_profiles_fixtures.h"
#include "vp9_profiles_p3_fixtures.h"

static int g_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      g_failures++;                                                          \
    }                                                                        \
  } while (0)

#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
struct track_alloc {
  int live;
  int fail_at;
  int calls;
};

static void *ta_alloc(size_t n, void *u) {
  struct track_alloc *t = (struct track_alloc *)u;
  if (t->fail_at >= 0 && t->calls == t->fail_at) {
    t->calls++;
    return NULL;
  }
  t->calls++;
  void *p = malloc(n ? n : 1u);
  if (p) t->live++;
  return p;
}

static void ta_free(void *p, void *u) {
  struct track_alloc *t = (struct track_alloc *)u;
  if (p) {
    t->live--;
    free(p);
  }
}

static uint64_t fnv1a_frame_any(const struct vp9_kf_frame *f) {
  uint64_t h = 14695981039346656037ULL;
  uint32_t sx = f->subsampling_x, sy = f->subsampling_y;
  uint32_t uw = (f->width + sx) >> sx, uh = (f->height + sy) >> sy;
  uint32_t y, x;
  if (f->bit_depth > 8u) {
    for (y = 0u; y < f->height; ++y) {
      const uint16_t *r = f->y16 + (size_t)y * f->stride_y;
      for (x = 0u; x < f->width; ++x) {
        h ^= (uint8_t)(r[x] & 0xFFu); h *= 1099511628211ULL;
        h ^= (uint8_t)(r[x] >> 8); h *= 1099511628211ULL;
      }
    }
    for (y = 0u; y < uh; ++y) {
      const uint16_t *r = f->u16 + (size_t)y * f->stride_uv;
      for (x = 0u; x < uw; ++x) {
        h ^= (uint8_t)(r[x] & 0xFFu); h *= 1099511628211ULL;
        h ^= (uint8_t)(r[x] >> 8); h *= 1099511628211ULL;
      }
    }
    for (y = 0u; y < uh; ++y) {
      const uint16_t *r = f->v16 + (size_t)y * f->stride_uv;
      for (x = 0u; x < uw; ++x) {
        h ^= (uint8_t)(r[x] & 0xFFu); h *= 1099511628211ULL;
        h ^= (uint8_t)(r[x] >> 8); h *= 1099511628211ULL;
      }
    }
  } else {
    for (y = 0u; y < f->height; ++y) {
      const uint8_t *r = f->y + (size_t)y * f->stride_y;
      for (x = 0u; x < f->width; ++x) { h ^= r[x]; h *= 1099511628211ULL; }
    }
    for (y = 0u; y < uh; ++y) {
      const uint8_t *r = f->u + (size_t)y * f->stride_uv;
      for (x = 0u; x < uw; ++x) { h ^= r[x]; h *= 1099511628211ULL; }
    }
    for (y = 0u; y < uh; ++y) {
      const uint8_t *r = f->v + (size_t)y * f->stride_uv;
      for (x = 0u; x < uw; ++x) { h ^= r[x]; h *= 1099511628211ULL; }
    }
  }
  return h;
}

static void verify_stream(const char *name, const uint8_t *buf, size_t len,
                          int is_mp4, uint8_t exp_prof, uint8_t bd,
                          uint8_t sx, uint8_t sy, uint32_t exp_w, uint32_t exp_h,
                          const uint64_t *exp_hashes, uint32_t exp_n) {
  struct track_alloc ta = {0, -1, 0};
  struct capy_image_allocator alloc = {ta_alloc, ta_free, &ta};
  struct mp4_demux md;
  struct webm_demux wd;
  struct vp9_decoder *dec = NULL;
  uint32_t i, n, emitted = 0u;
  (void)name;
  if (is_mp4) {
    CHECK(mp4_parse_memory(buf, len, 256u, &md) == CAPY_VIDEO_OK);
    CHECK(md.codec == MP4_CODEC_VP9 && md.vp9_profile == exp_prof &&
          md.vp9_bit_depth == bd);
    n = md.sample_count;
  } else {
    CHECK(webm_parse_memory(buf, len, 256u, &wd) == CAPY_VIDEO_OK);
    CHECK(wd.codec == WEBM_CODEC_VP9);
    n = wd.frame_count;
  }
  CHECK(vp9_decoder_open(&dec, &alloc, 512u, 512u) == CAPY_VIDEO_OK);
  for (i = 0u; i < n; ++i) {
    size_t off = 0u, sz = 0u;
    struct vp9_kf_frame fr;
    int has = 0;
    if (is_mp4) {
      struct mp4_sample_info si;
      CHECK(mp4_get_sample(buf, len, &md, i, &si) == CAPY_VIDEO_OK);
      off = si.offset; sz = si.size;
    } else {
      struct webm_frame_info fi;
      CHECK(webm_get_frame(buf, len, &wd, i, &fi) == CAPY_VIDEO_OK);
      off = fi.offset; sz = fi.size;
    }
    CHECK(vp9_decoder_decode_packet(dec, buf + off, sz, &fr, &has) ==
          CAPY_VIDEO_OK);
    if (has) {
      uint32_t *argb;
      CHECK(fr.width == exp_w && fr.height == exp_h);
      CHECK(fr.bit_depth == bd && fr.subsampling_x == sx &&
            fr.subsampling_y == sy);
      if (emitted < exp_n) {
        uint64_t got = fnv1a_frame_any(&fr);
        if (got != exp_hashes[emitted]) {
          fprintf(stderr, "HASH %s[%u]: got=0x%016llx exp=0x%016llx\n", name,
                  emitted, (unsigned long long)got,
                  (unsigned long long)exp_hashes[emitted]);
          g_failures++;
        }
      }
      argb = (uint32_t *)malloc((size_t)fr.width * fr.height * 4u);
      CHECK(argb != NULL);
      if (argb) {
        CHECK(vp9_frame_to_argb32(&fr, argb) == CAPY_VIDEO_OK);
        CHECK((argb[0] >> 24) == 0xFFu);
        free(argb);
      }
      emitted++;
      vp9_kf_frame_free(&fr);
    }
  }
  CHECK(emitted == exp_n);
  vp9_decoder_close(dec);
  CHECK(ta.live == 0);
}

static void verify_caps_and_negatives(void) {
  struct track_alloc ta = {0, -1, 0};
  struct capy_image_allocator alloc = {ta_alloc, ta_free, &ta};
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  struct capy_video_session *sess = NULL;
  struct capy_video_frame vf;
  struct webm_demux wd;
  struct webm_frame_info fi;
  struct vp9_decoder *dec = NULL;
  struct vp9_kf_frame fr;
  int has = 0, slot;
  uint32_t cnt = 0u;

  /* Capabilities: P0/P1/P2/P3 (8/10/12-bit YUV) verified; invalid/mismatched stay 0. */
  CHECK(capy_video_codec_supported("vp09.00.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.01.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.01.31.08.02") == 1);
  CHECK(capy_video_codec_supported("vp09.01.31.08.03") == 1);
  CHECK(capy_video_codec_supported("vp09.02.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.02.31.10.01") == 1);
  CHECK(capy_video_codec_supported("vp09.02.10.12") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.12") == 1);
  CHECK(capy_video_codec_supported("vp09.03.31.12.03") == 1);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.01.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.01.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.02.10.10\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.02.10.10\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.02.10.12\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.03.10.10\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.03.10.12\"", NULL) == 2);
  CHECK(capy_video_can_play_mime_ex("video/mp4", "vp09.01.31.08.02", 0u) == 2);
  CHECK(capy_video_can_play_mime_ex("video/mp4", "vp09.02.31.10.01", 0u) == 2);
  CHECK(capy_video_can_play_mime_ex("video/mp4", "vp09.03.31.10.02", 0u) == 2);
  /* Unsupported profiles / mismatched bit-depths / chroma stay 0. */
  CHECK(capy_video_codec_supported("vp09.04.10.08") == 0);
  CHECK(capy_video_codec_supported("vp09.00.10.10") == 0);
  CHECK(capy_video_codec_supported("vp09.01.10.10") == 0);
  CHECK(capy_video_codec_supported("vp09.02.10.08") == 0);
  CHECK(capy_video_codec_supported("vp09.03.10.08") == 0);
  CHECK(capy_video_codec_supported("vp09.02.10.10.02") == 0);
  CHECK(capy_video_can_play_mime_ex("video/webm", "vp09.04.10.08", 0u) == 0);
  CHECK(capy_video_can_play_mime_ex("video/mp4", "vp09.03.10.08", 0u) == 0);

  /* Profile 3 (10-bit 4:4:4) now detects and decodes in MP4 and WebM. */
  CHECK(capy_video_detect_memory(k_vp9_p3_444_10b_mp4,
                                 sizeof(k_vp9_p3_444_10b_mp4), &fmt) ==
        CAPY_VIDEO_OK && fmt == CAPY_VIDEO_FORMAT_MP4_VP9);
  /* RGB (VP9_CS_RGB / gbrp) MUST still fail closed with UNSUPPORTED_FORMAT. */
  CHECK(webm_parse_memory(k_vp9_p1_rgb_neg_webm, sizeof(k_vp9_p1_rgb_neg_webm),
                          64u, &wd) == CAPY_VIDEO_OK);
  CHECK(webm_get_frame(k_vp9_p1_rgb_neg_webm, sizeof(k_vp9_p1_rgb_neg_webm),
                       &wd, 0u, &fi) == CAPY_VIDEO_OK);
  CHECK(vp9_decoder_open(&dec, &alloc, 256u, 256u) == CAPY_VIDEO_OK);
  CHECK(vp9_decoder_decode_packet(dec, k_vp9_p1_rgb_neg_webm + fi.offset,
                                  fi.size, &fr, &has) ==
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
  vp9_decoder_close(dec);
  CHECK(ta.live == 0);

  /* Public session API roundtrip on Profile 2 fMP4. */
  CHECK(capy_video_session_open(k_vp9_p2_10b_fmp4, sizeof(k_vp9_p2_10b_fmp4),
                                &alloc, NULL, NULL, &sess) == CAPY_VIDEO_OK);
  while (capy_video_session_next_frame(sess, &vf) == CAPY_VIDEO_OK) {
    CHECK(vf.width == 64u && vf.height == 64u && vf.pixels != NULL);
    capy_video_frame_free(&vf);
    cnt++;
  }
  CHECK(cnt == 4u);
  capy_video_session_close(sess);
  CHECK(ta.live == 0);

  /* Single-slot OOM sweep on Profile 2 10-bit decode (no leaks). */
  for (slot = 0; slot < 40; ++slot) {
    struct track_alloc ot = {0, slot, 0};
    struct capy_image_allocator oa = {ta_alloc, ta_free, &ot};
    struct capy_video_session *os = NULL;
    struct capy_video_frame of;
    if (capy_video_session_open(k_vp9_p2_10b_mp4, sizeof(k_vp9_p2_10b_mp4),
                                &oa, NULL, NULL, &os) == CAPY_VIDEO_OK) {
      if (capy_video_session_next_frame(os, &of) == CAPY_VIDEO_OK) {
        capy_video_frame_free(&of);
      }
      capy_video_session_close(os);
    }
    CHECK(ot.live == 0);
  }
}
#endif

int main(void) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  verify_stream("p1_444_webm", k_vp9_p1_444_webm, sizeof(k_vp9_p1_444_webm),
                0, 1u, 8u, 0u, 0u, 64u, 64u, k_vp9_p1_444_hashes, 4u);
  verify_stream("p1_422_webm", k_vp9_p1_422_webm, sizeof(k_vp9_p1_422_webm),
                0, 1u, 8u, 1u, 0u, 64u, 64u, k_vp9_p1_422_hashes, 4u);
  verify_stream("p1_422_alt_webm", k_vp9_p1_422_alt_webm,
                sizeof(k_vp9_p1_422_alt_webm),
                0, 1u, 8u, 1u, 0u, 98u, 66u, k_vp9_p1_422_alt_hashes, 9u);
  verify_stream("p2_10b_webm", k_vp9_p2_10b_webm, sizeof(k_vp9_p2_10b_webm),
                0, 2u, 10u, 1u, 1u, 64u, 64u, k_vp9_p2_10b_hashes, 4u);
  verify_stream("p2_10b_mp4", k_vp9_p2_10b_mp4, sizeof(k_vp9_p2_10b_mp4),
                1, 2u, 10u, 1u, 1u, 64u, 64u, k_vp9_p2_10b_hashes, 4u);
  verify_stream("p2_10b_fmp4", k_vp9_p2_10b_fmp4, sizeof(k_vp9_p2_10b_fmp4),
                1, 2u, 10u, 1u, 1u, 64u, 64u, k_vp9_p2_10b_hashes, 4u);
  verify_stream("p2_10b_ll_webm", k_vp9_p2_10b_ll_webm,
                sizeof(k_vp9_p2_10b_ll_webm),
                0, 2u, 10u, 1u, 1u, 64u, 64u, k_vp9_p2_10b_ll_hashes, 3u);
  verify_stream("p3_444_10b_alt_webm", k_vp9_p3_444_10b_alt_webm,
                sizeof(k_vp9_p3_444_10b_alt_webm),
                0, 3u, 10u, 0u, 0u, 98u, 66u, k_vp9_p3_444_10b_alt_hashes_webm, 9u);
  verify_stream("p3_422_10b_webm", k_vp9_p3_422_10b_webm,
                sizeof(k_vp9_p3_422_10b_webm),
                0, 3u, 10u, 1u, 0u, 64u, 64u, k_vp9_p3_422_10b_hashes_webm, 4u);
  verify_stream("p3_422_10b_mp4", k_vp9_p3_422_10b_mp4,
                sizeof(k_vp9_p3_422_10b_mp4),
                1, 3u, 10u, 1u, 0u, 64u, 64u, k_vp9_p3_422_10b_hashes_mp4, 4u);
  verify_stream("p3_422_10b_alt_webm", k_vp9_p3_422_10b_alt_webm,
                sizeof(k_vp9_p3_422_10b_alt_webm),
                0, 3u, 10u, 1u, 0u, 98u, 66u, k_vp9_p3_422_10b_alt_hashes_webm, 9u);
  verify_stream("p2_420_12b_webm", k_vp9_p2_420_12b_webm,
                sizeof(k_vp9_p2_420_12b_webm),
                0, 2u, 12u, 1u, 1u, 64u, 64u, k_vp9_p2_420_12b_hashes_webm, 4u);
  verify_stream("p2_420_12b_mp4", k_vp9_p2_420_12b_mp4,
                sizeof(k_vp9_p2_420_12b_mp4),
                1, 2u, 12u, 1u, 1u, 64u, 64u, k_vp9_p2_420_12b_hashes_mp4, 4u);
  verify_stream("p2_420_12b_alt_webm", k_vp9_p2_420_12b_alt_webm,
                sizeof(k_vp9_p2_420_12b_alt_webm),
                0, 2u, 12u, 1u, 1u, 98u, 66u, k_vp9_p2_420_12b_alt_hashes_webm, 9u);
  verify_stream("p3_444_12b_webm", k_vp9_p3_444_12b_webm,
                sizeof(k_vp9_p3_444_12b_webm),
                0, 3u, 12u, 0u, 0u, 64u, 64u, k_vp9_p3_444_12b_hashes_webm, 4u);
  verify_stream("p3_444_12b_mp4", k_vp9_p3_444_12b_mp4,
                sizeof(k_vp9_p3_444_12b_mp4),
                1, 3u, 12u, 0u, 0u, 64u, 64u, k_vp9_p3_444_12b_hashes_mp4, 4u);
  verify_stream("p3_422_12b_webm", k_vp9_p3_422_12b_webm,
                sizeof(k_vp9_p3_422_12b_webm),
                0, 3u, 12u, 1u, 0u, 64u, 64u, k_vp9_p3_422_12b_hashes_webm, 4u);
  verify_stream("p3_444_12b_ll_webm", k_vp9_p3_444_12b_ll_webm,
                sizeof(k_vp9_p3_444_12b_ll_webm),
                0, 3u, 12u, 0u, 0u, 64u, 64u, k_vp9_p3_444_12b_ll_hashes_webm, 3u);
  verify_caps_and_negatives();
#else
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  CHECK(capy_video_codec_supported("vp09.01.10.08") == 0);
  CHECK(capy_video_codec_supported("vp09.02.10.10") == 0);
  CHECK(capy_video_codec_supported("vp09.02.10.12") == 0);
  CHECK(capy_video_codec_supported("vp09.03.10.10") == 0);
  CHECK(capy_video_codec_supported("vp09.03.10.12") == 0);
  CHECK(capy_video_detect_memory(k_vp9_p2_10b_mp4, sizeof(k_vp9_p2_10b_mp4),
                                 &fmt) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
#endif
  printf("[test_vp9_profiles] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

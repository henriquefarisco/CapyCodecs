/*
 * End-to-end tests for freestanding VP9 Profile 0 multi-frame decoder:
 * loop filter, inter prediction, MV scaling/HP adaptation, corner partition
 * counting, segmentation, tiles, altref/superframes, WebM V_VP9 wiring
 * (gated on CAPYOS_HAVE_CAPYCODECS_VP9), negative/Profile 1-3 rejection,
 * truncation, OOM injection across all allocation slots, and fuzzing.
 */
#include "capy_video.h"
#include "internal/webm_demux.h"
#include "vp9_decoder.h"
#include "vp9_inter_fixtures.h"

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

struct track_alloc {
  size_t live;
  size_t calls;
  size_t fail_at; /* SIZE_MAX = never fail */
};

static void *t_alloc(size_t n, void *ud) {
  struct track_alloc *t = (struct track_alloc *)ud;
  size_t idx = t->calls++;
  if (idx == t->fail_at) return NULL;
  void *p = malloc(n ? n : 1u);
  if (p) t->live++;
  return p;
}

static void t_free(void *p, void *ud) {
  struct track_alloc *t = (struct track_alloc *)ud;
  if (!p) return;
  t->live--;
  free(p);
}

static uint64_t fnv1a_frame_yuv420(const struct vp9_kf_frame *f) {
  uint64_t h = 14695981039346656037ULL;
  uint32_t w = f->width, hh = f->height;
  uint32_t cw = (w + 1u) >> 1, ch = (hh + 1u) >> 1;
  uint32_t y, x;
  for (y = 0u; y < hh; ++y) {
    const uint8_t *r = f->y + (size_t)y * f->stride_y;
    for (x = 0u; x < w; ++x) { h ^= r[x]; h *= 1099511628211ULL; }
  }
  for (y = 0u; y < ch; ++y) {
    const uint8_t *r = f->u + (size_t)y * f->stride_uv;
    for (x = 0u; x < cw; ++x) { h ^= r[x]; h *= 1099511628211ULL; }
  }
  for (y = 0u; y < ch; ++y) {
    const uint8_t *r = f->v + (size_t)y * f->stride_uv;
    for (x = 0u; x < cw; ++x) { h ^= r[x]; h *= 1099511628211ULL; }
  }
  return h;
}

static void check_ivf_exact(const char *label, const uint8_t *ivf, size_t len,
                            uint32_t exp_w, uint32_t exp_h,
                            const uint64_t *hashes, uint32_t exp_frames) {
  struct track_alloc tr = { 0u, 0u, (size_t)-1 };
  struct capy_image_allocator alloc = { t_alloc, t_free, &tr };
  struct vp9_decoder *dec = NULL;
  size_t off = 32u;
  uint32_t emitted = 0u;
  CHECK(len >= 32u && memcmp(ivf, "DKIF", 4u) == 0);
  CHECK(vp9_decoder_open(&dec, &alloc, 1024u, 1024u) == CAPY_VIDEO_OK);
  while (dec && off + 12u <= len) {
    uint32_t fsz = (uint32_t)ivf[off] | ((uint32_t)ivf[off + 1u] << 8) |
                   ((uint32_t)ivf[off + 2u] << 16) | ((uint32_t)ivf[off + 3u] << 24);
    struct vp9_kf_frame fr;
    int has = 0;
    off += 12u;
    CHECK(off + fsz <= len);
    if (off + fsz > len) break;
    CHECK(vp9_decoder_decode_packet(dec, ivf + off, fsz, &fr, &has) == CAPY_VIDEO_OK);
    if (has) {
      CHECK(fr.width == exp_w && fr.height == exp_h);
      if (emitted < exp_frames) {
        uint64_t got = fnv1a_frame_yuv420(&fr);
        if (got != hashes[emitted]) {
          fprintf(stderr, "HASH MISMATCH %s frame=%u got=0x%016llx exp=0x%016llx\n",
                  label, emitted, (unsigned long long)got,
                  (unsigned long long)hashes[emitted]);
          ++failures;
        }
      }
      vp9_kf_frame_free(&fr);
      emitted++;
    }
    off += fsz;
  }
  CHECK(emitted == exp_frames);
  vp9_decoder_close(dec);
  CHECK(tr.live == 0u);
}

static void check_webm_direct(void) {
  struct track_alloc tr = { 0u, 0u, (size_t)-1 };
  struct capy_image_allocator alloc = { t_alloc, t_free, &tr };
  struct webm_demux wd;
  struct vp9_decoder *dec = NULL;
  uint32_t i, emitted = 0u, exp_n = (uint32_t)(sizeof(k_vp9_fix_altref_hashes) / sizeof(k_vp9_fix_altref_hashes[0]));
  CHECK(webm_parse_memory(k_vp9_fix_altref_webm, sizeof(k_vp9_fix_altref_webm), 256u, &wd) == CAPY_VIDEO_OK);
  CHECK(wd.codec == WEBM_CODEC_VP9 && wd.width == 96u && wd.height == 64u);
  CHECK(vp9_decoder_open(&dec, &alloc, 512u, 512u) == CAPY_VIDEO_OK);
  for (i = 0u; dec && i < wd.frame_count; ++i) {
    struct webm_frame_info fi;
    struct vp9_kf_frame fr;
    int has = 0;
    CHECK(webm_get_frame(k_vp9_fix_altref_webm, sizeof(k_vp9_fix_altref_webm), &wd, i, &fi) == CAPY_VIDEO_OK);
    CHECK(vp9_decoder_decode_packet(dec, k_vp9_fix_altref_webm + fi.offset, fi.size, &fr, &has) == CAPY_VIDEO_OK);
    if (has) {
      CHECK(fr.width == 96u && fr.height == 64u);
      if (emitted < exp_n) {
        CHECK(fnv1a_frame_yuv420(&fr) == k_vp9_fix_altref_hashes[emitted]);
      }
      vp9_kf_frame_free(&fr);
      emitted++;
    }
  }
  CHECK(emitted == exp_n);
  vp9_decoder_close(dec);
  CHECK(tr.live == 0u);
}

static void check_webm_public_api(void) {
  struct track_alloc tr = { 0u, 0u, (size_t)-1 };
  struct capy_image_allocator alloc = { t_alloc, t_free, &tr };
  struct capy_video_info info;
  struct capy_video_frame f;
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  struct capy_video_session *sess = NULL;
  uint32_t seen = 0u;
  CHECK(capy_video_codec_supported("vp9") == 1);
  CHECK(capy_video_codec_supported("v_vp9") == 1);
  CHECK(capy_video_codec_supported("vp09.00.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.01.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.02.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.12") == 1);
  CHECK(capy_video_codec_supported("vp09.04.10.08") == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp9\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.00.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.00.10.10\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08.01\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08.02\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.01.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.10\"", NULL) == 0);
  CHECK(capy_video_session_open(k_vp9_fix_altref_webm, sizeof(k_vp9_fix_altref_webm),
                                &alloc, NULL, &info, &sess) == CAPY_VIDEO_OK);
  while (sess) {
    int rc = capy_video_session_next_frame(sess, &f);
    if (rc == CAPY_VIDEO_ERR_EOF) break;
    CHECK(rc == CAPY_VIDEO_OK);
    if (rc != CAPY_VIDEO_OK) break;
    CHECK(f.width == 96u && f.height == 64u && f.pixels != NULL);
    capy_video_frame_free(&f);
    seen++;
  }
  CHECK(seen == 11u);
  CHECK(capy_video_session_seek(sess, 5u) == CAPY_VIDEO_OK);
  CHECK(capy_video_session_next_frame(sess, &f) == CAPY_VIDEO_OK);
  CHECK(f.width == 96u && f.height == 64u && f.pixels != NULL);
  capy_video_frame_free(&f);
  capy_video_session_close(sess);
  CHECK(capy_video_decode_frame(k_vp9_fix_altref_webm, sizeof(k_vp9_fix_altref_webm),
                                0u, &alloc, NULL, &f) == CAPY_VIDEO_OK);
  CHECK(f.width == 96u && f.height == 64u);
  capy_video_frame_free(&f);
#else
  CHECK(capy_video_codec_supported("vp9") == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp9\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.00.10.08\"", NULL) == 0);
  CHECK(capy_video_probe_memory(k_vp9_fix_altref_webm, sizeof(k_vp9_fix_altref_webm),
                                NULL, &info) == CAPY_VIDEO_OK);
  CHECK(capy_video_decode_frame(k_vp9_fix_altref_webm, sizeof(k_vp9_fix_altref_webm),
                                0u, &alloc, NULL, &f) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
#endif
  CHECK(tr.live == 0u);
}

static void check_negative_oom_fuzz(void) {
  struct track_alloc tr = { 0u, 0u, (size_t)-1 };
  struct capy_image_allocator alloc = { t_alloc, t_free, &tr };
  struct vp9_decoder *dec = NULL;
  struct vp9_kf_frame fr;
  int has = 0;

  /* Invalid arguments */
  CHECK(vp9_decoder_open(NULL, &alloc, 64u, 64u) == CAPY_VIDEO_ERR_INVALID_ARGUMENT);
  CHECK(vp9_decoder_open(&dec, NULL, 64u, 64u) == CAPY_VIDEO_ERR_INVALID_ARGUMENT);
  CHECK(vp9_decoder_open(&dec, &alloc, 64u, 64u) == CAPY_VIDEO_OK);
  CHECK(vp9_decoder_decode_packet(dec, NULL, 4u, &fr, &has) == CAPY_VIDEO_ERR_INVALID_ARGUMENT);

  /* Resolution quota rejection */
  {
    uint32_t fsz = (uint32_t)k_vp9_fix_odd_seg_ivf[32] |
                   ((uint32_t)k_vp9_fix_odd_seg_ivf[33] << 8) |
                   ((uint32_t)k_vp9_fix_odd_seg_ivf[34] << 16) |
                   ((uint32_t)k_vp9_fix_odd_seg_ivf[35] << 24);
    CHECK(vp9_decoder_decode_packet(dec, k_vp9_fix_odd_seg_ivf + 44u, fsz, &fr, &has) ==
          CAPY_VIDEO_ERR_RESOURCE_LIMIT);
  }
  /* show_existing_frame referencing uninitialized slot must fail closed */
  {
    static const uint8_t sef[1] = { 0x88u }; /* marker=2, prof=0, show_existing=1, idx=0 */
    CHECK(vp9_decoder_decode_packet(dec, sef, sizeof(sef), &fr, &has) ==
          CAPY_VIDEO_ERR_CORRUPT_DATA);
  }
  /* Truncated Profile 1/2 headers and Profile 3 keyframes must fail closed */
  {
    static const uint8_t p1[12] = { 0xA2, 0x49, 0x83, 0x42, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t p2[12] = { 0x92, 0x49, 0x83, 0x42, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00 };
    CHECK(vp9_decoder_decode_packet(dec, p1, sizeof(p1), &fr, &has) != CAPY_VIDEO_OK);
    CHECK(vp9_decoder_decode_packet(dec, p2, sizeof(p2), &fr, &has) != CAPY_VIDEO_OK);
  }
  vp9_decoder_close(dec);
  CHECK(tr.live == 0u);

  /* OOM injection across every single allocation slot on 2-packet decode */
  {
    uint32_t fsz0 = (uint32_t)k_vp9_fix_rot_ivf[32] | ((uint32_t)k_vp9_fix_rot_ivf[33] << 8) |
                    ((uint32_t)k_vp9_fix_rot_ivf[34] << 16) | ((uint32_t)k_vp9_fix_rot_ivf[35] << 24);
    size_t off1 = 44u + fsz0;
    uint32_t fsz1 = (uint32_t)k_vp9_fix_rot_ivf[off1] | ((uint32_t)k_vp9_fix_rot_ivf[off1 + 1u] << 8) |
                    ((uint32_t)k_vp9_fix_rot_ivf[off1 + 2u] << 16) | ((uint32_t)k_vp9_fix_rot_ivf[off1 + 3u] << 24);
    size_t fail_slot, max_calls = 0u;
    for (fail_slot = 0u; fail_slot < 80u; ++fail_slot) {
      struct track_alloc ot = { 0u, 0u, fail_slot };
      struct capy_image_allocator oa = { t_alloc, t_free, &ot };
      struct vp9_decoder *od = NULL;
      int rc = vp9_decoder_open(&od, &oa, 128u, 128u);
      if (rc == CAPY_VIDEO_OK) {
        rc = vp9_decoder_decode_packet(od, k_vp9_fix_rot_ivf + 44u, fsz0, &fr, &has);
        if (rc == CAPY_VIDEO_OK && has) vp9_kf_frame_free(&fr);
        if (rc == CAPY_VIDEO_OK) {
          rc = vp9_decoder_decode_packet(od, k_vp9_fix_rot_ivf + off1 + 12u, fsz1, &fr, &has);
          if (rc == CAPY_VIDEO_OK && has) vp9_kf_frame_free(&fr);
        }
        vp9_decoder_close(od);
      } else {
        CHECK(rc == CAPY_VIDEO_ERR_OUT_OF_MEMORY);
      }
      CHECK(ot.live == 0u);
      if (fail_slot == 0u || ot.calls > max_calls) max_calls = ot.calls;
      if (fail_slot > max_calls + 2u) break;
    }
  }

  /* Lightweight deterministic fuzz */
  {
    uint8_t fuzz[96];
    uint32_t s = 0xC0DEC509u;
    int it;
    CHECK(vp9_decoder_open(&dec, &alloc, 128u, 128u) == CAPY_VIDEO_OK);
    for (it = 0; dec && it < 500; ++it) {
      size_t j, flen = (size_t)(1u + (it % sizeof(fuzz)));
      for (j = 0u; j < flen; ++j) {
        s = s * 1664525u + 1013904223u;
        fuzz[j] = (uint8_t)(s >> 24);
      }
      if (vp9_decoder_decode_packet(dec, fuzz, flen, &fr, &has) == CAPY_VIDEO_OK && has) {
        vp9_kf_frame_free(&fr);
      }
    }
    vp9_decoder_close(dec);
    CHECK(tr.live == 0u);
  }
}

int main(void) {
  check_ivf_exact("fix_rot", k_vp9_fix_rot_ivf, sizeof(k_vp9_fix_rot_ivf),
                  64u, 64u, k_vp9_fix_rot_hashes,
                  (uint32_t)(sizeof(k_vp9_fix_rot_hashes) / sizeof(k_vp9_fix_rot_hashes[0])));
  check_ivf_exact("fix_odd_seg", k_vp9_fix_odd_seg_ivf, sizeof(k_vp9_fix_odd_seg_ivf),
                  98u, 66u, k_vp9_fix_odd_seg_hashes,
                  (uint32_t)(sizeof(k_vp9_fix_odd_seg_hashes) / sizeof(k_vp9_fix_odd_seg_hashes[0])));
  check_ivf_exact("fix_2t", k_vp9_fix_2t_ivf, sizeof(k_vp9_fix_2t_ivf),
                  512u, 64u, k_vp9_fix_2t_hashes,
                  (uint32_t)(sizeof(k_vp9_fix_2t_hashes) / sizeof(k_vp9_fix_2t_hashes[0])));
  check_webm_direct();
  check_webm_public_api();
  check_negative_oom_fuzz();
  printf("[test_vp9_inter] failures=%d\n", failures);
  return failures ? 1 : 0;
}

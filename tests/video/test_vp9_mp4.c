/*
 * tests/video/test_vp9_mp4.c — Progressive MP4 & fragmented MP4 (MSE) vp09
 * (vpcC) demux + VP9 Profile 0 decode verification against real ffmpeg 8.0.1
 * libvpx-vp9 fixtures (exact YUV420p FNV-1a hashes, incremental mp4_stream,
 * session seek, Profile 1/2/vpcC fail-closed rejection, truncation, and OOM).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_video.h"
#include "internal/mp4_demux.h"
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
#include "vp9_decoder.h"
#endif
#include "vp9_mp4_fixtures.h"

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

static uint64_t fnv1a_frame_yuv420(const struct vp9_kf_frame *f) {
  uint64_t h = 14695981039346656037ULL;
  uint32_t uw = (f->width + 1u) >> 1, uh = (f->height + 1u) >> 1;
  uint32_t y, x;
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
  return h;
}

static void verify_mp4_hashes(const char *name, const uint8_t *buf, size_t len,
                              const uint64_t *exp, uint32_t exp_n,
                              uint32_t exp_w, uint32_t exp_h) {
  struct track_alloc ta = {0, -1, 0};
  struct capy_image_allocator alloc = {ta_alloc, ta_free, &ta};
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  struct mp4_demux md;
  struct vp9_decoder *dec = NULL;
  uint32_t i, emitted = 0u;
  (void)name;
  CHECK(capy_video_detect_memory(buf, len, &fmt) == CAPY_VIDEO_OK);
  CHECK(fmt == CAPY_VIDEO_FORMAT_MP4_VP9);
  CHECK(mp4_parse_memory(buf, len, 512u, &md) == CAPY_VIDEO_OK);
  CHECK(md.codec == MP4_CODEC_VP9 && md.vp9_profile == 0u &&
        md.vp9_bit_depth == 8u && md.vp9_chroma <= 1u);
  CHECK(md.width == exp_w && md.height == exp_h);
  CHECK(vp9_decoder_open(&dec, &alloc, 1024u, 1024u) == CAPY_VIDEO_OK);
  for (i = 0u; i < md.sample_count; ++i) {
    struct mp4_sample_info si;
    struct vp9_kf_frame fr;
    int has = 0;
    CHECK(mp4_get_sample(buf, len, &md, i, &si) == CAPY_VIDEO_OK);
    CHECK(vp9_decoder_decode_packet(dec, buf + si.offset, si.size, &fr, &has) ==
          CAPY_VIDEO_OK);
    if (has) {
      CHECK(fr.width == exp_w && fr.height == exp_h);
      if (emitted < exp_n) {
        uint64_t got = fnv1a_frame_yuv420(&fr);
        if (got != exp[emitted]) {
          fprintf(stderr, "HASH %s[%u]: got=0x%016llx exp=0x%016llx\n", name,
                  emitted, (unsigned long long)got,
                  (unsigned long long)exp[emitted]);
          g_failures++;
        }
      }
      emitted++;
      vp9_kf_frame_free(&fr);
    }
  }
  CHECK(emitted == exp_n);
  vp9_decoder_close(dec);
  CHECK(ta.live == 0);
}

static void verify_streaming_prog(void) {
  struct mp4_stream s;
  struct track_alloc ta = {0, -1, 0};
  struct capy_image_allocator alloc = {ta_alloc, ta_free, &ta};
  struct vp9_decoder *dec = NULL;
  uint32_t emitted = 0u;
  mp4_stream_init(&s);
  mp4_stream_set_total_size(&s, sizeof(k_vp9_mp4_prog));
  /* First feed front window covering ftyp+free+mdat header -> probes back moov. */
  CHECK(mp4_stream_feed_window(&s, k_vp9_mp4_prog, 64u, 0u) ==
        CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(s.moov_probe_offset == 1266u);
  CHECK(mp4_stream_feed_window(&s, k_vp9_mp4_prog + s.moov_probe_offset,
                               sizeof(k_vp9_mp4_prog) - s.moov_probe_offset,
                               s.moov_probe_offset) == CAPY_VIDEO_OK);
  CHECK(s.header_ready && s.moov_at_back && s.has_video &&
        s.video.codec == MP4_CODEC_VP9);
  CHECK(vp9_decoder_open(&dec, &alloc, 256u, 256u) == CAPY_VIDEO_OK);
  for (;;) {
    struct mp4_stream_sample ss;
    struct vp9_kf_frame fr;
    int has = 0;
    int rc = mp4_stream_next_video_ex(
        &s, k_vp9_mp4_prog + s.moov_file_offset,
        sizeof(k_vp9_mp4_prog) - s.moov_file_offset,
        k_vp9_mp4_prog, sizeof(k_vp9_mp4_prog), 0u, &ss);
    if (rc == CAPY_VIDEO_ERR_EOF) break;
    CHECK(rc == CAPY_VIDEO_OK);
    CHECK(vp9_decoder_decode_packet(dec, k_vp9_mp4_prog + ss.file_offset,
                                    ss.size, &fr, &has) == CAPY_VIDEO_OK);
    if (has) {
      if (emitted < 4u) CHECK(fnv1a_frame_yuv420(&fr) == k_vp9_mp4_prog_hashes[emitted]);
      emitted++;
      vp9_kf_frame_free(&fr);
    }
  }
  CHECK(emitted == 4u);
  vp9_decoder_close(dec);
  CHECK(ta.live == 0);
}

static void verify_streaming_fmp4(void) {
  struct mp4_stream s;
  struct track_alloc ta = {0, -1, 0};
  struct capy_image_allocator alloc = {ta_alloc, ta_free, &ta};
  struct vp9_decoder *dec = NULL;
  size_t win_off = 0u, win_len = 800u; /* Splits first moof right across window! */
  uint32_t emitted = 0u;
  mp4_stream_init(&s);
  mp4_stream_set_total_size(&s, sizeof(k_vp9_mp4_fmp4_altref));
  /* Box-split header feed: ftyp+moov ends at 754, moof starts at 754. */
  CHECK(mp4_stream_feed_window(&s, k_vp9_mp4_fmp4_altref, 200u, 0u) ==
        CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(mp4_stream_feed_window(&s, k_vp9_mp4_fmp4_altref, win_len, 0u) ==
        CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(s.header_ready && s.is_fragmented && s.has_video &&
        s.video.codec == MP4_CODEC_VP9);
  CHECK(vp9_decoder_open(&dec, &alloc, 256u, 256u) == CAPY_VIDEO_OK);
  for (int guard = 0; guard < 64; ++guard) {
    struct mp4_stream_sample ss;
    int rc = mp4_stream_next_video(&s, k_vp9_mp4_fmp4_altref + win_off,
                                   win_len, win_off, &ss);
    if (rc == CAPY_VIDEO_ERR_EOF) break;
    if (rc == CAPY_VIDEO_ERR_TRUNCATED_DATA) {
      size_t next_off = (size_t)s.need_file_offset;
      if (next_off >= sizeof(k_vp9_mp4_fmp4_altref)) {
        mp4_stream_set_eof(&s, 1);
        break;
      }
      if (next_off == win_off) {
        win_len = sizeof(k_vp9_mp4_fmp4_altref) - win_off;
      } else {
        win_off = next_off;
        win_len = sizeof(k_vp9_mp4_fmp4_altref) - win_off;
        if (win_len > 2500u) win_len = 2500u;
      }
      continue;
    }
    CHECK(rc == CAPY_VIDEO_OK);
    {
      struct vp9_kf_frame fr;
      int has = 0;
      CHECK(vp9_decoder_decode_packet(
                dec, k_vp9_mp4_fmp4_altref + (ss.file_offset - win_off + win_off),
                ss.size, &fr, &has) == CAPY_VIDEO_OK);
      if (has) {
        if (emitted < 9u) {
          CHECK(fnv1a_frame_yuv420(&fr) == k_vp9_mp4_fmp4_altref_hashes[emitted]);
        }
        emitted++;
        vp9_kf_frame_free(&fr);
      }
    }
  }
  CHECK(emitted == 9u);
  vp9_decoder_close(dec);
  CHECK(ta.live == 0);
}

static void verify_public_api_and_negatives(void) {
  struct track_alloc ta = {0, -1, 0};
  struct capy_image_allocator alloc = {ta_alloc, ta_free, &ta};
  struct capy_video_info info;
  struct capy_video_session *sess = NULL;
  struct capy_video_frame vf;
  uint32_t cnt = 0u;
  int rc;
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.31.08.01\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08.02\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.01.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.02.10.10\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.03.10.10\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.03.10.12\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.04.10.08\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.10\"", NULL) == 0);
  CHECK(strcmp(capy_video_format_name(CAPY_VIDEO_FORMAT_MP4_VP9), "MP4-VP9") == 0);

  /* Session open/next/seek/close on fMP4 altref */
  CHECK(capy_video_session_open(k_vp9_mp4_fmp4_altref, sizeof(k_vp9_mp4_fmp4_altref),
                                &alloc, NULL, &info, &sess) == CAPY_VIDEO_OK);
  CHECK(info.format == CAPY_VIDEO_FORMAT_MP4_VP9 && info.width == 98u &&
        info.height == 66u && info.frame_count == 9u);
  while ((rc = capy_video_session_next_frame(sess, &vf)) == CAPY_VIDEO_OK) {
    CHECK(vf.width == 98u && vf.height == 66u && vf.pixels != NULL);
    capy_video_frame_free(&vf);
    cnt++;
  }
  CHECK(rc == CAPY_VIDEO_ERR_EOF && cnt == 9u);
  CHECK(capy_video_session_seek(sess, 6u) == CAPY_VIDEO_OK);
  CHECK(capy_video_session_next_frame(sess, &vf) == CAPY_VIDEO_OK);
  CHECK(vf.index == 6u && vf.width == 98u && vf.height == 66u);
  capy_video_frame_free(&vf);
  capy_video_session_close(sess);
  CHECK(ta.live == 0);

  /* Single-frame decode on progressive MP4 frame 3 (P-frame) */
  CHECK(capy_video_decode_frame(k_vp9_mp4_prog, sizeof(k_vp9_mp4_prog), 3u,
                                &alloc, NULL, &vf) == CAPY_VIDEO_OK);
  CHECK(vf.width == 64u && vf.height == 64u && vf.index == 3u);
  capy_video_frame_free(&vf);
  CHECK(ta.live == 0);

  /* Profiles 1 and 2 are now supported and detect as MP4-VP9 */
  {
    enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
    CHECK(capy_video_detect_memory(k_vp9_mp4_p1, sizeof(k_vp9_mp4_p1), &fmt) ==
          CAPY_VIDEO_OK && fmt == CAPY_VIDEO_FORMAT_MP4_VP9);
    CHECK(capy_video_detect_memory(k_vp9_mp4_p2, sizeof(k_vp9_mp4_p2), &fmt) ==
          CAPY_VIDEO_OK && fmt == CAPY_VIDEO_FORMAT_MP4_VP9);
  }

  /* Mutated vpcC negative tests (missing, bad version, bad chroma, init_sz!=0) */
  {
    uint8_t mut[sizeof(k_vp9_mp4_prog)];
    enum capy_video_format fmt;
    /* vpcC box starts at offset 1777 (payload at 1785). */
    memcpy(mut, k_vp9_mp4_prog, sizeof(mut));
    mut[1781] = 'f'; mut[1782] = 'r'; mut[1783] = 'e'; mut[1784] = 'e';
    CHECK(capy_video_detect_memory(mut, sizeof(mut), &fmt) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
    memcpy(mut, k_vp9_mp4_prog, sizeof(mut));
    mut[1785] = 2u; /* unsupported version */
    CHECK(capy_video_detect_memory(mut, sizeof(mut), &fmt) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
    memcpy(mut, k_vp9_mp4_prog, sizeof(mut));
    mut[1791] = 0x84u; /* bitDepth=8, chroma=2 (4:2:2) */
    CHECK(capy_video_detect_memory(mut, sizeof(mut), &fmt) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
    memcpy(mut, k_vp9_mp4_prog, sizeof(mut));
    mut[1791] = 0xA2u; /* bitDepth=10 */
    CHECK(capy_video_detect_memory(mut, sizeof(mut), &fmt) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
    memcpy(mut, k_vp9_mp4_prog, sizeof(mut));
    mut[1796] = 1u; /* non-zero codecInitializationDataSize */
    CHECK(capy_video_detect_memory(mut, sizeof(mut), &fmt) == CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
  }

  /* Truncation sweep */
  {
    size_t cut;
    for (cut = 0u; cut < sizeof(k_vp9_mp4_prog); cut += 137u) {
      enum capy_video_format fmt;
      (void)capy_video_detect_memory(k_vp9_mp4_prog, cut, &fmt);
    }
    for (cut = 0u; cut < sizeof(k_vp9_mp4_fmp4_altref); cut += 257u) {
      struct capy_video_info ti;
      (void)capy_video_probe_memory(k_vp9_mp4_fmp4_altref, cut, NULL, &ti);
    }
  }

  /* Single-slot OOM injection across session_open + decode */
  {
    int slot;
    for (slot = 0; slot < 40; ++slot) {
      struct track_alloc ot = {0, slot, 0};
      struct capy_image_allocator oalloc = {ta_alloc, ta_free, &ot};
      struct capy_video_session *os = NULL;
      struct capy_video_frame of;
      int orc = capy_video_session_open(k_vp9_mp4_prog, sizeof(k_vp9_mp4_prog),
                                        &oalloc, NULL, NULL, &os);
      if (orc == CAPY_VIDEO_OK) {
        if (capy_video_session_next_frame(os, &of) == CAPY_VIDEO_OK) {
          capy_video_frame_free(&of);
        }
        capy_video_session_close(os);
      }
      CHECK(ot.live == 0);
    }
  }
}
#endif

int main(void) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  verify_mp4_hashes("prog", k_vp9_mp4_prog, sizeof(k_vp9_mp4_prog),
                    k_vp9_mp4_prog_hashes, 4u, 64u, 64u);
  verify_mp4_hashes("fmp4_altref", k_vp9_mp4_fmp4_altref,
                    sizeof(k_vp9_mp4_fmp4_altref),
                    k_vp9_mp4_fmp4_altref_hashes, 9u, 98u, 66u);
  verify_mp4_hashes("fmp4_2t", k_vp9_mp4_fmp4_2t, sizeof(k_vp9_mp4_fmp4_2t),
                    k_vp9_mp4_fmp4_2t_hashes, 9u, 512u, 64u);
  verify_streaming_prog();
  verify_streaming_fmp4();
  verify_public_api_and_negatives();
#else
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  struct mp4_demux md;
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"vp09.00.10.08\"", NULL) == 0);
  CHECK(capy_video_detect_memory(k_vp9_mp4_prog, sizeof(k_vp9_mp4_prog), &fmt) ==
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
  CHECK(capy_video_detect_memory(k_vp9_mp4_fmp4_altref,
                                 sizeof(k_vp9_mp4_fmp4_altref), &fmt) ==
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
  CHECK(mp4_parse_memory(k_vp9_mp4_prog, sizeof(k_vp9_mp4_prog), 64u, &md) ==
        CAPY_VIDEO_OK && md.codec == MP4_CODEC_UNSUPPORTED);
#endif
  printf("[test_vp9_mp4] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

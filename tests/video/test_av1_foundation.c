/*
 * tests/video/test_av1_foundation.c — AV1 Phase 1 OBU parser, MP4 av01/av1C
 * probe, and WebM V_AV1 track detection verified against real ffmpeg 8.0.1
 * libaom-av1 fixtures. Playback / canPlayType MUST stay honestly 0.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "av1_foundation_fixtures.h"
#include "av1_obu.h"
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

static void test_leb128_and_header(void) {
  static const uint8_t v0[1] = {0x00u};
  static const uint8_t v300[2] = {0xACu, 0x02u};
  static const uint8_t vmax[5] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x0Fu};
  static const uint8_t vover[6] = {0x80u, 0x80u, 0x80u, 0x80u, 0x10u, 0x00u};
  static const uint8_t vtrunc[2] = {0x80u, 0x80u};
  static const uint8_t v9[9] = {0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x01u};
  size_t pos = 0u;
  uint64_t val = 99u;
  struct av1_obu_header h;

  CHECK(av1_read_leb128(v0, sizeof(v0), &pos, &val) == CAPY_VIDEO_OK && val == 0u && pos == 1u);
  pos = 0u;
  CHECK(av1_read_leb128(v300, sizeof(v300), &pos, &val) == CAPY_VIDEO_OK && val == 300u && pos == 2u);
  pos = 0u;
  CHECK(av1_read_leb128(vmax, sizeof(vmax), &pos, &val) == CAPY_VIDEO_OK && val == 0xFFFFFFFFULL && pos == 5u);
  pos = 0u;
  CHECK(av1_read_leb128(vover, sizeof(vover), &pos, &val) == CAPY_VIDEO_ERR_CORRUPT_DATA);
  pos = 0u;
  CHECK(av1_read_leb128(vtrunc, sizeof(vtrunc), &pos, &val) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
  pos = 0u;
  CHECK(av1_read_leb128(v9, sizeof(v9), &pos, &val) == CAPY_VIDEO_ERR_CORRUPT_DATA);

  /* OBU header: forbidden bit, reserved bit, extension byte, size field */
  {
    static const uint8_t bad_forb[2] = {0x8Au, 0x00u};
    static const uint8_t bad_res[2] = {0x0Bu, 0x00u};
    static const uint8_t ext_ok[5] = {0x1Eu, 0x48u, 0x02u, 0xAAu, 0xBBu};
    static const uint8_t ext_bad[4] = {0x1Eu, 0x01u, 0x01u, 0xAAu};
    static const uint8_t nosize[3] = {0x10u, 0x01u, 0x02u};
    CHECK(av1_parse_obu_header(bad_forb, sizeof(bad_forb), 0u, &h) == CAPY_VIDEO_ERR_CORRUPT_DATA);
    CHECK(av1_parse_obu_header(bad_res, sizeof(bad_res), 0u, &h) == CAPY_VIDEO_ERR_CORRUPT_DATA);
    CHECK(av1_parse_obu_header(ext_ok, sizeof(ext_ok), 0u, &h) == CAPY_VIDEO_OK);
    CHECK(h.type == AV1_OBU_FRAME_HEADER && h.extension_flag == 1u &&
          h.has_size_field == 1u && h.temporal_id == 2u && h.spatial_id == 1u &&
          h.header_bytes == 3u && h.payload_len == 2u && h.total_len == 5u);
    CHECK(av1_parse_obu_header(ext_bad, sizeof(ext_bad), 0u, &h) == CAPY_VIDEO_ERR_CORRUPT_DATA);
    CHECK(av1_parse_obu_header(nosize, sizeof(nosize), 0u, &h) == CAPY_VIDEO_OK);
    CHECK(h.type == AV1_OBU_TEMPORAL_DELIMITER && h.has_size_field == 0u &&
          h.payload_len == 2u && h.total_len == 3u);
    CHECK(av1_parse_obu_header(ext_ok, 4u, 0u, &h) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
  }
}

static void test_honest_caps(void) {
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  CHECK(capy_video_codec_supported("av1") == 0);
  CHECK(capy_video_codec_supported("v_av1") == 0);
  CHECK(capy_video_codec_supported("av01.0.04M.08") == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"av01.0.04M.08\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"av01.0.04M.08\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"av1\"", NULL) == 0);
  CHECK(capy_video_detect_memory(k_av1_8b_mp4, sizeof(k_av1_8b_mp4), &fmt) ==
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
  CHECK(capy_video_detect_memory(k_av1_10b_mp4, sizeof(k_av1_10b_mp4), &fmt) ==
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
  CHECK(capy_video_detect_memory(k_av1_444_8b_mp4, sizeof(k_av1_444_8b_mp4), &fmt) ==
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT);
}

static void test_real_ivf_stream(void) {
  size_t pos = 32u;
  uint32_t frames = 0u, obus_total = 0u;
  struct av1_seq_header seq;
  int got_seq = 0;
  memset(&seq, 0, sizeof(seq));
  CHECK(memcmp(k_av1_8b_ivf, "DKIF", 4u) == 0 &&
        memcmp(k_av1_8b_ivf + 8u, "AV01", 4u) == 0);
  while (pos + 12u <= sizeof(k_av1_8b_ivf)) {
    uint32_t fsz = (uint32_t)k_av1_8b_ivf[pos] |
                   ((uint32_t)k_av1_8b_ivf[pos + 1u] << 8) |
                   ((uint32_t)k_av1_8b_ivf[pos + 2u] << 16) |
                   ((uint32_t)k_av1_8b_ivf[pos + 3u] << 24);
    struct av1_seq_header fsh;
    uint32_t obus = 0u, nf = 0u, tgs = 0u;
    pos += 12u;
    CHECK(pos + fsz <= sizeof(k_av1_8b_ivf));
    CHECK(av1_parse_obu_stream(k_av1_8b_ivf + pos, fsz, &fsh, &obus, &nf, &tgs) ==
          CAPY_VIDEO_OK);
    if (fsh.valid) { seq = fsh; got_seq = 1; }
    CHECK(obus >= 2u && nf == 1u && tgs == 1u);
    obus_total += obus;
    frames++;
    pos += fsz;
  }
  CHECK(got_seq == 1 && frames == 4u && obus_total >= 9u);
  CHECK(seq.seq_profile == 0u && seq.max_frame_width == 64u &&
        seq.max_frame_height == 64u && seq.bit_depth == 8u &&
        seq.subsampling_x == 1u && seq.subsampling_y == 1u);
}

static void check_mp4_av1(const uint8_t *buf, size_t len, uint8_t exp_prof,
                          uint8_t exp_bd, uint8_t exp_sx, uint8_t exp_sy,
                          uint32_t exp_samples) {
  struct mp4_demux md;
  struct av1_seq_header sh;
  uint32_t obus = 0u, nf = 0u, tgs = 0u;
  size_t cut;
  CHECK(mp4_parse_memory(buf, len, 64u, &md) == CAPY_VIDEO_OK);
  CHECK(md.codec == MP4_CODEC_AV1 && md.width == 64u && md.height == 64u);
  CHECK(md.sample_count == exp_samples);
  CHECK(md.av1_profile == exp_prof && md.av1_bit_depth == exp_bd &&
        md.av1_subsampling_x == exp_sx && md.av1_subsampling_y == exp_sy);
  CHECK(md.av1_config_obus_len > 0u);
  CHECK(av1_parse_obu_stream(buf + md.av1_config_obus_off,
                             md.av1_config_obus_len, &sh, &obus, &nf, &tgs) ==
        CAPY_VIDEO_OK);
  CHECK(sh.valid && sh.seq_profile == exp_prof && sh.bit_depth == exp_bd &&
        sh.max_frame_width == 64u && sh.max_frame_height == 64u &&
        sh.subsampling_x == exp_sx && sh.subsampling_y == exp_sy);
  /* Truncation sweep on configOBUs must always fail closed. */
  for (cut = 1u; cut < md.av1_config_obus_len; ++cut) {
    CHECK(av1_parse_obu_stream(buf + md.av1_config_obus_off, cut, &sh,
                               NULL, NULL, NULL) != CAPY_VIDEO_OK);
  }
}

static void test_real_webm_av1(void) {
  struct webm_demux wd;
  struct webm_frame_info fi;
  struct av1_seq_header sh;
  uint32_t obus = 0u, nf = 0u, tgs = 0u;
  CHECK(webm_parse_memory(k_av1_8b_webm, sizeof(k_av1_8b_webm), 64u, &wd) ==
        CAPY_VIDEO_OK);
  CHECK(wd.codec == WEBM_CODEC_AV1 && wd.width == 64u && wd.height == 64u &&
        wd.frame_count == 4u);
  CHECK(webm_get_frame(k_av1_8b_webm, sizeof(k_av1_8b_webm), &wd, 0u, &fi) ==
        CAPY_VIDEO_OK);
  CHECK(av1_parse_obu_stream(k_av1_8b_webm + fi.offset, fi.size, &sh,
                             &obus, &nf, &tgs) == CAPY_VIDEO_OK);
  CHECK(sh.valid && sh.seq_profile == 0u && sh.bit_depth == 8u &&
        sh.max_frame_width == 64u && sh.max_frame_height == 64u);
  CHECK(obus >= 2u && nf == 1u && tgs == 1u);
}

int main(void) {
  test_leb128_and_header();
  test_honest_caps();
  test_real_ivf_stream();
  check_mp4_av1(k_av1_8b_mp4, sizeof(k_av1_8b_mp4), 0u, 8u, 1u, 1u, 4u);
  check_mp4_av1(k_av1_10b_mp4, sizeof(k_av1_10b_mp4), 0u, 10u, 1u, 1u, 3u);
  check_mp4_av1(k_av1_444_8b_mp4, sizeof(k_av1_444_8b_mp4), 1u, 8u, 0u, 0u, 2u);
  test_real_webm_av1();
  printf("[test_av1_foundation] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

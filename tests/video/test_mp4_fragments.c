#include <stdio.h>
#include <string.h>
#include "internal/mp4_internal.h"

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr, "mp4 fragment line %d: %s\n", __LINE__, #expr); ++failed; \
} } while (0)

/* One track, two runs. Only the first run supplies a data offset.
 * The second has a negative version 1 composition offset. */
static const uint8_t fragment[] = {
  0,0,0,96,'m','o','o','f',
  0,0,0,88,'t','r','a','f',
  0,0,0,24,'t','f','h','d', 0,2,0,24, 0,0,0,1, 0,0,0,40, 0,0,0,3,
  0,0,0,16,'t','f','d','t', 0,0,0,0, 0,0,0,100,
  0,0,0,20,'t','r','u','n', 0,0,0,1, 0,0,0,1, 0,0,0,104,
  0,0,0,20,'t','r','u','n', 1,0,8,0, 0,0,0,1, 255,255,255,246,
  0,0,0,14,'m','d','a','t', 1,2,3,4,5,6
};

static void video_stream(struct mp4_stream *s) {
  mp4_stream_init(s);
  s->header_ready = s->has_video = s->is_fragmented = 1;
  s->video.track_id = 1;
  s->video.timescale = 1000;
}

int test_mp4_fragments(void) {
  int failed = 0;
  struct mp4_stream s;
  struct mp4_stream_sample v = {0};
  struct mp4_sample_info sample = {0};
  uint32_t count = 0;
  uint8_t buf[1024] = {0};
  video_stream(&s);
  CHECK(mp4_walk_fragments_internal(fragment, sizeof(fragment), &s.video, 1000,
                                     0, 0, &count, NULL, NULL) == CAPY_VIDEO_OK);
  CHECK(count == 2);
  s.video.sample_count = count;
  CHECK(mp4_get_sample(fragment, sizeof(fragment), &s.video, 1, &sample) == CAPY_VIDEO_OK);
  CHECK(sample.offset == 107 && sample.dts_ms == 140 && sample.pts_ms == 130);

  CHECK(mp4_stream_feed_window(&s, fragment, 96, 500) == CAPY_VIDEO_OK);
  CHECK(mp4_stream_next_video(&s, fragment + 104, 3, 604, &v) == CAPY_VIDEO_OK);
  CHECK(v.file_offset == 604 && v.dts_ms == 100 && v.size == 3);
  CHECK(mp4_stream_next_video(&s, fragment + 104, 3, 604, &v) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(s.need_file_offset == 607 && s.v_frag_cursor == 1);
  CHECK(mp4_stream_next_video(&s, fragment + 107, 3, 607, &v) == CAPY_VIDEO_OK);
  CHECK(v.file_offset == 607 && v.dts_ms == 140 && v.pts_ms == 130);

  /* Same bytes in a moof with a 64-bit extended size. */
  memcpy(buf, fragment, 8);
  buf[3] = 1;
  buf[15] = 104;
  memcpy(buf + 16, fragment + 8, sizeof(fragment) - 8);
  buf[83] = 112;
  CHECK(mp4_get_sample(buf, sizeof(fragment) + 8, &s.video, 1, &sample) == CAPY_VIDEO_OK);
  CHECK(sample.offset == 115 && sample.dts_ms == 140);

  memcpy(buf, fragment, sizeof(fragment));
  buf[84] = 0; /* Unsigned composition offset in version 0. */
  CHECK(mp4_get_sample(buf, sizeof(fragment), &s.video, 1, &sample) == CAPY_VIDEO_OK);
  CHECK(sample.pts_ms == (int64_t)UINT32_MAX - 9 + 140);

  video_stream(&s);
  buf[91] = 2; /* Only one composition offset is present. */
  CHECK(mp4_stream_feed_window(&s, buf, sizeof(fragment), 0) == CAPY_VIDEO_ERR_CORRUPT_DATA);
  CHECK(s.v_frag_count == 0 && s.parse_file_offset == 0);
  CHECK(mp4_walk_fragments_internal(buf, sizeof(fragment), &s.video, 1000,
                                     0, 0, &count, NULL, NULL) == CAPY_VIDEO_ERR_CORRUPT_DATA);

  /* A whole-file demux must not silently drop samples beyond the window cache. */
  video_stream(&s);
  memcpy(buf, fragment, sizeof(fragment));
  buf[70] = 1; buf[71] = 0; /* 256 samples in the first run. */
  buf[98] = 3; buf[99] = 11;
  CHECK(mp4_walk_fragments_internal(buf, 875, &s.video, 1000,
                                     0, 0, &count, NULL, NULL) == CAPY_VIDEO_OK);
  CHECK(count == 257);
  s.video.sample_count = count;
  CHECK(mp4_get_sample(buf, 875, &s.video, 256, &sample) == CAPY_VIDEO_OK);
  CHECK(sample.offset == 872 && sample.dts_ms == 10340);
  /* Tight quota fails atomically with RESOURCE_LIMIT / QUOTA. */
  mp4_stream_set_limits(&s, 256u, 0u);
  CHECK(mp4_stream_feed_window(&s, buf, 875, 0) == CAPY_VIDEO_ERR_RESOURCE_LIMIT);
  CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_QUOTA);
  CHECK(s.v_frag_count == 0 && s.parse_file_offset == 0);
  /* Default streaming pagination delivers ALL 257 samples without dropping any. */
  video_stream(&s);
  CHECK(mp4_stream_feed_window(&s, buf, 875, 0) == CAPY_VIDEO_OK);
  CHECK(s.v_frag_count == 256 && s.v_res.in_moof == 1);
  for (uint32_t i = 0u; i < 257u; ++i) {
    CHECK(mp4_stream_next_video(&s, buf, 875, 0, &v) == CAPY_VIDEO_OK);
    if (i == 256u) {
      CHECK(v.file_offset == 872 && v.dts_ms == 10340 && v.pts_ms == 10330);
    }
  }
  mp4_stream_set_eof(&s, 1);
  CHECK(mp4_stream_next_video(&s, buf, 875, 0, &v) == CAPY_VIDEO_ERR_EOF);
  CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_EOF);
  /* Progressive tables fit in the first window, the payload does not. */
  mp4_stream_init(&s);
  s.header_ready = s.has_video = s.has_audio = 1;
  s.video.moov_sample_count = s.audio.moov_sample_count = 1;
  s.video.stsc_len = s.audio.stsc_len = 20;
  s.video.stco_off = s.audio.stco_off = 20;
  s.video.stco_len = s.audio.stco_len = 12;
  s.video.stsz_off = s.audio.stsz_off = 32;
  s.video.stsz_len = s.audio.stsz_len = 12;
  memset(buf, 0, sizeof(buf));
  buf[7] = buf[11] = buf[15] = buf[19] = 1;
  buf[27] = 1;
  buf[31] = 200;
  buf[39] = 3;
  buf[43] = 1;
  CHECK(mp4_stream_next_video(&s, buf, 20, 0, &v) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(s.need_file_offset == 0 && s.prog_v_idx == 0);
  CHECK(mp4_stream_next_video(&s, buf, 44, 0, &v) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(s.need_file_offset == 200 && s.prog_v_idx == 0);
  CHECK(mp4_stream_next_video(&s, buf + 200, 3, 200, &v) == CAPY_VIDEO_OK);
  CHECK(v.file_offset == 200 && v.size == 3 && s.prog_v_idx == 1);
  CHECK(mp4_stream_next_audio(&s, buf, 44, 0, &v) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
  CHECK(s.need_file_offset == 200 && s.prog_a_idx == 0);
  CHECK(mp4_stream_next_audio(&s, buf + 200, 3, 200, &v) == CAPY_VIDEO_OK);
  CHECK(v.file_offset == 200 && v.size == 3 && s.prog_a_idx == 1);
  return failed;
}

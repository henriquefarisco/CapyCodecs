#ifndef CAPY_CODECS_MP4_INTERNAL_H
#define CAPY_CODECS_MP4_INTERNAL_H

#include "mp4_demux.h"
#include "../capy_video.h"

struct mp4_box {
  size_t box_off;
  size_t payload_off;
  size_t payload_len;
  size_t next_off;
  uint8_t type[4];
};

static inline uint16_t mp4_u16be(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t mp4_u32be(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint64_t mp4_u64be(const uint8_t *p) {
  return ((uint64_t)mp4_u32be(p) << 32) | (uint64_t)mp4_u32be(p + 4u);
}

static inline int mp4_eq4(const uint8_t *p, const char *s) {
  return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
         p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

#define MP4_MAX_TOP_BOXES 65536u

int mp4_read_box_internal(const uint8_t *data, size_t pos, size_t end,
                          struct mp4_box *out);
int mp4_read_box_status_internal(const uint8_t *data, size_t pos, size_t end,
                                 struct mp4_box *out,
                                 uint64_t *out_declared_size);
int mp4_ms_to_ts_internal(uint64_t ms, uint32_t scale, uint64_t *out);
void mp4_reset_internal(struct mp4_demux *m);
void mp4_parse_mvex_internal(const uint8_t *data, size_t off, size_t len,
                             struct mp4_demux *m);
uint32_t mp4_ts_to_ms_internal(uint32_t ts_delta, uint32_t timescale,
                               uint32_t fallback_ms);
int mp4_progressive_sample_internal(const uint8_t *data, size_t size,
                                     const struct mp4_demux *m, uint32_t index,
                                     struct mp4_sample_info *out);
int mp4_timestamps_internal(const struct mp4_demux *m, uint64_t dts, int64_t cto,
                            uint64_t *dts_ms, int64_t *pts_ms);
int mp4_walk_fragments_internal(const uint8_t *data, size_t size,
                                const struct mp4_demux *m, uint32_t max_frames,
                                int want_sample, uint32_t target_frag_idx,
                                uint32_t *out_frag_count,
                                struct mp4_sample_info *out_sample,
                                uint32_t *out_last_kf);
void mp4_parse_elst_internal(const uint8_t *data, size_t off, size_t len,
                             uint32_t mvhd_ts, int64_t *media_time,
                             uint64_t *empty_ms);
void mp4_audio_to_demux_internal(const struct mp4_audio_demux *a,
                                 struct mp4_demux *m);
int mp4_parse_trak_internal(const uint8_t *data, size_t off, size_t len,
                            unsigned int depth, struct mp4_demux *cand);
int mp4_parse_audio_trak_internal(const uint8_t *data, size_t off, size_t len,
                                  struct mp4_audio_demux *out);

void mp4_zero_bytes_internal(void *dst, size_t n);
int mp4_stream_fail_internal(struct mp4_stream *s, int err, int status);
void mp4_parse_sidx_internal(const uint8_t *buf, size_t off, size_t len,
                             uint64_t box_end_file_off, struct mp4_stream *s);
void mp4_sync_parse_offset_internal(struct mp4_stream *s);
int mp4_advance_track_frag_internal(struct mp4_stream *s, const uint8_t *win,
                                    size_t win_len, uint64_t win_file_off,
                                    const struct mp4_demux *m,
                                    struct mp4_frag_resume *res,
                                    struct mp4_stream_sample *cache,
                                    uint32_t *out_count, uint32_t *out_cursor);

#endif /* CAPY_CODECS_MP4_INTERNAL_H */

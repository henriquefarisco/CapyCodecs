#ifndef CAPY_CODECS_WEBM_DEMUX_H
#define CAPY_CODECS_WEBM_DEMUX_H

#include <stddef.h>
#include <stdint.h>

enum webm_video_codec {
  WEBM_CODEC_NONE = 0,
  WEBM_CODEC_MJPEG = 1,
  WEBM_CODEC_VP8 = 2,
  WEBM_CODEC_VP9 = 3,
  WEBM_CODEC_AV1 = 4,
  WEBM_CODEC_H264 = 5,
  WEBM_CODEC_UNSUPPORTED = 6
};

enum webm_audio_codec {
  WEBM_ACODEC_NONE = 0,
  WEBM_ACODEC_VORBIS = 1,
  WEBM_ACODEC_OPUS = 2,
  WEBM_ACODEC_UNSUPPORTED = 3
};

struct webm_frame_info {
  size_t offset;
  size_t size;
  uint32_t delay_ms;
  int is_keyframe;
  uint64_t dts_ms;
  int64_t pts_ms;
  uint64_t raw_timecode_ns;
  int discardable;
};

struct webm_demux {
  enum webm_video_codec codec;
  uint64_t video_track_num;
  uint32_t width;
  uint32_t height;
  uint64_t timecode_scale_ns;
  uint64_t default_duration_ns;
  uint64_t duration_ms;
  uint32_t frame_count;
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t default_delay_ms;
  size_t codec_private_off;
  size_t codec_private_len;
  size_t segment_off;
  size_t segment_end;
  int segment_unknown_size;
  size_t first_cluster_off;
  size_t cues_off;
  size_t cues_len;
  /* Audio track metadata (e.g. A_VORBIS, A_OPUS) */
  int has_audio;
  enum webm_audio_codec audio_codec;
  uint64_t audio_track_num;
  uint32_t audio_sample_rate;
  uint16_t audio_channels;
  uint64_t audio_codec_delay_ns;
  uint64_t audio_seek_preroll_ns;
  size_t audio_codec_private_off;
  size_t audio_codec_private_len;
};

int webm_detect_memory(const uint8_t *data, size_t size);
int webm_parse_memory(const uint8_t *data, size_t size, uint32_t max_frames,
                      struct webm_demux *out);
int webm_parse_header_prefix(const uint8_t *data, size_t size,
                             struct webm_demux *out);
int webm_get_frame(const uint8_t *data, size_t size, const struct webm_demux *w,
                   uint32_t frame_index, struct webm_frame_info *out);
int webm_get_audio_frame(const uint8_t *data, size_t size,
                         const struct webm_demux *w, uint32_t frame_index,
                         struct webm_frame_info *out);
uint32_t webm_find_keyframe(const uint8_t *data, size_t size,
                            const struct webm_demux *w, uint32_t target_index);
int webm_seek_ms(const uint8_t *data, size_t size, const struct webm_demux *w,
                 uint64_t target_ms, uint32_t *out_frame_index,
                 size_t *out_cluster_offset);

/* Incremental streaming WebM demuxer (zero-copy window, O(1) memory). */
#define WEBM_STREAM_MAX_CUES 64u
#define WEBM_STREAM_DEFAULT_MAX_ELEMENT_BYTES (16u * 1024u * 1024u)
#define WEBM_STREAM_DEFAULT_MAX_FRAMES 131072u

struct webm_stream_sample {
  uint64_t file_offset;
  uint32_t size;
  uint32_t duration_ms;
  int is_keyframe;
  uint64_t dts_ms;
  int64_t pts_ms;
  int discardable;
};

struct webm_cue_entry {
  uint64_t pts_ms;
  uint64_t cluster_file_offset;
};

struct webm_stream_cursor {
  uint64_t cluster_file_offset;
  uint64_t cluster_end_offset;
  uint64_t next_elem_offset;
  uint64_t cluster_tc;
  int in_cluster;
  int cluster_unknown_size;
  int have_cluster_tc;
  uint32_t frames_emitted;
};

struct webm_stream {
  int header_ready;
  int has_video;
  int has_audio;
  int at_eof;
  int last_status;
  uint64_t total_file_size;
  uint64_t segment_data_offset;
  uint64_t segment_end_offset;
  int segment_unknown_size;
  uint64_t first_cluster_offset;
  uint64_t need_file_offset;
  uint64_t parse_file_offset;
  uint32_t max_element_bytes;
  uint32_t max_frames;
  struct webm_demux info;
  struct webm_stream_cursor v_cur;
  struct webm_stream_cursor a_cur;
  uint32_t cue_count;
  struct webm_cue_entry cues[WEBM_STREAM_MAX_CUES];
};

void webm_stream_init(struct webm_stream *s);
void webm_stream_set_eof(struct webm_stream *s, int at_eof);
void webm_stream_set_total_size(struct webm_stream *s, uint64_t total_size);
void webm_stream_set_limits(struct webm_stream *s, uint32_t max_element_bytes,
                            uint32_t max_frames);
int webm_stream_status(const struct webm_stream *s);
int webm_stream_feed_window(struct webm_stream *s, const uint8_t *win_data,
                            size_t win_len, uint64_t win_file_offset);
int webm_stream_next_video(struct webm_stream *s, const uint8_t *win_data,
                           size_t win_len, uint64_t win_file_offset,
                           struct webm_stream_sample *out);
int webm_stream_next_audio(struct webm_stream *s, const uint8_t *win_data,
                           size_t win_len, uint64_t win_file_offset,
                           struct webm_stream_sample *out);
int webm_stream_seek_ms(struct webm_stream *s, uint64_t target_ms,
                        uint64_t *out_file_offset);

#endif /* CAPY_CODECS_WEBM_DEMUX_H */

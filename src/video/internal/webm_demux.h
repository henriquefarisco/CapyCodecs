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

struct webm_frame_info {
  size_t offset;
  size_t size;
  uint32_t delay_ms;
  int is_keyframe;
};

struct webm_demux {
  enum webm_video_codec codec;
  uint64_t video_track_num;
  uint32_t width;
  uint32_t height;
  uint64_t timecode_scale_ns;
  uint64_t default_duration_ns;
  uint32_t frame_count;
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t default_delay_ms;
  size_t codec_private_off;
  size_t codec_private_len;
  size_t segment_off;
  size_t segment_end;
};

int webm_detect_memory(const uint8_t *data, size_t size);
int webm_parse_memory(const uint8_t *data, size_t size, uint32_t max_frames,
                      struct webm_demux *out);
int webm_get_frame(const uint8_t *data, size_t size, const struct webm_demux *w,
                   uint32_t frame_index, struct webm_frame_info *out);

#endif /* CAPY_CODECS_WEBM_DEMUX_H */

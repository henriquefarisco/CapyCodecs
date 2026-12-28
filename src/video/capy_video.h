#ifndef CAPY_CODECS_VIDEO_H
#define CAPY_CODECS_VIDEO_H

#include "capy_image.h"

#define CAPY_VIDEO_ABI_VERSION 1u
#define CAPY_VIDEO_MAX_WIDTH 1920u
#define CAPY_VIDEO_MAX_HEIGHT 1080u
#define CAPY_VIDEO_MAX_FRAMES 512u

enum capy_video_format {
  CAPY_VIDEO_FORMAT_UNKNOWN = 0,
  CAPY_VIDEO_FORMAT_MJPEG = 1,
  CAPY_VIDEO_FORMAT_AVI_MJPEG = 2,
  CAPY_VIDEO_FORMAT_Y4M = 3,
  CAPY_VIDEO_FORMAT_GIF_ANIM = 4,
  CAPY_VIDEO_FORMAT_MP4_H264 = 5,
  CAPY_VIDEO_FORMAT_MP4_MJPEG = 6,
  CAPY_VIDEO_FORMAT_ANNEXB_H264 = 7,
  CAPY_VIDEO_FORMAT_WEBM = 8,
  CAPY_VIDEO_FORMAT_MP4_VP9 = 9
};

enum capy_video_error {
  CAPY_VIDEO_OK = 0,
  CAPY_VIDEO_ERR_INVALID_ARGUMENT = -1,
  CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT = -2,
  CAPY_VIDEO_ERR_CORRUPT_DATA = -3,
  CAPY_VIDEO_ERR_TRUNCATED_DATA = -4,
  CAPY_VIDEO_ERR_OUT_OF_MEMORY = -5,
  CAPY_VIDEO_ERR_RESOURCE_LIMIT = -6,
  CAPY_VIDEO_ERR_EOF = -7
};

struct capy_video_info {
  enum capy_video_format format;
  uint32_t width;
  uint32_t height;
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t frame_count;
  uint32_t default_delay_ms;
};

struct capy_video_frame {
  uint32_t width;
  uint32_t height;
  uint32_t delay_ms;
  uint32_t index;
  uint32_t *pixels;
  struct capy_image_allocator allocator;
};

struct capy_video_limits {
  uint32_t max_width;
  uint32_t max_height;
  uint32_t max_frames;
  size_t max_output_bytes;
  size_t max_temporary_bytes;
};

uint32_t capy_video_abi_version(void);
void capy_video_default_limits(struct capy_video_limits *limits);
const char *capy_video_format_name(enum capy_video_format format);
int capy_video_detect_memory(const uint8_t *data, size_t size,
                             enum capy_video_format *out_format);
int capy_video_probe_memory(const uint8_t *data, size_t size,
                            const struct capy_video_limits *limits,
                            struct capy_video_info *out_info);
int capy_video_decode_frame(const uint8_t *data, size_t size,
                            uint32_t frame_index,
                            const struct capy_image_allocator *allocator,
                            const struct capy_video_limits *limits,
                            struct capy_video_frame *out_frame);
void capy_video_frame_free(struct capy_video_frame *frame);

/* Persistent streaming playback session (avoids O(N^2) H.264 GOP re-decode). */
struct capy_video_session;
int capy_video_session_open(const uint8_t *data, size_t size,
                            const struct capy_image_allocator *allocator,
                            const struct capy_video_limits *limits,
                            struct capy_video_info *out_info,
                            struct capy_video_session **out_session);
int capy_video_session_next_frame(struct capy_video_session *session,
                                  struct capy_video_frame *out_frame);
int capy_video_session_seek(struct capy_video_session *session,
                            uint32_t target_frame);
void capy_video_session_close(struct capy_video_session *session);

/* Additive streaming status classification & honest codec capability queries. */
enum capy_video_stream_status {
  CAPY_VIDEO_STREAM_OK = 0,
  CAPY_VIDEO_STREAM_NEED_DATA = 1,
  CAPY_VIDEO_STREAM_EOF = 2,
  CAPY_VIDEO_STREAM_INVALID = -1,
  CAPY_VIDEO_STREAM_QUOTA = -2
};

#define CAPY_VIDEO_EXT_AUDIO_AAC_LC 0x00000001u
#define CAPY_VIDEO_EXT_AUDIO_VORBIS_WEBM 0x00000002u

int capy_video_stream_classify(int err);
int capy_video_codec_supported(const char *codec_name);
int capy_video_can_play_mime(const char *mime, const char *codecs);
int capy_video_can_play_mime_ex(const char *mime, const char *codecs,
                                uint32_t extra_audio_mask);

#endif /* CAPY_CODECS_VIDEO_H */

#ifndef CAPY_CODECS_MP4_DEMUX_H
#define CAPY_CODECS_MP4_DEMUX_H

#include <stddef.h>
#include <stdint.h>

#define MP4_MAX_DEPTH 16u
#define MP4_MAX_PARAM_SETS 4u

enum mp4_video_codec {
  MP4_CODEC_NONE = 0,
  MP4_CODEC_H264 = 1,
  MP4_CODEC_MJPEG = 2,
  MP4_CODEC_UNSUPPORTED = 3
};

struct mp4_nal_slice {
  size_t offset;
  size_t size;
};

struct mp4_sample_info {
  size_t offset;
  size_t size;
  uint32_t duration_ms;
  int is_keyframe;
};

struct mp4_demux {
  enum mp4_video_codec codec;
  uint32_t track_id;
  uint32_t width;
  uint32_t height;
  uint32_t timescale;
  uint64_t duration_ts;
  uint32_t sample_count;
  uint32_t moov_sample_count;
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t default_delay_ms;
  uint8_t nal_length_size;
  uint8_t sps_count;
  uint8_t pps_count;
  struct mp4_nal_slice sps[MP4_MAX_PARAM_SETS];
  struct mp4_nal_slice pps[MP4_MAX_PARAM_SETS];
  /* Zero-copy slices into input buffer for sample tables. */
  size_t stts_off;
  size_t stts_len;
  size_t stsc_off;
  size_t stsc_len;
  size_t stsz_off;
  size_t stsz_len;
  int stsz_is_stz2;
  size_t stco_off;
  size_t stco_len;
  int stco_is_64;
  size_t stss_off;
  size_t stss_len;
  int has_stss;
  /* Fragmented MP4 defaults from mvex/trex. */
  uint32_t trex_default_dur;
  uint32_t trex_default_size;
  uint32_t trex_default_flags;
  int has_fragments;
};

int mp4_detect_memory(const uint8_t *data, size_t size,
                      enum mp4_video_codec *out_codec);
int mp4_parse_memory(const uint8_t *data, size_t size, uint32_t max_frames,
                     struct mp4_demux *out);
int mp4_get_sample(const uint8_t *data, size_t size, const struct mp4_demux *m,
                   uint32_t index, struct mp4_sample_info *out);
uint32_t mp4_find_keyframe(const uint8_t *data, size_t size,
                           const struct mp4_demux *m, uint32_t target_index);

/* Audio (mp4a / AAC-LC) demux support (including fMP4 moof/trun). */
struct mp4_audio_demux {
  uint32_t track_id;
  uint32_t timescale;
  uint64_t duration_ts;
  uint32_t sample_rate;
  uint16_t channels;
  uint8_t object_type; /* 2 = AAC-LC, 5 = HE-AAC */
  uint8_t sfreq_idx;
  uint8_t chan_cfg;
  uint32_t sample_count;
  uint32_t moov_sample_count;
  size_t stts_off;
  size_t stts_len;
  size_t stsc_off;
  size_t stsc_len;
  size_t stsz_off;
  size_t stsz_len;
  int stsz_is_stz2;
  size_t stco_off;
  size_t stco_len;
  int stco_is_64;
  uint32_t trex_default_dur;
  uint32_t trex_default_size;
  uint32_t trex_default_flags;
  int has_fragments;
};

int mp4_parse_audio_memory(const uint8_t *data, size_t size,
                           uint32_t max_samples, struct mp4_audio_demux *out);
int mp4_get_audio_sample(const uint8_t *data, size_t size,
                         const struct mp4_audio_demux *a, uint32_t index,
                         struct mp4_sample_info *out);

#endif /* CAPY_CODECS_MP4_DEMUX_H */

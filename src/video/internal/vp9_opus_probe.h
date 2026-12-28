#ifndef CAPY_CODECS_VP9_OPUS_PROBE_H
#define CAPY_CODECS_VP9_OPUS_PROBE_H

#include <stddef.h>
#include <stdint.h>

struct vp9_frame_probe {
  uint8_t profile;
  uint8_t bit_depth;
  uint8_t color_space;
  int full_range;
  int is_keyframe;
  int show_frame;
  int show_existing_frame;
  int error_resilient;
  int is_superframe;
  uint8_t superframe_count;
  uint32_t width;
  uint32_t height;
};

#define OPUS_MODE_SILK 0
#define OPUS_MODE_HYBRID 1
#define OPUS_MODE_CELT 2

struct opus_head_probe {
  uint8_t version;
  uint8_t channels;
  uint16_t pre_skip;
  uint32_t input_sample_rate;
  int16_t output_gain_q8;
  uint8_t mapping_family;
};

struct opus_packet_probe {
  uint8_t config;
  int mode;
  int stereo;
  uint8_t code;
  uint8_t frame_count;
  uint32_t frame_duration_us;
};

int vp9_probe_frame_header(const uint8_t *data, size_t len,
                           struct vp9_frame_probe *out);
int opus_probe_head(const uint8_t *data, size_t len,
                    struct opus_head_probe *out);
int opus_probe_packet_toc(const uint8_t *data, size_t len,
                          struct opus_packet_probe *out);

#endif /* CAPY_CODECS_VP9_OPUS_PROBE_H */

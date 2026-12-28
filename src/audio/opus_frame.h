/*
 * src/audio/opus_frame.h — RFC 6716 §3 TOC/packet framing, RFC 7845 OpusHead,
 * Ogg-Opus and WebM A_OPUS packet extractors.
 */
#ifndef CAPY_CODECS_OPUS_FRAME_H
#define CAPY_CODECS_OPUS_FRAME_H

#include "capy_audio.h"
#include "internal/ogg_reader.h"

#define CAPY_OPUS_MAX_FRAMES_PER_PKT 48u
#define CAPY_OPUS_MAX_PKT_SAMPLES 5760u /* 120 ms at 48 kHz */
#define CAPY_OPUS_MAX_CHANNELS 8u

enum capy_opus_mode {
  CAPY_OPUS_MODE_SILK = 0,
  CAPY_OPUS_MODE_HYBRID = 1,
  CAPY_OPUS_MODE_CELT = 2
};

enum capy_opus_bandwidth {
  CAPY_OPUS_BW_NB = 0,  /* 4 kHz */
  CAPY_OPUS_BW_MB = 1,  /* 6 kHz */
  CAPY_OPUS_BW_WB = 2,  /* 8 kHz */
  CAPY_OPUS_BW_SWB = 3, /* 12 kHz */
  CAPY_OPUS_BW_FB = 4   /* 20 kHz */
};

struct capy_opus_toc {
  uint8_t raw;
  uint8_t config;
  uint8_t stereo;
  uint8_t code;
  enum capy_opus_mode mode;
  enum capy_opus_bandwidth bw;
  uint32_t frame_samples; /* at 48 kHz: 120, 240, 480, 960, 1920, 2880 */
};

struct capy_opus_packet {
  struct capy_opus_toc toc;
  uint8_t vbr;
  uint8_t has_padding;
  uint32_t padding_bytes;
  uint32_t frame_count;
  const uint8_t *frames[CAPY_OPUS_MAX_FRAMES_PER_PKT];
  uint32_t frame_lens[CAPY_OPUS_MAX_FRAMES_PER_PKT];
  uint32_t total_samples; /* frame_count * toc.frame_samples at 48 kHz */
};

struct capy_opus_head {
  uint8_t version;
  uint8_t channels;
  uint16_t pre_skip;          /* at 48 kHz */
  uint32_t input_sample_rate; /* informational */
  int16_t output_gain;        /* Q8 dB (signed) */
  uint8_t mapping_family;
  uint8_t stream_count;
  uint8_t coupled_count;
  uint8_t mapping[CAPY_OPUS_MAX_CHANNELS];
};

/* Parse RFC 6716 §3.1 TOC byte. */
int capy_opus_parse_toc(uint8_t toc_byte, struct capy_opus_toc *out);

/* Parse RFC 6716 §3.2 packet framing (codes 0/1/2/3, CBR/VBR, padding, <=120ms). */
int capy_opus_parse_packet(const uint8_t *data, size_t size,
                           struct capy_opus_packet *out);

/* Parse RFC 7845 §5.1 OpusHead header (family 0 and family 1 up to 8ch). */
int capy_opus_parse_head(const uint8_t *data, size_t size,
                         struct capy_opus_head *out);

/* Ogg-Opus container reader wrapping capy_ogg_reader. */
struct capy_opus_ogg {
  struct capy_ogg_reader ogg;
  struct capy_opus_head head;
  uint64_t end_granule;
  int has_end_granule;
  int headers_done;
  int ended;
};

int capy_opus_ogg_init(struct capy_opus_ogg *r, const uint8_t *data, size_t size,
                       const struct capy_audio_limits *limits,
                       uint8_t *scratch, size_t scratch_cap);

/* Returns 1 with packet in scratch (*pkt_len), 0 on verified EOS, <0 error. */
int capy_opus_ogg_next(struct capy_opus_ogg *r, uint8_t *scratch,
                       size_t scratch_cap, size_t *pkt_len,
                       uint64_t *out_granule, int *out_has_granule);

/* WebM/Matroska A_OPUS track info (pure src/audio/ EBML parser). */
struct capy_opus_webm_info {
  struct capy_opus_head head;
  uint64_t track_num;
  uint64_t codec_delay_ns;
  uint64_t seek_preroll_ns;
  uint32_t pre_skip_48k;     /* CodecDelay in 48kHz samples (or head.pre_skip) */
  uint32_t seek_preroll_48k;
  size_t seg_pos;
  size_t seg_end;
};

int capy_opus_webm_parse(const uint8_t *data, size_t size,
                         const struct capy_audio_limits *limits,
                         struct capy_opus_webm_info *out);

typedef int (*capy_opus_packet_cb)(const uint8_t *pkt, size_t len,
                                   int64_t discard_padding_ns, void *ctx);

/* Iterate all A_OPUS packets in WebM Clusters with fail-closed bounds. */
int capy_opus_webm_iterate(const uint8_t *data, size_t size,
                           const struct capy_opus_webm_info *info,
                           uint32_t max_packets,
                           capy_opus_packet_cb cb, void *ctx);

/* Probe container type: 1 = Ogg-Opus, 2 = WebM A_OPUS, 0 = neither/unknown. */
int capy_opus_probe_container(const uint8_t *data, size_t size);

#endif /* CAPY_CODECS_OPUS_FRAME_H */

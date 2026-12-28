/*
 * src/audio/opus_decode.h — Freestanding RFC 6716 / RFC 7845 Opus decoder API.
 * Userland-only (CAPY_AUDIO_OPUS_SRCS); pure C11, injected allocator only.
 * Fail-closed: returns CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT for SILK/Hybrid frames
 * so callers never mistake silence for decoded speech.
 */
#ifndef CAPY_CODECS_OPUS_DECODE_H
#define CAPY_CODECS_OPUS_DECODE_H

#include "capy_audio.h"
#include "opus_frame.h"
#include "opus_celt.h"

struct capy_opus_decoder {
  struct capy_audio_allocator alloc;
  int channels;
  int16_t output_gain_q8;
  float output_gain_lin;
  struct capy_opus_celt_dec *celt;
  float *frame_buf; /* CAPY_OPUS_MAX_PKT_SAMPLES * channels */
};

int capy_opus_codec_supported(void);

int capy_opus_decoder_create(struct capy_opus_decoder **out,
                             int channels,
                             int16_t output_gain_q8,
                             const struct capy_audio_allocator *alloc);

void capy_opus_decoder_destroy(struct capy_opus_decoder *dec);

/*
 * Decode one Opus packet (possibly multi-frame up to 120 ms) to interleaved S16.
 * Returns number of 48 kHz frames written on success (>= 0), or negative
 * capy_audio_error. Returns CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT on SILK/Hybrid.
 */
int capy_opus_decoder_decode_s16(struct capy_opus_decoder *dec,
                                 const uint8_t *packet, size_t packet_len,
                                 int16_t *pcm_out, size_t max_frames);

/* Container query/decode for Ogg-Opus and WebM A_OPUS. */
int capy_opus_query_memory(const uint8_t *data, size_t size,
                           const struct capy_audio_limits *limits,
                           struct capy_audio_metadata *out_metadata);

int capy_opus_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_audio_allocator *allocator,
                            const struct capy_audio_limits *limits,
                            struct capy_audio_pcm *out);

#endif /* CAPY_CODECS_OPUS_DECODE_H */

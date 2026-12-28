/*
 * src/audio/flac_decode.h — Freestanding RFC 9639 FLAC audio decoder.
 * Pure C11, zero malloc/stdio/<math.h>; injected allocator only.
 * Kept userland-only (CAPY_AUDIO_FLAC_SRCS) to protect kernel size budget.
 */
#ifndef CAPY_CODECS_FLAC_DECODE_H
#define CAPY_CODECS_FLAC_DECODE_H

#include "capy_audio.h"

int capy_flac_codec_supported(void);
int capy_flac_query_memory(const uint8_t *data, size_t size,
                           const struct capy_audio_limits *limits,
                           struct capy_audio_metadata *out_metadata);
int capy_flac_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_audio_allocator *allocator,
                            const struct capy_audio_limits *limits,
                            struct capy_audio_pcm *out);

#endif /* CAPY_CODECS_FLAC_DECODE_H */

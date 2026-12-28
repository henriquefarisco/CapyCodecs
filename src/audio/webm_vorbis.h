/*
 * src/audio/webm_vorbis.h — Decoupled WebM/Matroska A_VORBIS audio decoder.
 * Lives purely inside src/audio/ (reusing vorbis_*); zero src/video/ coupling.
 * Kept userland-only (CAPY_AUDIO_WEBM_VORBIS_SRCS) to protect kernel size budget.
 */
#ifndef CAPY_CODECS_WEBM_VORBIS_H
#define CAPY_CODECS_WEBM_VORBIS_H

#include "capy_audio.h"

int capy_webm_vorbis_codec_supported(void);
int capy_webm_vorbis_query_memory(const uint8_t *data, size_t size,
                                  const struct capy_audio_limits *limits,
                                  struct capy_audio_metadata *out_metadata);
int capy_webm_vorbis_decode_memory(const uint8_t *data, size_t size,
                                   const struct capy_audio_allocator *allocator,
                                   const struct capy_audio_limits *limits,
                                   struct capy_audio_pcm *out);

#endif /* CAPY_CODECS_WEBM_VORBIS_H */

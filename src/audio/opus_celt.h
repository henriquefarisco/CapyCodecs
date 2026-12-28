/*
 * src/audio/opus_celt.h — Freestanding RFC 6716 §4.3 CELT 48 kHz decoder core.
 * Pure C11, injected allocator only, zero static mutable state, zero <math.h>.
 */
#ifndef CAPY_CODECS_OPUS_CELT_H
#define CAPY_CODECS_OPUS_CELT_H

#include "capy_audio.h"
#include "opus_frame.h"
#include "opus_mdct.h"
#include "opus_ec.h"
#include "internal/opus_celt_tables.h"

struct capy_opus_celt_dec {
  struct capy_audio_allocator alloc;
  int stream_channels;
  float window[CAPY_CELT_OVERLAP];
  float old_band_e[2][CAPY_CELT_NB_BANDS];
  float old_log_e[2][CAPY_CELT_NB_BANDS];
  float old_log_e2[2][CAPY_CELT_NB_BANDS];
  float background_log_e[2][CAPY_CELT_NB_BANDS];
  float preemph_mem_d[2];
  float overlap[2][CAPY_CELT_OVERLAP];
  float postfilter_buf[2][CAPY_CELT_COMBFILTER_MAXPERIOD + CAPY_CELT_MAX_FRAME];
  int postfilter_period;
  int postfilter_period_old;
  float postfilter_gain;
  float postfilter_gain_old;
  int postfilter_tapset;
  int postfilter_tapset_old;
  uint32_t rng;
  int last_coded_bands;
  int start_band;
  int end_band;
  int last_ec_error;
  int last_tell_bits;
  int last_storage_bits;
  /* Heap-owned scratch (keeps ring-3 stack tiny). */
  struct capy_opus_mdct_scratch mdct_scratch;
  float freq[2][CAPY_CELT_MAX_FRAME];
  float imdct_buf[CAPY_CELT_MAX_FRAME * 2];
  float band_e[2][CAPY_CELT_NB_BANDS];
  float fine_e[2][CAPY_CELT_NB_BANDS];
  float tmp_vec[CAPY_CELT_MAX_FRAME];
  uint32_t cwrs_row[177];
};

/* Allocate & initialize a 48 kHz CELT decoder instance via `alloc`. */
int capy_opus_celt_init(struct capy_opus_celt_dec **out,
                        int channels,
                        const struct capy_audio_allocator *alloc);

void capy_opus_celt_reset(struct capy_opus_celt_dec *dec);

void capy_opus_celt_destroy(struct capy_opus_celt_dec *dec);

/*
 * Decode one CELT 48 kHz frame (L in {120, 240, 480, 960}).
 * Output is interleaved float PCM of length frame_size * out_channels.
 */
int capy_opus_celt_decode_frame(struct capy_opus_celt_dec *dec,
                                const uint8_t *data, uint32_t len,
                                uint32_t frame_size,
                                int frame_channels,
                                enum capy_opus_bandwidth bw,
                                int out_channels,
                                float *pcm_out);

/* Public CWRS / PVQ helpers (exposed for unit tests). */
uint32_t capy_opus_cwrs_count(int n, int k, uint32_t *row_buf);
void capy_opus_cwrs_unindex(int n, int k, uint32_t idx, int32_t *y,
                            uint32_t *row_buf);
int capy_opus_alg_unquant(struct capy_opus_ec_dec *dec, float *x, int n, int k,
                          int spread, int block_count, float gain,
                          uint32_t *row_buf);

#endif /* CAPY_CODECS_OPUS_CELT_H */

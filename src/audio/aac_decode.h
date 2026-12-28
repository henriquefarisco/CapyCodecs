/*
 * src/audio/aac_decode.h — Freestanding ISO/IEC 14496-3 AAC-LC decoder.
 * Zero <math.h>, zero malloc, zero stdio; caller supplies state buffer.
 */
#ifndef CAPY_CODECS_AAC_DECODE_H
#define CAPY_CODECS_AAC_DECODE_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_AAC_OK 0
#define CAPY_AAC_ERR_INVALID_ARGUMENT (-1)
#define CAPY_AAC_ERR_UNSUPPORTED (-2)
#define CAPY_AAC_ERR_CORRUPT (-3)
#define CAPY_AAC_ERR_TRUNCATED (-4)
#define CAPY_AAC_ERR_LIMIT (-5)

#define CAPY_AAC_MAX_CH 2u
#define CAPY_AAC_FRAME_SAMPLES 1024u

struct capy_aac_ics {
  uint8_t window_sequence; /* 0=ONLY_LONG, 1=LONG_START, 2=EIGHT_SHORT, 3=LONG_STOP */
  uint8_t window_shape;    /* 0=Sine, 1=KBD */
  uint8_t max_sfb;
  uint8_t num_windows;
  uint8_t num_window_groups;
  uint8_t group_len[8];
  uint8_t num_swb;
  uint8_t swb_offset_max;
  uint8_t sect_cb[8][64];
  uint8_t sect_start[8][64];
  uint8_t sect_end[8][64];
  uint8_t sfb_cb[8][64];
  uint8_t num_sec[8];
  int16_t sf[8][64];
  uint8_t tns_present;
  uint8_t tns_n_filt[8];
  uint8_t tns_coef_res[8];
  uint8_t tns_length[8][4];
  uint8_t tns_order[8][4];
  uint8_t tns_direction[8][4];
  float tns_lpc[8][4][21];
  uint8_t pulse_present;
  uint8_t pulse_count;
  uint8_t pulse_start_sfb;
  uint8_t pulse_offset[4];
  uint8_t pulse_amp[4];
  uint8_t ms_used[8][64];
  float coef[1024];
};

struct capy_aac_dec {
  int initialized;
  uint32_t sample_rate;
  uint8_t sfreq_idx;
  uint8_t channels;
  uint32_t rng;
  uint8_t prev_win_seq[CAPY_AAC_MAX_CH];
  uint8_t prev_win_shape[CAPY_AAC_MAX_CH];
  float overlap[CAPY_AAC_MAX_CH][1024];
  float win_long_sin[2048];
  float win_long_kbd[2048];
  float win_short_sin[256];
  float win_short_kbd[256];
  float pow43_lut[256];
  float gain_lut[4];
  float fft512_re[512];
  float fft512_im[512];
  float fft64_re[64];
  float fft64_im[64];
  float time_buf[2048];
  struct capy_aac_ics ics[2];
};

int capy_aac_codec_supported(void);
int capy_aac_init(struct capy_aac_dec *dec, uint32_t sample_rate,
                  uint8_t channels);
int capy_aac_decode_frame(struct capy_aac_dec *dec, const uint8_t *frame,
                          size_t len, int16_t *pcm_out, size_t pcm_cap_frames,
                          size_t *out_frames);
int capy_aac_decode_mp4_to_wav(struct capy_aac_dec *dec, const uint8_t *mp4,
                               size_t mp4_len, uint8_t *wav_out,
                               size_t wav_cap, size_t *wav_len_out,
                               uint32_t max_seconds);

#endif /* CAPY_CODECS_AAC_DECODE_H */

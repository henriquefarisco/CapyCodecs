/*
 * src/audio/opus_mdct.h — Exact CELT 48 kHz IMDCT and overlap-add windowing.
 * Supports frame sizes L in {120, 240, 480, 960} (MDCT length N = 2*L).
 * Pure C11 freestanding, zero malloc, zero <math.h>, zero static mutable state.
 */
#ifndef CAPY_CODECS_OPUS_MDCT_H
#define CAPY_CODECS_OPUS_MDCT_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_OPUS_CELT_MAX_FRAME 960u
#define CAPY_OPUS_CELT_OVERLAP 120u

/* Scratch required for IMDCT: 2 * (L/2) = L floats for re/im (max 960). */
struct capy_opus_mdct_scratch {
  float re[CAPY_OPUS_CELT_MAX_FRAME / 2u];
  float im[CAPY_OPUS_CELT_MAX_FRAME / 2u];
  float tmp_re[CAPY_OPUS_CELT_MAX_FRAME / 2u];
  float tmp_im[CAPY_OPUS_CELT_MAX_FRAME / 2u];
};

/*
 * Unitary inverse MDCT matching RFC 6716 §4.3.6 for L in {120, 240, 480, 960}.
 * Input:  spec[0..L-1] (spectral coefficients).
 * Output: out[0..2*L-1] (time-domain MDCT frame, pre-window).
 * Scaling: with scale = 2.0f / (float)L, a forward MDCT with analysis window
 *          CELT_WINDOW yields exact TDAC reconstruction after overlap-add.
 * Wait: caller passes `scale` (for RFC 6716 CELT synthesis pass 1.0f or 2/L).
 */
int capy_opus_imdct(const float *spec, float *out, uint32_t frame_size,
                    float scale, struct capy_opus_mdct_scratch *scratch);

/* Compute the exact RFC 6716 §4.3.6 120-sample overlap window:
 * w[n] = sin(pi/2 * sin^2(pi/2 * (n + 0.5) / 120)). */
void capy_opus_build_celt_window(float out[CAPY_OPUS_CELT_OVERLAP]);

/* Apply CELT synthesis window + overlap-add into pcm[0..frame_size-1],
 * updating overlap[0..119] with the tail of the current IMDCT output.
 * For transient short blocks, caller passes num_blocks = 1 << LM and
 * short_size = 120, calling per short block or using the helper below. */
void capy_opus_celt_ola(const float *imdct_out, uint32_t frame_size,
                        const float window[CAPY_OPUS_CELT_OVERLAP],
                        float overlap[CAPY_OPUS_CELT_OVERLAP],
                        float *pcm_out);

#endif /* CAPY_CODECS_OPUS_MDCT_H */

/*
 * src/video/vp9_txfm.h — Pure C11 freestanding VP9 inverse transforms
 * (4x4, 8x8, 16x16, 32x32 IDCT, 4/8/16 IADST, 4x4 lossless WHT; spec §8.7).
 */
#ifndef CAPY_CODECS_VP9_TXFM_H
#define CAPY_CODECS_VP9_TXFM_H

#include <stdint.h>

/* Performs 2D inverse transform on `dequant[n0*n0]` (where n0 = 4 << tx_sz),
 * adds residual to `dst` with stride `stride`, and clamps to [0, 255].
 * `dequant` is modified in place. */
void vp9_itxfm_2d_add_8bit(int tx_sz, int tx_type, int lossless,
                           int32_t *dequant, uint8_t *dst, uint32_t stride);

/* High bit-depth variant (bd = 8 or 10) for uint16_t destination planes. */
void vp9_itxfm_2d_add_hbd(int tx_sz, int tx_type, int lossless, int bd,
                          int32_t *dequant, uint16_t *dst, uint32_t stride);

#endif /* CAPY_CODECS_VP9_TXFM_H */

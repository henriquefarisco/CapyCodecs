/*
 * src/video/vp9_intra.h — Pure C11 freestanding VP9 8-bit intra prediction
 * (all 10 modes: DC, V, H, TM, D45, D135, D117, D153, D207, D63; spec §8.5.1).
 */
#ifndef CAPY_CODECS_VP9_INTRA_H
#define CAPY_CODECS_VP9_INTRA_H

#include <stdint.h>

void vp9_intra_predict_8bit(int mode, int tx_sz, int have_left, int have_above,
                            int not_on_right, uint8_t *plane, uint32_t stride,
                            uint32_t x, uint32_t y, uint32_t max_x,
                            uint32_t max_y);

#endif /* CAPY_CODECS_VP9_INTRA_H */

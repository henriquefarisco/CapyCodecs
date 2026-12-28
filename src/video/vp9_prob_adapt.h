/*
 * src/video/vp9_prob_adapt.h — Pure C11 freestanding VP9 frame probability
 * context state, syntax counting buffers, and §8.4 backward adaptation.
 */
#ifndef CAPY_CODECS_VP9_PROB_ADAPT_H
#define CAPY_CODECS_VP9_PROB_ADAPT_H

#include "vp9_header.h"
#include <stdint.h>

struct vp9_frame_probs {
  uint8_t tx_8x8[2][1];
  uint8_t tx_16x16[2][2];
  uint8_t tx_32x32[2][3];
  uint8_t skip_probs[3];
  uint8_t inter_mode_probs[7][3];
  uint8_t interp_filter_probs[4][2];
  uint8_t is_inter_probs[4];
  uint8_t comp_mode_prob[5];
  uint8_t comp_ref_prob[5];
  uint8_t single_ref_prob[5][2];
  uint8_t y_mode_probs[4][9];
  uint8_t uv_mode_probs[10][9];
  uint8_t partition_probs[16][3];
  uint8_t coef_probs[4][2][2][6][6][3];
  struct vp9_mv_probs mv;
};

struct vp9_prob_counts {
  uint32_t intra_mode[4][10];
  uint32_t uv_mode[10][10];
  uint32_t partition[16][4];
  uint32_t interp_filter[4][3];
  uint32_t inter_mode[7][4];
  uint32_t tx_size[4][2][4];
  uint32_t is_inter[4][2];
  uint32_t comp_mode[5][2];
  uint32_t single_ref[5][2][2];
  uint32_t comp_ref[5][2];
  uint32_t skip[3][2];
  uint32_t mv_joint[4];
  uint32_t mv_sign[2][2];
  uint32_t mv_class[2][11];
  uint32_t mv_class0_bit[2][2];
  uint32_t mv_class0_fr[2][2][4];
  uint32_t mv_class0_hp[2][2];
  uint32_t mv_bits[2][10][2];
  uint32_t mv_fr[2][4];
  uint32_t mv_hp[2][2];
  uint32_t token[4][2][2][6][6][3];
  uint32_t more_coefs[4][2][2][6][6][2];
};

void vp9_probs_load_defaults(struct vp9_frame_probs *p);
void vp9_probs_copy_main(struct vp9_frame_probs *dst,
                         const struct vp9_frame_probs *src);
void vp9_probs_copy_tx_skip(struct vp9_frame_probs *dst,
                            const struct vp9_frame_probs *src);
void vp9_probs_clear_counts(struct vp9_prob_counts *c);
void vp9_probs_adapt_coef(struct vp9_frame_probs *p,
                          const struct vp9_prob_counts *c,
                          int frame_is_intra, int last_was_keyframe);
void vp9_probs_adapt_noncoef(struct vp9_frame_probs *p,
                             const struct vp9_prob_counts *c,
                             int interp_filter, int tx_mode,
                             int allow_high_precision_mv);

#endif /* CAPY_CODECS_VP9_PROB_ADAPT_H */

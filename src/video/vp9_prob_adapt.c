/*
 * src/video/vp9_prob_adapt.c — Pure C11 freestanding VP9 §8.3 / §8.4 backward
 * probability adaptation.
 */
#include "vp9_prob_adapt.h"
#include "vp9_probs.h"
#include "vp9_inter.h"

static void pa_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

static void pa_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

void vp9_probs_load_defaults(struct vp9_frame_probs *p) {
  pa_copy(p->tx_8x8, vp9_default_tx_8x8_probs, sizeof(p->tx_8x8));
  pa_copy(p->tx_16x16, vp9_default_tx_16x16_probs, sizeof(p->tx_16x16));
  pa_copy(p->tx_32x32, vp9_default_tx_32x32_probs, sizeof(p->tx_32x32));
  pa_copy(p->skip_probs, vp9_default_skip_prob, sizeof(p->skip_probs));
  pa_copy(p->inter_mode_probs, vp9_default_inter_mode_probs,
          sizeof(p->inter_mode_probs));
  pa_copy(p->interp_filter_probs, vp9_default_interp_filter_probs,
          sizeof(p->interp_filter_probs));
  pa_copy(p->is_inter_probs, vp9_default_is_inter_prob,
          sizeof(p->is_inter_probs));
  pa_copy(p->comp_mode_prob, vp9_default_comp_mode_prob,
          sizeof(p->comp_mode_prob));
  pa_copy(p->comp_ref_prob, vp9_default_comp_ref_prob,
          sizeof(p->comp_ref_prob));
  pa_copy(p->single_ref_prob, vp9_default_single_ref_prob,
          sizeof(p->single_ref_prob));
  pa_copy(p->y_mode_probs, vp9_default_y_mode_probs, sizeof(p->y_mode_probs));
  pa_copy(p->uv_mode_probs, vp9_default_uv_mode_probs, sizeof(p->uv_mode_probs));
  pa_copy(p->partition_probs, vp9_default_partition_probs,
          sizeof(p->partition_probs));
  pa_copy(p->coef_probs, vp9_default_coef_probs, sizeof(p->coef_probs));
  pa_copy(p->mv.joints, vp9_default_mv_joint_probs, sizeof(p->mv.joints));
  pa_copy(p->mv.sign, vp9_default_mv_sign_prob, sizeof(p->mv.sign));
  pa_copy(p->mv.classes, vp9_default_mv_class_probs, sizeof(p->mv.classes));
  p->mv.class0[0][0] = vp9_default_mv_class0_bit_prob[0];
  p->mv.class0[1][0] = vp9_default_mv_class0_bit_prob[1];
  pa_copy(p->mv.bits, vp9_default_mv_bits_prob, sizeof(p->mv.bits));
  pa_copy(p->mv.class0_fp, vp9_default_mv_class0_fr_probs,
          sizeof(p->mv.class0_fp));
  pa_copy(p->mv.fp, vp9_default_mv_fr_probs, sizeof(p->mv.fp));
  pa_copy(p->mv.class0_hp, vp9_default_mv_class0_hp_prob,
          sizeof(p->mv.class0_hp));
  pa_copy(p->mv.hp, vp9_default_mv_hp_prob, sizeof(p->mv.hp));
}

void vp9_probs_copy_main(struct vp9_frame_probs *dst,
                         const struct vp9_frame_probs *src) {
  pa_copy(dst->inter_mode_probs, src->inter_mode_probs,
          sizeof(dst->inter_mode_probs));
  pa_copy(dst->interp_filter_probs, src->interp_filter_probs,
          sizeof(dst->interp_filter_probs));
  pa_copy(dst->is_inter_probs, src->is_inter_probs,
          sizeof(dst->is_inter_probs));
  pa_copy(dst->comp_mode_prob, src->comp_mode_prob,
          sizeof(dst->comp_mode_prob));
  pa_copy(dst->comp_ref_prob, src->comp_ref_prob, sizeof(dst->comp_ref_prob));
  pa_copy(dst->single_ref_prob, src->single_ref_prob,
          sizeof(dst->single_ref_prob));
  pa_copy(dst->y_mode_probs, src->y_mode_probs, sizeof(dst->y_mode_probs));
  pa_copy(dst->uv_mode_probs, src->uv_mode_probs, sizeof(dst->uv_mode_probs));
  pa_copy(dst->partition_probs, src->partition_probs,
          sizeof(dst->partition_probs));
  pa_copy(dst->coef_probs, src->coef_probs, sizeof(dst->coef_probs));
  dst->mv = src->mv;
}

void vp9_probs_copy_tx_skip(struct vp9_frame_probs *dst,
                            const struct vp9_frame_probs *src) {
  pa_copy(dst->tx_8x8, src->tx_8x8, sizeof(dst->tx_8x8));
  pa_copy(dst->tx_16x16, src->tx_16x16, sizeof(dst->tx_16x16));
  pa_copy(dst->tx_32x32, src->tx_32x32, sizeof(dst->tx_32x32));
  pa_copy(dst->skip_probs, src->skip_probs, sizeof(dst->skip_probs));
}

void vp9_probs_clear_counts(struct vp9_prob_counts *c) {
  pa_zero(c, sizeof(*c));
}

static uint8_t merge_prob(uint8_t pre_prob, uint32_t ct0, uint32_t ct1,
                          uint32_t count_sat, uint32_t max_factor) {
  uint32_t den = ct0 + ct1;
  uint32_t prob, count, factor;
  if (den == 0u) {
    prob = 128u;
  } else {
    uint64_t num = (uint64_t)ct0 * 256u + (uint64_t)(den >> 1);
    uint64_t q = num / den;
    if (q < 1u) q = 1u;
    if (q > 255u) q = 255u;
    prob = (uint32_t)q;
  }
  count = (den < count_sat) ? den : count_sat;
  factor = (max_factor * count) / count_sat;
  return (uint8_t)(((uint32_t)pre_prob * (256u - factor) + prob * factor + 128u) >> 8);
}

static uint32_t merge_probs(const int8_t *tree, int i, uint8_t *probs,
                            const uint32_t *counts, uint32_t count_sat,
                            uint32_t max_factor) {
  int s = tree[i];
  int r = tree[i + 1];
  uint32_t left = (s <= 0) ? counts[-s]
                           : merge_probs(tree, s, probs, counts, count_sat, max_factor);
  uint32_t right = (r <= 0) ? counts[-r]
                            : merge_probs(tree, r, probs, counts, count_sat, max_factor);
  probs[i >> 1] = merge_prob(probs[i >> 1], left, right, count_sat, max_factor);
  return left + right;
}

static uint8_t adapt_prob(uint8_t prob, const uint32_t ct[2]) {
  return merge_prob(prob, ct[0], ct[1], 20u, 128u);
}

static void adapt_probs(const int8_t *tree, uint8_t *probs,
                        const uint32_t *counts) {
  (void)merge_probs(tree, 0, probs, counts, 20u, 128u);
}

void vp9_probs_adapt_coef(struct vp9_frame_probs *p,
                          const struct vp9_prob_counts *c,
                          int frame_is_intra, int last_was_keyframe) {
  static const int8_t k_small_tok_tree[6] = { 0, 0, 0, 4, -1, -2 };
  static const int8_t k_bin_tree[2] = { 0, -1 };
  uint32_t upd = (!frame_is_intra && last_was_keyframe) ? 128u : 112u;
  int t, i, j, k, l;

  for (t = 0; t < 4; ++t) {
    for (i = 0; i < 2; ++i) {
      for (j = 0; j < 2; ++j) {
        for (k = 0; k < 6; ++k) {
          int max_l = (k == 0) ? 3 : 6;
          for (l = 0; l < max_l; ++l) {
            (void)merge_probs(k_small_tok_tree, 2, p->coef_probs[t][i][j][k][l],
                              c->token[t][i][j][k][l], 24u, upd);
            (void)merge_probs(k_bin_tree, 0, p->coef_probs[t][i][j][k][l],
                              c->more_coefs[t][i][j][k][l], 24u, upd);
          }
        }
      }
    }
  }
}

void vp9_probs_adapt_noncoef(struct vp9_frame_probs *p,
                             const struct vp9_prob_counts *c,
                             int interp_filter, int tx_mode,
                             int allow_high_precision_mv) {
  int i, j;
  for (i = 0; i < 4; ++i) p->is_inter_probs[i] = adapt_prob(p->is_inter_probs[i], c->is_inter[i]);
  for (i = 0; i < 5; ++i) p->comp_mode_prob[i] = adapt_prob(p->comp_mode_prob[i], c->comp_mode[i]);
  for (i = 0; i < 5; ++i) p->comp_ref_prob[i] = adapt_prob(p->comp_ref_prob[i], c->comp_ref[i]);
  for (i = 0; i < 5; ++i) {
    for (j = 0; j < 2; ++j) {
      p->single_ref_prob[i][j] = adapt_prob(p->single_ref_prob[i][j], c->single_ref[i][j]);
    }
  }
  for (i = 0; i < 7; ++i) adapt_probs(vp9_inter_mode_tree, p->inter_mode_probs[i], c->inter_mode[i]);
  for (i = 0; i < 4; ++i) adapt_probs(vp9_intra_mode_tree, p->y_mode_probs[i], c->intra_mode[i]);
  for (i = 0; i < 10; ++i) adapt_probs(vp9_intra_mode_tree, p->uv_mode_probs[i], c->uv_mode[i]);
  for (i = 0; i < 16; ++i) adapt_probs(vp9_partition_tree, p->partition_probs[i], c->partition[i]);
  for (i = 0; i < 3; ++i) p->skip_probs[i] = adapt_prob(p->skip_probs[i], c->skip[i]);
  if (interp_filter == VP9_FILTER_SWITCHABLE) {
    for (i = 0; i < 4; ++i) adapt_probs(vp9_interp_filter_tree, p->interp_filter_probs[i], c->interp_filter[i]);
  }
  if (tx_mode == VP9_TX_MODE_SELECT) {
    for (i = 0; i < 2; ++i) {
      adapt_probs(vp9_tx_size_8_tree, p->tx_8x8[i], c->tx_size[VP9_TX_8X8][i]);
      adapt_probs(vp9_tx_size_16_tree, p->tx_16x16[i], c->tx_size[VP9_TX_16X16][i]);
      adapt_probs(vp9_tx_size_32_tree, p->tx_32x32[i], c->tx_size[VP9_TX_32X32][i]);
    }
  }
  adapt_probs(vp9_mv_joint_tree, p->mv.joints, c->mv_joint);
  for (i = 0; i < 2; ++i) {
    p->mv.sign[i] = adapt_prob(p->mv.sign[i], c->mv_sign[i]);
    adapt_probs(vp9_mv_class_tree, p->mv.classes[i], c->mv_class[i]);
    p->mv.class0[i][0] = adapt_prob(p->mv.class0[i][0], c->mv_class0_bit[i]);
    for (j = 0; j < 10; ++j) p->mv.bits[i][j] = adapt_prob(p->mv.bits[i][j], c->mv_bits[i][j]);
    for (j = 0; j < 2; ++j) adapt_probs(vp9_mv_fr_tree, p->mv.class0_fp[i][j], c->mv_class0_fr[i][j]);
    adapt_probs(vp9_mv_fr_tree, p->mv.fp[i], c->mv_fr[i]);
    if (allow_high_precision_mv) {
      p->mv.class0_hp[i] = adapt_prob(p->mv.class0_hp[i], c->mv_class0_hp[i]);
      p->mv.hp[i] = adapt_prob(p->mv.hp[i], c->mv_hp[i]);
    }
  }
}

/*
 * src/video/vp9_probs.h — Pure C11 freestanding VP9 specification tables,
 * entropy trees, scan orders, quantization lookups, and default probabilities
 * (VP9 Bitstream & Decoding Process Specification v0.6 §6.3, §6.4, §8.6, §9.3, §10).
 */
#ifndef CAPY_CODECS_VP9_PROBS_H
#define CAPY_CODECS_VP9_PROBS_H

#include <stdint.h>

enum vp9_block_size {
  VP9_BLOCK_4X4 = 0,
  VP9_BLOCK_4X8 = 1,
  VP9_BLOCK_8X4 = 2,
  VP9_BLOCK_8X8 = 3,
  VP9_BLOCK_8X16 = 4,
  VP9_BLOCK_16X8 = 5,
  VP9_BLOCK_16X16 = 6,
  VP9_BLOCK_16X32 = 7,
  VP9_BLOCK_32X16 = 8,
  VP9_BLOCK_32X32 = 9,
  VP9_BLOCK_32X64 = 10,
  VP9_BLOCK_64X32 = 11,
  VP9_BLOCK_64X64 = 12,
  VP9_BLOCK_SIZES = 13,
  VP9_BLOCK_INVALID = 13
};

enum vp9_partition {
  VP9_PARTITION_NONE = 0,
  VP9_PARTITION_HORZ = 1,
  VP9_PARTITION_VERT = 2,
  VP9_PARTITION_SPLIT = 3
};

enum vp9_tx_size {
  VP9_TX_4X4 = 0,
  VP9_TX_8X8 = 1,
  VP9_TX_16X16 = 2,
  VP9_TX_32X32 = 3
};

enum vp9_tx_type {
  VP9_DCT_DCT = 0,
  VP9_ADST_DCT = 1,
  VP9_DCT_ADST = 2,
  VP9_ADST_ADST = 3
};

enum vp9_intra_mode {
  VP9_DC_PRED = 0,
  VP9_V_PRED = 1,
  VP9_H_PRED = 2,
  VP9_D45_PRED = 3,
  VP9_D135_PRED = 4,
  VP9_D117_PRED = 5,
  VP9_D153_PRED = 6,
  VP9_D207_PRED = 7,
  VP9_D63_PRED = 8,
  VP9_TM_PRED = 9
};

enum vp9_seg_level {
  VP9_SEG_LVL_ALT_Q = 0,
  VP9_SEG_LVL_ALT_L = 1,
  VP9_SEG_LVL_REF_FRAME = 2,
  VP9_SEG_LVL_SKIP = 3
};

enum vp9_token {
  VP9_ZERO_TOKEN = 0,
  VP9_ONE_TOKEN = 1,
  VP9_TWO_TOKEN = 2,
  VP9_THREE_TOKEN = 3,
  VP9_FOUR_TOKEN = 4,
  VP9_DCT_VAL_CAT1 = 5,
  VP9_DCT_VAL_CAT2 = 6,
  VP9_DCT_VAL_CAT3 = 7,
  VP9_DCT_VAL_CAT4 = 8,
  VP9_DCT_VAL_CAT5 = 9,
  VP9_DCT_VAL_CAT6 = 10
};

/* Section 6.3.5 */
extern const uint8_t vp9_inv_map_table[255];

/* Section 8.6.1 (8-bit Profile 0 row + 10/12-bit rows) */
extern const uint16_t vp9_dc_qlookup[3][256];
extern const uint16_t vp9_ac_qlookup[3][256];

/* Section 8.7.1.1 */
extern const int16_t vp9_cos64_lookup[33];

/* Section 10.1 scan tables: [0]=default, [1]=col, [2]=row */
extern const uint8_t vp9_scan_4x4[3][16];
extern const uint8_t vp9_scan_8x8[3][64];
extern const uint16_t vp9_scan_16x16[3][256];
extern const uint16_t vp9_scan_32x32[1024];

/* Section 10.3 */
extern const uint8_t vp9_pareto_table[128][8];

/* Section 10.4 keyframe fixed probs */
extern const uint8_t vp9_kf_partition_probs[16][3];
extern const uint8_t vp9_kf_y_mode_probs[10][10][9];
extern const uint8_t vp9_kf_uv_mode_probs[10][9];

/* Section 10.5 default adaptive probs */
extern const uint8_t vp9_default_partition_probs[16][3];
extern const uint8_t vp9_default_y_mode_probs[4][9];
extern const uint8_t vp9_default_uv_mode_probs[10][9];
extern const uint8_t vp9_default_skip_prob[3];
extern const uint8_t vp9_default_is_inter_prob[4];
extern const uint8_t vp9_default_comp_mode_prob[5];
extern const uint8_t vp9_default_comp_ref_prob[5];
extern const uint8_t vp9_default_single_ref_prob[5][2];
extern const uint8_t vp9_default_tx_8x8_probs[2][1];
extern const uint8_t vp9_default_tx_16x16_probs[2][2];
extern const uint8_t vp9_default_tx_32x32_probs[2][3];
extern const uint8_t vp9_default_inter_mode_probs[7][3];
extern const uint8_t vp9_default_interp_filter_probs[4][2];
extern const uint8_t vp9_default_mv_joint_probs[3];
extern const uint8_t vp9_default_mv_sign_prob[2];
extern const uint8_t vp9_default_mv_class_probs[2][10];
extern const uint8_t vp9_default_mv_class0_bit_prob[2];
extern const uint8_t vp9_default_mv_bits_prob[2][10];
extern const uint8_t vp9_default_mv_class0_fr_probs[2][2][3];
extern const uint8_t vp9_default_mv_fr_probs[2][3];
extern const uint8_t vp9_default_mv_class0_hp_prob[2];
extern const uint8_t vp9_default_mv_hp_prob[2];
extern const uint8_t vp9_default_coef_probs[4][2][2][6][6][3];

/* Section 10.2 / 6.4 conversion tables & entropy trees */
extern const uint8_t vp9_b_width_log2[13];
extern const uint8_t vp9_b_height_log2[13];
extern const uint8_t vp9_num_4x4_w[13];
extern const uint8_t vp9_num_4x4_h[13];
extern const uint8_t vp9_mi_width_log2[13];
extern const uint8_t vp9_num_8x8_w[13];
extern const uint8_t vp9_num_8x8_h[13];
extern const uint8_t vp9_max_txsize_lookup[13];
extern const uint8_t vp9_tx_mode_to_biggest[5];
extern const uint8_t vp9_subsize_lookup[4][13];
extern const uint8_t vp9_coefband_4x4[16];
extern const uint8_t vp9_energy_class[12];
extern const uint8_t vp9_mode2txfm_map[10];
extern const uint8_t vp9_extra_bits[11][3];
extern const uint8_t vp9_cat_probs[7][14];

extern const int8_t vp9_partition_tree[6];
extern const int8_t vp9_cols_partition_tree[2];
extern const int8_t vp9_rows_partition_tree[2];
extern const int8_t vp9_intra_mode_tree[18];
extern const int8_t vp9_segment_tree[14];
extern const int8_t vp9_tx_size_32_tree[6];
extern const int8_t vp9_tx_size_16_tree[4];
extern const int8_t vp9_tx_size_8_tree[2];
extern const int8_t vp9_token_tree[20];

static inline uint8_t vp9_coefband_8x8plus(uint32_t c) {
  if (c == 0u) return 0u;
  if (c <= 2u) return 1u;
  if (c <= 5u) return 2u;
  if (c <= 9u) return 3u;
  if (c <= 20u) return 4u;
  return 5u;
}

static inline uint8_t vp9_pareto(int node, uint8_t prob) {
  int x;
  if (node < 2) return prob;
  x = ((int)prob - 1) >> 1;
  if (x < 0) x = 0;
  if (x > 127) x = 127;
  if (prob & 1u) return vp9_pareto_table[x][node - 2];
  if (x >= 127) return vp9_pareto_table[127][node - 2];
  return (uint8_t)(((unsigned)vp9_pareto_table[x][node - 2] +
                    (unsigned)vp9_pareto_table[x + 1][node - 2]) >> 1);
}

#endif /* CAPY_CODECS_VP9_PROBS_H */

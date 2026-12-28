/*
 * src/video/vp9_header.h — Pure C11 freestanding VP9 Profile 0-3 frame header,
 * superframe index, and compressed header probability-diff parser.
 * Zero malloc, zero stdio, zero src/audio/ coupling.
 */
#ifndef CAPY_CODECS_VP9_HEADER_H
#define CAPY_CODECS_VP9_HEADER_H

#include <stddef.h>
#include <stdint.h>

#define VP9_NUM_REF_FRAMES 8u
#define VP9_REFS_PER_FRAME 3u
#define VP9_MAX_SEGMENTS 8u
#define VP9_SEG_LVL_MAX 4u
#define VP9_MAX_SUPERFRAMES 8u

enum vp9_color_space {
  VP9_CS_UNKNOWN = 0,
  VP9_CS_BT_601 = 1,
  VP9_CS_BT_709 = 2,
  VP9_CS_SMPTE_170 = 3,
  VP9_CS_SMPTE_240 = 4,
  VP9_CS_BT_2020 = 5,
  VP9_CS_RESERVED = 6,
  VP9_CS_RGB = 7
};

enum vp9_interp_filter {
  VP9_FILTER_EIGHTTAP = 0,
  VP9_FILTER_EIGHTTAP_SMOOTH = 1,
  VP9_FILTER_EIGHTTAP_SHARP = 2,
  VP9_FILTER_BILINEAR = 3,
  VP9_FILTER_SWITCHABLE = 4
};

enum vp9_tx_mode {
  VP9_ONLY_4X4 = 0,
  VP9_ALLOW_8X8 = 1,
  VP9_ALLOW_16X16 = 2,
  VP9_ALLOW_32X32 = 3,
  VP9_TX_MODE_SELECT = 4
};

enum vp9_ref_mode {
  VP9_SINGLE_REFERENCE = 0,
  VP9_COMPOUND_REFERENCE = 1,
  VP9_REFERENCE_MODE_SELECT = 2
};

struct vp9_superframe_info {
  int is_superframe;
  uint32_t frame_count;
  size_t offsets[VP9_MAX_SUPERFRAMES];
  size_t sizes[VP9_MAX_SUPERFRAMES];
};

struct vp9_uncompressed_header {
  uint8_t profile;
  uint8_t bit_depth;
  uint8_t color_space;
  uint8_t full_range;
  uint8_t subsampling_x;
  uint8_t subsampling_y;

  int show_existing_frame;
  uint8_t frame_to_show_map_idx;
  int is_keyframe;
  int intra_only;
  int show_frame;
  int error_resilient_mode;
  uint8_t reset_frame_context;
  uint8_t refresh_frame_flags;
  int refresh_frame_context;
  int frame_parallel_decoding_mode;
  uint8_t frame_context_idx;

  uint8_t ref_frame_idx[VP9_REFS_PER_FRAME];
  uint8_t ref_frame_sign_bias[4]; /* 1=LAST, 2=GOLDEN, 3=ALTREF */
  int allow_high_precision_mv;
  uint8_t interp_filter;

  uint32_t width;
  uint32_t height;
  uint32_t render_width;
  uint32_t render_height;
  uint32_t mi_cols;
  uint32_t mi_rows;
  uint32_t sb64_cols;
  uint32_t sb64_rows;

  uint8_t loop_filter_level;
  uint8_t loop_filter_sharpness;
  int loop_filter_delta_enabled;
  int loop_filter_delta_update;
  int8_t loop_filter_ref_deltas[4];
  int8_t loop_filter_mode_deltas[2];

  uint8_t base_q_idx;
  int8_t delta_q_y_dc;
  int8_t delta_q_uv_dc;
  int8_t delta_q_uv_ac;
  int lossless;

  int seg_enabled;
  int seg_update_map;
  uint8_t seg_tree_probs[7];
  int seg_temporal_update;
  uint8_t seg_pred_prob[3];
  int seg_update_data;
  int seg_abs_or_delta;
  uint8_t seg_feature_enabled[VP9_MAX_SEGMENTS][VP9_SEG_LVL_MAX];
  int16_t seg_feature_data[VP9_MAX_SEGMENTS][VP9_SEG_LVL_MAX];

  uint32_t tile_cols_log2;
  uint32_t tile_rows_log2;

  size_t uncompressed_header_bytes;
  size_t compressed_header_offset;
  size_t compressed_header_size;
  size_t tile_data_offset;
  size_t tile_data_size;
};

struct vp9_mv_probs {
  uint8_t joints[3];
  uint8_t sign[2];
  uint8_t classes[2][10];
  uint8_t class0[2][1];
  uint8_t bits[2][10];
  uint8_t class0_fp[2][2][3];
  uint8_t fp[2][3];
  uint8_t class0_hp[2];
  uint8_t hp[2];
};

struct vp9_compressed_header {
  uint8_t tx_mode;
  uint8_t ref_mode;
  uint32_t tx_prob_updates;
  uint32_t coef_prob_updates;
  uint32_t mode_prob_updates;
  uint32_t mv_prob_updates;
  size_t bytes_consumed;
  /* Updated probability tables parsed from compressed header */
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
  uint8_t partition_probs[16][3];
  uint8_t coef_probs[4][2][2][6][6][3];
  struct vp9_mv_probs mv;
};

int vp9_parse_superframe_index(const uint8_t *data, size_t len,
                               struct vp9_superframe_info *out);
int vp9_parse_uncompressed_header(const uint8_t *data, size_t len,
                                  const uint32_t ref_w[VP9_NUM_REF_FRAMES],
                                  const uint32_t ref_h[VP9_NUM_REF_FRAMES],
                                  struct vp9_uncompressed_header *out);
int vp9_parse_compressed_header(const uint8_t *data, size_t len,
                                const struct vp9_uncompressed_header *uh,
                                struct vp9_compressed_header *out);

struct vp9_frame_probs;

struct vp9_header_state {
  uint32_t ref_w[VP9_NUM_REF_FRAMES];
  uint32_t ref_h[VP9_NUM_REF_FRAMES];
  uint8_t ref_frame_sign_bias[4];
  int8_t lf_ref_deltas[4];
  int8_t lf_mode_deltas[2];
  uint8_t seg_tree_probs[7];
  uint8_t seg_pred_prob[3];
  int seg_abs_or_delta;
  uint8_t seg_feature_enabled[VP9_MAX_SEGMENTS][VP9_SEG_LVL_MAX];
  int16_t seg_feature_data[VP9_MAX_SEGMENTS][VP9_SEG_LVL_MAX];
  uint8_t saved_reset_ctx;
  uint8_t raw_frame_context_idx;
  int setup_past_indep;
  uint8_t bit_depth;
  uint8_t subsampling_x;
  uint8_t subsampling_y;
};

int vp9_parse_uncompressed_header_ex(const uint8_t *data, size_t len,
                                     struct vp9_header_state *st,
                                     struct vp9_uncompressed_header *out);

int vp9_parse_compressed_header_ex(const uint8_t *data, size_t len,
                                   const struct vp9_uncompressed_header *uh,
                                   struct vp9_frame_probs *probs,
                                   uint8_t *out_tx_mode,
                                   uint8_t *out_ref_mode,
                                   int8_t *out_comp_fixed_ref,
                                   int8_t out_comp_var_ref[2]);

#endif /* CAPY_CODECS_VP9_HEADER_H */

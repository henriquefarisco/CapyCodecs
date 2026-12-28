/*
 * src/video/av1_frame.h — Pure C11 freestanding AV1 Uncompressed Frame Header
 * parser (§5.9.2) and multi-tile Tile Group framing (§5.11.1).
 * Zero malloc, zero stdio, zero .data/.bss, zero libc, zero src/audio/ coupling.
 * Kept strictly in CAPY_VIDEO_AV1_SRCS (0 bytes kernel capyos64.bin impact).
 */
#ifndef CAPY_CODECS_AV1_FRAME_H
#define CAPY_CODECS_AV1_FRAME_H

#include "av1_obu.h"
#include <stddef.h>
#include <stdint.h>

#define AV1_KEY_FRAME        0u
#define AV1_INTER_FRAME      1u
#define AV1_INTRA_ONLY_FRAME 2u
#define AV1_SWITCH_FRAME     3u

#define AV1_NUM_REF_FRAMES      8u
#define AV1_REFS_PER_FRAME      7u
#define AV1_PRIMARY_REF_NONE    7u
#define AV1_MAX_SEGMENTS        8u
#define AV1_SEG_LVL_MAX         8u
#define AV1_MAX_TILE_COLS       64u
#define AV1_MAX_TILE_ROWS       64u
#define AV1_MAX_TILES           256u

#define AV1_TX_ONLY_4X4 0u
#define AV1_TX_LARGEST  1u
#define AV1_TX_SELECT   2u

#define AV1_RESTORE_NONE       0u
#define AV1_RESTORE_WIENER     1u
#define AV1_RESTORE_SGRPROJ    2u
#define AV1_RESTORE_SWITCHABLE 3u

struct av1_tile_slice {
  size_t offset;
  size_t size;
  uint16_t row;
  uint16_t col;
};

struct av1_frame_state {
  uint8_t ref_valid[AV1_NUM_REF_FRAMES];
  uint32_t ref_frame_id[AV1_NUM_REF_FRAMES];
  uint32_t ref_order_hint[AV1_NUM_REF_FRAMES];
  uint32_t ref_width[AV1_NUM_REF_FRAMES];
  uint32_t ref_height[AV1_NUM_REF_FRAMES];
  uint32_t ref_upscaled_width[AV1_NUM_REF_FRAMES];
  uint32_t ref_mi_cols[AV1_NUM_REF_FRAMES];
  uint32_t ref_mi_rows[AV1_NUM_REF_FRAMES];
  uint8_t ref_frame_type[AV1_NUM_REF_FRAMES];
  int8_t ref_lf_deltas[AV1_NUM_REF_FRAMES][AV1_NUM_REF_FRAMES];
  int8_t ref_mode_deltas[AV1_NUM_REF_FRAMES][2];
  uint8_t ref_seg_mask[AV1_NUM_REF_FRAMES][AV1_MAX_SEGMENTS];
  int16_t ref_seg_data[AV1_NUM_REF_FRAMES][AV1_MAX_SEGMENTS][AV1_SEG_LVL_MAX];
  uint32_t prev_frame_id;
  uint8_t seen_frame_header;
};

struct av1_frame_header {
  uint8_t valid;
  uint8_t show_existing_frame;
  uint8_t frame_to_show_map_idx;
  uint8_t frame_type;
  uint8_t show_frame;
  uint8_t showable_frame;
  uint8_t error_resilient_mode;
  uint8_t disable_cdf_update;
  uint8_t allow_screen_content_tools;
  uint8_t force_integer_mv;
  uint8_t frame_size_override_flag;
  uint8_t primary_ref_frame;
  uint8_t refresh_frame_flags;
  uint32_t order_hint;
  uint32_t frame_width;
  uint32_t frame_height;
  uint32_t upscaled_width;
  uint32_t render_width;
  uint32_t render_height;
  uint32_t mi_cols;
  uint32_t mi_rows;
  uint8_t use_superres;
  uint8_t superres_denom;
  uint8_t ref_frame_idx[AV1_REFS_PER_FRAME];
  uint8_t allow_high_precision_mv;
  uint8_t interpolation_filter;
  uint8_t is_motion_mode_switchable;
  uint8_t use_ref_frame_mvs;
  uint8_t disable_frame_end_update_cdf;
  /* Tile grid (§5.9.15) */
  uint8_t uniform_tile_spacing;
  uint8_t tile_cols_log2;
  uint8_t tile_rows_log2;
  uint16_t tile_cols;
  uint16_t tile_rows;
  uint16_t context_update_tile_id;
  uint8_t tile_size_bytes;
  uint32_t mi_col_starts[AV1_MAX_TILE_COLS + 1u];
  uint32_t mi_row_starts[AV1_MAX_TILE_ROWS + 1u];
  /* Quantization (§5.9.12) */
  uint8_t base_q_idx;
  int8_t delta_q_y_dc;
  int8_t delta_q_u_dc;
  int8_t delta_q_u_ac;
  int8_t delta_q_v_dc;
  int8_t delta_q_v_ac;
  uint8_t using_qmatrix;
  uint8_t qm_y;
  uint8_t qm_u;
  uint8_t qm_v;
  uint8_t coded_lossless;
  uint8_t all_lossless;
  /* Segmentation (§5.9.14) */
  uint8_t seg_enabled;
  uint8_t seg_update_map;
  uint8_t seg_temporal_update;
  uint8_t seg_update_data;
  uint8_t seg_last_active_id;
  uint8_t seg_feature_mask[AV1_MAX_SEGMENTS];
  int16_t seg_feature_data[AV1_MAX_SEGMENTS][AV1_SEG_LVL_MAX];
  /* Delta Q / LF (§5.9.17 / §5.9.18) */
  uint8_t delta_q_present;
  uint8_t delta_q_res;
  uint8_t delta_lf_present;
  uint8_t delta_lf_res;
  uint8_t delta_lf_multi;
  /* Loop filter (§5.9.11) */
  uint8_t lf_level[4];
  uint8_t lf_sharpness;
  uint8_t lf_delta_enabled;
  int8_t lf_ref_deltas[AV1_NUM_REF_FRAMES];
  int8_t lf_mode_deltas[2];
  /* CDEF (§5.9.19) */
  uint8_t cdef_damping;
  uint8_t cdef_bits;
  uint8_t cdef_y_pri[8];
  uint8_t cdef_y_sec[8];
  uint8_t cdef_uv_pri[8];
  uint8_t cdef_uv_sec[8];
  /* Loop restoration (§5.9.20) */
  uint8_t lr_type[3];
  uint32_t lr_unit_size[3];
  /* Tx / Reference mode (§5.9.21 / §5.9.22) */
  uint8_t tx_mode;
  uint8_t reference_select;
  uint8_t skip_mode_present;
  uint8_t allow_warped_motion;
  uint8_t reduced_tx_set;
  /* Byte offset where tile group payload begins inside OBU_FRAME. */
  size_t header_bytes;
};

/* Resets caller-owned frame reference state (§5.9.2). */
void av1_frame_state_init(struct av1_frame_state *st);

/* Parses an AV1 OBU_FRAME_HEADER or the header prefix of OBU_FRAME (§5.9.2).
 * Updates `st` reference slots when frame header is complete. */
int av1_parse_frame_header(const uint8_t *payload, size_t len,
                           const struct av1_seq_header *seq,
                           struct av1_frame_state *st,
                           struct av1_frame_header *out);

/* Splits an OBU_TILE_GROUP payload (or the trailing tile slice of OBU_FRAME
 * starting at payload + fh->header_bytes) into per-tile byte ranges. */
int av1_parse_tile_group_tiles(const uint8_t *tg_payload, size_t tg_len,
                               const struct av1_frame_header *fh,
                               struct av1_tile_slice *out_tiles,
                               uint32_t max_tiles, uint32_t *out_tile_count);

#endif /* CAPY_CODECS_AV1_FRAME_H */

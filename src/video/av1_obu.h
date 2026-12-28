/*
 * src/video/av1_obu.h — Pure C11 freestanding AV1 Phase 1 OBU parser
 * (LEB128 framing, OBU header, Sequence Header, Tile Group header).
 * Zero malloc, zero stdio, zero .data/.bss, zero src/audio/ coupling.
 * Kept strictly in CAPY_VIDEO_AV1_SRCS (0 bytes kernel capyos64.bin impact).
 * Playback/canPlayType remain honestly 0 until Phase 2 pixel decode.
 */
#ifndef CAPY_CODECS_AV1_OBU_H
#define CAPY_CODECS_AV1_OBU_H

#include <stddef.h>
#include <stdint.h>

#define AV1_OBU_SEQUENCE_HEADER        1u
#define AV1_OBU_TEMPORAL_DELIMITER     2u
#define AV1_OBU_FRAME_HEADER           3u
#define AV1_OBU_TILE_GROUP             4u
#define AV1_OBU_METADATA               5u
#define AV1_OBU_FRAME                  6u
#define AV1_OBU_REDUNDANT_FRAME_HEADER 7u
#define AV1_OBU_TILE_LIST              8u
#define AV1_OBU_PADDING                15u

#define AV1_CSP_UNKNOWN   0u
#define AV1_CSP_VERTICAL  1u
#define AV1_CSP_COLOCATED 2u
#define AV1_CSP_RESERVED  3u

struct av1_obu_header {
  uint8_t type;
  uint8_t extension_flag;
  uint8_t has_size_field;
  uint8_t temporal_id;
  uint8_t spatial_id;
  size_t header_bytes;
  size_t payload_off;
  size_t payload_len;
  size_t total_len;
};

struct av1_seq_header {
  uint8_t valid;
  uint8_t seq_profile;
  uint8_t still_picture;
  uint8_t reduced_still_picture_header;
  uint8_t operating_points_cnt;
  uint8_t seq_level_idx_0;
  uint8_t seq_tier_0;
  uint8_t frame_width_bits;
  uint8_t frame_height_bits;
  uint32_t max_frame_width;
  uint32_t max_frame_height;
  uint8_t frame_id_numbers_present;
  uint8_t use_128x128_superblock;
  uint8_t enable_filter_intra;
  uint8_t enable_intra_edge_filter;
  uint8_t enable_superres;
  uint8_t enable_cdef;
  uint8_t enable_restoration;
  uint8_t bit_depth;
  uint8_t mono_chrome;
  uint8_t color_description_present;
  uint8_t color_primaries;
  uint8_t transfer_characteristics;
  uint8_t matrix_coefficients;
  uint8_t color_range;
  uint8_t subsampling_x;
  uint8_t subsampling_y;
  uint8_t chroma_sample_position;
  uint8_t separate_uv_delta_q;
  uint8_t film_grain_params_present;
  /* Extra sequence fields needed by AV1 §5.9.2 frame header parser. */
  uint8_t timing_info_present;
  uint8_t equal_picture_interval;
  uint8_t decoder_model_info_present;
  uint8_t buffer_delay_length;
  uint8_t buffer_removal_time_length;
  uint8_t frame_presentation_time_length;
  uint8_t initial_display_delay_present;
  uint8_t op0_decoder_model_present;
  uint16_t op0_idc;
  uint8_t delta_frame_id_length;
  uint8_t additional_frame_id_length;
  uint8_t enable_interintra_compound;
  uint8_t enable_masked_compound;
  uint8_t enable_warped_motion;
  uint8_t enable_dual_filter;
  uint8_t enable_order_hint;
  uint8_t enable_jnt_comp;
  uint8_t enable_ref_frame_mvs;
  uint8_t seq_force_screen_content_tools;
  uint8_t seq_force_integer_mv;
  uint8_t order_hint_bits;
};

/* Reads an AV1 unsigned LEB128 integer (§4.10.5). Rejects >8 bytes or >UINT32_MAX. */
int av1_read_leb128(const uint8_t *data, size_t len, size_t *pos,
                    uint64_t *out_val);

/* Parses a single OBU header (and optional size field) starting at data + off. */
int av1_parse_obu_header(const uint8_t *data, size_t len, size_t off,
                         struct av1_obu_header *out);

/* Parses an OBU_SEQUENCE_HEADER payload (§5.5.1). */
int av1_parse_sequence_header(const uint8_t *payload, size_t len,
                              struct av1_seq_header *out);

/* Parses basic framing of an OBU_TILE_GROUP payload (§5.11.1). */
int av1_parse_tile_group_header(const uint8_t *payload, size_t len,
                                uint32_t *out_tile_bytes_present);

/* Walks a size-delimited AV1 OBU stream (e.g. av1C configOBUs or IVF/MP4 packet). */
int av1_parse_obu_stream(const uint8_t *data, size_t len,
                         struct av1_seq_header *out_seq,
                         uint32_t *out_obu_count,
                         uint32_t *out_frame_count,
                         uint32_t *out_tile_group_count);

#endif /* CAPY_CODECS_AV1_OBU_H */

/*
 * src/video/av1_obu.c — Pure C11 freestanding AV1 Phase 1 OBU parser.
 * Zero malloc, zero stdio, zero .data/.bss, zero libc, zero src/audio/ coupling.
 */
#include "av1_obu.h"
#include "capy_video.h"

struct av1_bit_reader {
  const uint8_t *data;
  size_t len;
  size_t bit_pos;
  int err;
};

static void av1_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static uint32_t av1_f(struct av1_bit_reader *b, uint32_t n) {
  uint32_t v = 0u, i;
  if (n == 0u) return 0u;
  if (n > 32u) { b->err = 1; return 0u; }
  for (i = 0u; i < n; ++i) {
    size_t byte_idx = b->bit_pos >> 3;
    uint32_t bit_off = (uint32_t)(7u - (b->bit_pos & 7u));
    if (byte_idx >= b->len) { b->err = 1; return 0u; }
    v = (v << 1) | (uint32_t)((b->data[byte_idx] >> bit_off) & 1u);
    b->bit_pos++;
  }
  return v;
}

static uint32_t av1_uvlc(struct av1_bit_reader *b) {
  uint32_t leading_zeros = 0u;
  while (leading_zeros < 32u) {
    uint32_t done = av1_f(b, 1u);
    if (b->err) return 0u;
    if (done) break;
    leading_zeros++;
  }
  if (leading_zeros >= 32u) return 0xFFFFFFFFu;
  return av1_f(b, leading_zeros) + ((1u << leading_zeros) - 1u);
}

static int av1_skip_timing_info(struct av1_bit_reader *b,
                                uint8_t *out_equal_pic_int) {
  uint32_t equal_pic_int;
  (void)av1_f(b, 32u); /* num_units_in_display_tick */
  (void)av1_f(b, 32u); /* time_scale */
  equal_pic_int = av1_f(b, 1u);
  if (equal_pic_int) (void)av1_uvlc(b); /* num_ticks_per_picture_minus_1 */
  if (out_equal_pic_int) *out_equal_pic_int = (uint8_t)equal_pic_int;
  return b->err ? -1 : 0;
}

static int av1_skip_decoder_model_info(struct av1_bit_reader *b,
                                       struct av1_seq_header *out) {
  out->buffer_delay_length = (uint8_t)(av1_f(b, 5u) + 1u);
  (void)av1_f(b, 32u); /* num_units_in_decoding_tick */
  out->buffer_removal_time_length = (uint8_t)(av1_f(b, 5u) + 1u);
  out->frame_presentation_time_length = (uint8_t)(av1_f(b, 5u) + 1u);
  return b->err ? -1 : 0;
}

static int av1_parse_color_config(struct av1_bit_reader *b,
                                  struct av1_seq_header *out) {
  uint32_t high_bd = av1_f(b, 1u);
  if (out->seq_profile == 2u && high_bd) {
    uint32_t twelve = av1_f(b, 1u);
    out->bit_depth = twelve ? 12u : 10u;
  } else {
    out->bit_depth = high_bd ? 10u : 8u;
  }
  if (out->seq_profile == 1u) {
    out->mono_chrome = 0u;
  } else {
    out->mono_chrome = (uint8_t)av1_f(b, 1u);
  }
  out->color_description_present = (uint8_t)av1_f(b, 1u);
  if (out->color_description_present) {
    out->color_primaries = (uint8_t)av1_f(b, 8u);
    out->transfer_characteristics = (uint8_t)av1_f(b, 8u);
    out->matrix_coefficients = (uint8_t)av1_f(b, 8u);
  } else {
    out->color_primaries = 2u;          /* CP_UNSPECIFIED */
    out->transfer_characteristics = 2u; /* TC_UNSPECIFIED */
    out->matrix_coefficients = 2u;      /* MC_UNSPECIFIED */
  }
  if (out->mono_chrome) {
    out->color_range = (uint8_t)av1_f(b, 1u);
    out->subsampling_x = 1u;
    out->subsampling_y = 1u;
    out->chroma_sample_position = AV1_CSP_UNKNOWN;
    out->separate_uv_delta_q = 0u;
    return b->err ? -1 : 0;
  }
  if (out->color_primaries == 1u && out->transfer_characteristics == 13u &&
      out->matrix_coefficients == 0u) {
    out->color_range = 1u;
    out->subsampling_x = 0u;
    out->subsampling_y = 0u;
  } else {
    out->color_range = (uint8_t)av1_f(b, 1u);
    if (out->seq_profile == 0u) {
      out->subsampling_x = 1u;
      out->subsampling_y = 1u;
    } else if (out->seq_profile == 1u) {
      out->subsampling_x = 0u;
      out->subsampling_y = 0u;
    } else {
      if (out->bit_depth == 12u) {
        out->subsampling_x = (uint8_t)av1_f(b, 1u);
        out->subsampling_y = out->subsampling_x ? (uint8_t)av1_f(b, 1u) : 0u;
      } else {
        out->subsampling_x = 1u;
        out->subsampling_y = 0u;
      }
    }
    if (out->subsampling_x && out->subsampling_y) {
      out->chroma_sample_position = (uint8_t)av1_f(b, 2u);
    }
  }
  out->separate_uv_delta_q = (uint8_t)av1_f(b, 1u);
  return b->err ? -1 : 0;
}

int av1_read_leb128(const uint8_t *data, size_t len, size_t *pos,
                    uint64_t *out_val) {
  uint64_t val = 0u;
  uint32_t i;
  if (!data || !pos || !out_val) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  for (i = 0u; i < 8u; ++i) {
    uint8_t byte;
    if (*pos >= len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    byte = data[(*pos)++];
    val |= ((uint64_t)(byte & 0x7Fu)) << (i * 7u);
    if ((byte & 0x80u) == 0u) {
      if (val > 0xFFFFFFFFULL) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      *out_val = val;
      return CAPY_VIDEO_OK;
    }
  }
  return CAPY_VIDEO_ERR_CORRUPT_DATA;
}

int av1_parse_obu_header(const uint8_t *data, size_t len, size_t off,
                         struct av1_obu_header *out) {
  uint8_t hdr, reserved;
  size_t pos;
  uint64_t sz = 0u;
  if (!data || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  av1_zero(out, sizeof(*out));
  if (off >= len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  pos = off;
  hdr = data[pos++];
  if ((hdr & 0x80u) != 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA; /* forbidden */
  reserved = (uint8_t)(hdr & 0x01u);
  if (reserved != 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->type = (uint8_t)((hdr >> 3) & 0x0Fu);
  out->extension_flag = (uint8_t)((hdr >> 2) & 0x01u);
  out->has_size_field = (uint8_t)((hdr >> 1) & 0x01u);
  if (out->extension_flag) {
    uint8_t ext;
    if (pos >= len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    ext = data[pos++];
    if ((ext & 0x07u) != 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    out->temporal_id = (uint8_t)((ext >> 5) & 0x07u);
    out->spatial_id = (uint8_t)((ext >> 3) & 0x03u);
  }
  if (out->has_size_field) {
    int rc = av1_read_leb128(data, len, &pos, &sz);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (sz > (uint64_t)(len - pos)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    out->payload_len = (size_t)sz;
  } else {
    out->payload_len = len - pos;
  }
  out->header_bytes = pos - off;
  out->payload_off = pos;
  out->total_len = out->header_bytes + out->payload_len;
  return CAPY_VIDEO_OK;
}

int av1_parse_sequence_header(const uint8_t *payload, size_t len,
                              struct av1_seq_header *out) {
  struct av1_bit_reader b;
  uint32_t timing_present = 0u, dec_model_present = 0u, eq_pic_int = 0u;
  uint32_t seq_choose_sct, seq_force_sct, seq_force_int_mv = 2u;
  uint32_t enable_order_hint, i;

  if (!payload || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  av1_zero(out, sizeof(*out));
  if (len < 2u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  b.data = payload;
  b.len = len;
  b.bit_pos = 0u;
  b.err = 0;

  out->seq_profile = (uint8_t)av1_f(&b, 3u);
  if (out->seq_profile > 2u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  out->still_picture = (uint8_t)av1_f(&b, 1u);
  out->reduced_still_picture_header = (uint8_t)av1_f(&b, 1u);
  if (out->reduced_still_picture_header) {
    out->operating_points_cnt = 1u;
    out->seq_level_idx_0 = (uint8_t)av1_f(&b, 5u);
    out->seq_tier_0 = 0u;
    out->seq_force_screen_content_tools = 2u;
    out->seq_force_integer_mv = 2u;
  } else {
    uint32_t op_cnt, disp_delay_present;
    timing_present = av1_f(&b, 1u);
    out->timing_info_present = (uint8_t)timing_present;
    if (timing_present) {
      uint8_t eq8 = 0u;
      if (av1_skip_timing_info(&b, &eq8) != 0) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      eq_pic_int = eq8;
      out->equal_picture_interval = eq8;
      dec_model_present = av1_f(&b, 1u);
      out->decoder_model_info_present = (uint8_t)dec_model_present;
      if (dec_model_present) {
        if (av1_skip_decoder_model_info(&b, out) != 0) {
          return CAPY_VIDEO_ERR_TRUNCATED_DATA;
        }
      }
    }
    disp_delay_present = av1_f(&b, 1u);
    out->initial_display_delay_present = (uint8_t)disp_delay_present;
    op_cnt = av1_f(&b, 5u) + 1u;
    out->operating_points_cnt = (uint8_t)op_cnt;
    for (i = 0u; i < op_cnt; ++i) {
      uint32_t idc, lvl, tier = 0u;
      idc = av1_f(&b, 12u);
      lvl = av1_f(&b, 5u);
      if (lvl > 7u) tier = av1_f(&b, 1u);
      if (i == 0u) {
        out->op0_idc = (uint16_t)idc;
        out->seq_level_idx_0 = (uint8_t)lvl;
        out->seq_tier_0 = (uint8_t)tier;
      }
      if (dec_model_present) {
        uint32_t dmp = av1_f(&b, 1u);
        if (i == 0u) out->op0_decoder_model_present = (uint8_t)dmp;
        if (dmp) {
          (void)av1_f(&b, out->buffer_delay_length);
          (void)av1_f(&b, out->buffer_delay_length);
          (void)av1_f(&b, 1u);
        }
      }
      if (disp_delay_present) {
        if (av1_f(&b, 1u)) (void)av1_f(&b, 4u);
      }
    }
  }
  out->frame_width_bits = (uint8_t)(av1_f(&b, 4u) + 1u);
  out->frame_height_bits = (uint8_t)(av1_f(&b, 4u) + 1u);
  out->max_frame_width = av1_f(&b, out->frame_width_bits) + 1u;
  out->max_frame_height = av1_f(&b, out->frame_height_bits) + 1u;
  if (!out->reduced_still_picture_header) {
    out->frame_id_numbers_present = (uint8_t)av1_f(&b, 1u);
    if (out->frame_id_numbers_present) {
      out->delta_frame_id_length = (uint8_t)(av1_f(&b, 4u) + 2u);
      out->additional_frame_id_length = (uint8_t)(av1_f(&b, 3u) + 1u);
    }
  }
  out->use_128x128_superblock = (uint8_t)av1_f(&b, 1u);
  out->enable_filter_intra = (uint8_t)av1_f(&b, 1u);
  out->enable_intra_edge_filter = (uint8_t)av1_f(&b, 1u);
  if (out->reduced_still_picture_header) {
    enable_order_hint = 0u;
    (void)eq_pic_int;
  } else {
    out->enable_interintra_compound = (uint8_t)av1_f(&b, 1u);
    out->enable_masked_compound = (uint8_t)av1_f(&b, 1u);
    out->enable_warped_motion = (uint8_t)av1_f(&b, 1u);
    out->enable_dual_filter = (uint8_t)av1_f(&b, 1u);
    enable_order_hint = av1_f(&b, 1u);
    out->enable_order_hint = (uint8_t)enable_order_hint;
    if (enable_order_hint) {
      out->enable_jnt_comp = (uint8_t)av1_f(&b, 1u);
      out->enable_ref_frame_mvs = (uint8_t)av1_f(&b, 1u);
    }
    seq_choose_sct = av1_f(&b, 1u);
    seq_force_sct = seq_choose_sct ? 2u : av1_f(&b, 1u);
    out->seq_force_screen_content_tools = (uint8_t)seq_force_sct;
    if (seq_force_sct > 0u) {
      if (!av1_f(&b, 1u)) seq_force_int_mv = av1_f(&b, 1u);
    }
    out->seq_force_integer_mv = (uint8_t)seq_force_int_mv;
    if (enable_order_hint) {
      out->order_hint_bits = (uint8_t)(av1_f(&b, 3u) + 1u);
    }
  }
  out->enable_superres = (uint8_t)av1_f(&b, 1u);
  out->enable_cdef = (uint8_t)av1_f(&b, 1u);
  out->enable_restoration = (uint8_t)av1_f(&b, 1u);
  if (av1_parse_color_config(&b, out) != 0) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  out->film_grain_params_present = (uint8_t)av1_f(&b, 1u);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  out->valid = 1u;
  return CAPY_VIDEO_OK;
}

int av1_parse_tile_group_header(const uint8_t *payload, size_t len,
                                uint32_t *out_tile_bytes_present) {
  if (!payload || len == 0u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  if (out_tile_bytes_present) *out_tile_bytes_present = 1u;
  return CAPY_VIDEO_OK;
}

int av1_parse_obu_stream(const uint8_t *data, size_t len,
                         struct av1_seq_header *out_seq,
                         uint32_t *out_obu_count,
                         uint32_t *out_frame_count,
                         uint32_t *out_tile_group_count) {
  size_t off = 0u;
  uint32_t obus = 0u, frames = 0u, tgs = 0u;
  if (!data) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (out_seq) av1_zero(out_seq, sizeof(*out_seq));
  while (off < len) {
    struct av1_obu_header h;
    int rc = av1_parse_obu_header(data, len, off, &h);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (h.total_len == 0u || h.total_len > len - off) {
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    obus++;
    if (h.type == AV1_OBU_SEQUENCE_HEADER) {
      struct av1_seq_header sh;
      rc = av1_parse_sequence_header(data + h.payload_off, h.payload_len, &sh);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (out_seq) *out_seq = sh;
    } else if (h.type == AV1_OBU_FRAME || h.type == AV1_OBU_FRAME_HEADER) {
      frames++;
      if (h.type == AV1_OBU_FRAME) tgs++;
    } else if (h.type == AV1_OBU_TILE_GROUP) {
      if (av1_parse_tile_group_header(data + h.payload_off, h.payload_len, 0) !=
          CAPY_VIDEO_OK) {
        return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      }
      tgs++;
    }
    off += h.total_len;
  }
  if (out_obu_count) *out_obu_count = obus;
  if (out_frame_count) *out_frame_count = frames;
  if (out_tile_group_count) *out_tile_group_count = tgs;
  return CAPY_VIDEO_OK;
}

/*
 * src/video/av1_frame.c — Pure C11 freestanding AV1 Uncompressed Frame Header
 * parser (§5.9.2) and multi-tile Tile Group framing (§5.11.1).
 * Zero malloc, zero stdio, zero .data/.bss, zero libc, zero src/audio/ coupling.
 */
#include "av1_frame.h"
#include "capy_video.h"

struct af_br {
  const uint8_t *d;
  size_t len;
  size_t pos;
  int err;
};

static void af_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

static uint32_t af_f(struct af_br *b, uint32_t n) {
  uint32_t v = 0u, i;
  if (n == 0u) return 0u;
  if (n > 32u) { b->err = 1; return 0u; }
  for (i = 0u; i < n; ++i) {
    size_t bi = b->pos >> 3;
    if (bi >= b->len) { b->err = 1; return 0u; }
    v = (v << 1) | (uint32_t)((b->d[bi] >> (7u - (b->pos & 7u))) & 1u);
    b->pos++;
  }
  return v;
}

static int32_t af_su(struct af_br *b, uint32_t n) {
  uint32_t v = af_f(b, n);
  uint32_t sign = 1u << (n - 1u);
  if (v & sign) return (int32_t)(v - (sign << 1));
  return (int32_t)v;
}

static uint32_t af_ns(struct af_br *b, uint32_t n) {
  uint32_t w = 0u, t = n, m, v;
  if (n <= 1u) return 0u;
  while (t > 0u) { w++; t >>= 1; }
  m = (1u << w) - n;
  v = af_f(b, w - 1u);
  if (v < m) return v;
  return (v << 1) - m + af_f(b, 1u);
}

static uint32_t af_tile_log2(uint32_t blk_sz, uint32_t target) {
  uint32_t k = 0u;
  while ((blk_sz << k) < target) k++;
  return k;
}

static int af_is_intra(uint8_t ft) {
  return (ft == AV1_KEY_FRAME || ft == AV1_INTRA_ONLY_FRAME);
}

static void af_byte_align(struct af_br *b) {
  while ((b->pos & 7u) != 0u) (void)af_f(b, 1u);
}

static void af_default_deltas(int8_t lf_ref[8], int8_t lf_mode[2]) {
  lf_ref[0] = 1; lf_ref[1] = 0; lf_ref[2] = 0; lf_ref[3] = 0;
  lf_ref[4] = -1; lf_ref[5] = 0; lf_ref[6] = -1; lf_ref[7] = -1;
  lf_mode[0] = 0; lf_mode[1] = 0;
}

static void af_compute_mi(struct av1_frame_header *fh) {
  fh->mi_cols = 2u * ((fh->frame_width + 7u) >> 3);
  fh->mi_rows = 2u * ((fh->frame_height + 7u) >> 3);
}

static void af_superres_params(struct af_br *b,
                               const struct av1_seq_header *seq,
                               struct av1_frame_header *fh) {
  fh->use_superres = seq->enable_superres ? (uint8_t)af_f(b, 1u) : 0u;
  if (fh->use_superres) {
    fh->superres_denom = (uint8_t)(af_f(b, 3u) + 9u);
  } else {
    fh->superres_denom = 8u;
  }
  fh->upscaled_width = fh->frame_width;
  fh->frame_width = (fh->upscaled_width * 8u + (fh->superres_denom / 2u)) /
                    fh->superres_denom;
}

static void af_render_size(struct af_br *b, struct av1_frame_header *fh) {
  if (af_f(b, 1u)) {
    fh->render_width = af_f(b, 16u) + 1u;
    fh->render_height = af_f(b, 16u) + 1u;
  } else {
    fh->render_width = fh->upscaled_width;
    fh->render_height = fh->frame_height;
  }
}

static void af_frame_size(struct af_br *b, const struct av1_seq_header *seq,
                          struct av1_frame_header *fh) {
  if (fh->frame_size_override_flag) {
    fh->frame_width = af_f(b, seq->frame_width_bits) + 1u;
    fh->frame_height = af_f(b, seq->frame_height_bits) + 1u;
  } else {
    fh->frame_width = seq->max_frame_width;
    fh->frame_height = seq->max_frame_height;
  }
  af_superres_params(b, seq, fh);
  af_compute_mi(fh);
}

static void af_tile_info(struct af_br *b, const struct av1_seq_header *seq,
                         struct av1_frame_header *fh) {
  uint32_t sb_cols = seq->use_128x128_superblock
                         ? ((fh->mi_cols + 31u) >> 5)
                         : ((fh->mi_cols + 15u) >> 4);
  uint32_t sb_rows = seq->use_128x128_superblock
                         ? ((fh->mi_rows + 31u) >> 5)
                         : ((fh->mi_rows + 15u) >> 4);
  uint32_t sb_shift = seq->use_128x128_superblock ? 5u : 4u;
  uint32_t sb_size = sb_shift + 2u;
  uint32_t max_tc_sb = 4096u >> sb_size;
  uint32_t max_ta_sb = (4096u * 2304u) >> (2u * sb_size);
  uint32_t min_log2_tc = af_tile_log2(max_tc_sb, sb_cols);
  uint32_t max_log2_tc = af_tile_log2(1u, sb_cols < AV1_MAX_TILE_COLS ? sb_cols : AV1_MAX_TILE_COLS);
  uint32_t max_log2_tiles = af_tile_log2(max_ta_sb, sb_cols * sb_rows);
  uint32_t min_log2_tiles = (max_log2_tiles > min_log2_tc) ? max_log2_tiles : min_log2_tc;
  uint32_t min_log2_tr = (min_log2_tiles > max_log2_tc) ? (min_log2_tiles - max_log2_tc) : 0u;
  uint32_t max_log2_tr = af_tile_log2(1u, sb_rows < AV1_MAX_TILE_ROWS ? sb_rows : AV1_MAX_TILE_ROWS);
  uint32_t t_cols = 0u, t_rows = 0u, i;

  fh->uniform_tile_spacing = (uint8_t)af_f(b, 1u);
  if (fh->uniform_tile_spacing) {
    uint32_t tile_w_sb, tile_h_sb, start;
    fh->tile_cols_log2 = (uint8_t)min_log2_tc;
    while (fh->tile_cols_log2 < max_log2_tc && af_f(b, 1u)) {
      fh->tile_cols_log2++;
    }
    tile_w_sb = (sb_cols + (1u << fh->tile_cols_log2) - 1u) >> fh->tile_cols_log2;
    for (start = 0u; start < sb_cols && t_cols < AV1_MAX_TILE_COLS; start += tile_w_sb) {
      fh->mi_col_starts[t_cols++] = start << sb_shift;
    }
    fh->mi_col_starts[t_cols] = fh->mi_cols;

    if (min_log2_tiles > fh->tile_cols_log2) {
      min_log2_tr = min_log2_tiles - fh->tile_cols_log2;
    } else {
      min_log2_tr = 0u;
    }
    fh->tile_rows_log2 = (uint8_t)min_log2_tr;
    while (fh->tile_rows_log2 < max_log2_tr && af_f(b, 1u)) {
      fh->tile_rows_log2++;
    }
    tile_h_sb = (sb_rows + (1u << fh->tile_rows_log2) - 1u) >> fh->tile_rows_log2;
    for (start = 0u; start < sb_rows && t_rows < AV1_MAX_TILE_ROWS; start += tile_h_sb) {
      fh->mi_row_starts[t_rows++] = start << sb_shift;
    }
    fh->mi_row_starts[t_rows] = fh->mi_rows;
  } else {
    uint32_t widest_sb = 0u, start = 0u, max_h_sb;
    uint32_t max_w_sb = (sb_cols < max_tc_sb) ? sb_cols : max_tc_sb;
    while (start < sb_cols && t_cols < AV1_MAX_TILE_COLS) {
      uint32_t mw = (sb_cols - start < max_w_sb) ? (sb_cols - start) : max_w_sb;
      uint32_t sz = af_ns(b, mw) + 1u;
      fh->mi_col_starts[t_cols++] = start << sb_shift;
      if (sz > widest_sb) widest_sb = sz;
      start += sz;
    }
    fh->mi_col_starts[t_cols] = fh->mi_cols;
    fh->tile_cols_log2 = (uint8_t)af_tile_log2(1u, t_cols);
    max_h_sb = (max_ta_sb > 0u && widest_sb > 0u) ? (max_ta_sb / widest_sb) : sb_rows;
    if (max_h_sb < 1u) max_h_sb = 1u;
    start = 0u;
    while (start < sb_rows && t_rows < AV1_MAX_TILE_ROWS) {
      uint32_t mh = (sb_rows - start < max_h_sb) ? (sb_rows - start) : max_h_sb;
      uint32_t sz = af_ns(b, mh) + 1u;
      fh->mi_row_starts[t_rows++] = start << sb_shift;
      start += sz;
    }
    fh->mi_row_starts[t_rows] = fh->mi_rows;
    fh->tile_rows_log2 = (uint8_t)af_tile_log2(1u, t_rows);
  }
  fh->tile_cols = (uint16_t)t_cols;
  fh->tile_rows = (uint16_t)t_rows;
  if (fh->tile_cols_log2 > 0u || fh->tile_rows_log2 > 0u) {
    fh->context_update_tile_id =
        (uint16_t)af_f(b, (uint32_t)(fh->tile_cols_log2 + fh->tile_rows_log2));
    fh->tile_size_bytes = (uint8_t)(af_f(b, 2u) + 1u);
  } else {
    fh->context_update_tile_id = 0u;
    fh->tile_size_bytes = 0u;
  }
  (void)i;
}

static int8_t af_read_delta_q(struct af_br *b) {
  return af_f(b, 1u) ? (int8_t)af_su(b, 7u) : 0;
}

static void af_quant_params(struct af_br *b, const struct av1_seq_header *seq,
                            struct av1_frame_header *fh) {
  fh->base_q_idx = (uint8_t)af_f(b, 8u);
  fh->delta_q_y_dc = af_read_delta_q(b);
  if (seq->mono_chrome) {
    fh->delta_q_u_dc = fh->delta_q_u_ac = fh->delta_q_v_dc = fh->delta_q_v_ac = 0;
  } else {
    uint32_t diff_uv = seq->separate_uv_delta_q ? af_f(b, 1u) : 0u;
    fh->delta_q_u_dc = af_read_delta_q(b);
    fh->delta_q_u_ac = af_read_delta_q(b);
    if (diff_uv) {
      fh->delta_q_v_dc = af_read_delta_q(b);
      fh->delta_q_v_ac = af_read_delta_q(b);
    } else {
      fh->delta_q_v_dc = fh->delta_q_u_dc;
      fh->delta_q_v_ac = fh->delta_q_u_ac;
    }
  }
  fh->using_qmatrix = (uint8_t)af_f(b, 1u);
  if (fh->using_qmatrix) {
    fh->qm_y = (uint8_t)af_f(b, 4u);
    fh->qm_u = (uint8_t)af_f(b, 4u);
    fh->qm_v = seq->separate_uv_delta_q ? (uint8_t)af_f(b, 4u) : fh->qm_u;
  }
}

static void af_seg_params(struct af_br *b, const struct av1_frame_state *st,
                          struct av1_frame_header *fh) {
  static const uint8_t seg_bits[8] = {8u, 6u, 6u, 6u, 6u, 3u, 0u, 0u};
  static const uint8_t seg_signed[8] = {1u, 1u, 1u, 1u, 1u, 0u, 0u, 0u};
  static const uint8_t seg_max[8] = {255u, 63u, 63u, 63u, 63u, 7u, 0u, 0u};
  uint32_t i, j;

  fh->seg_enabled = (uint8_t)af_f(b, 1u);
  if (!fh->seg_enabled) {
    af_zero(fh->seg_feature_mask, sizeof(fh->seg_feature_mask));
    af_zero(fh->seg_feature_data, sizeof(fh->seg_feature_data));
    fh->seg_last_active_id = 0u;
    return;
  }
  if (fh->primary_ref_frame == AV1_PRIMARY_REF_NONE) {
    fh->seg_update_map = 1u;
    fh->seg_temporal_update = 0u;
    fh->seg_update_data = 1u;
  } else {
    fh->seg_update_map = (uint8_t)af_f(b, 1u);
    fh->seg_temporal_update = fh->seg_update_map ? (uint8_t)af_f(b, 1u) : 0u;
    fh->seg_update_data = (uint8_t)af_f(b, 1u);
  }
  if (fh->seg_update_data) {
    for (i = 0u; i < AV1_MAX_SEGMENTS; ++i) {
      fh->seg_feature_mask[i] = 0u;
      for (j = 0u; j < AV1_SEG_LVL_MAX; ++j) {
        fh->seg_feature_data[i][j] = 0;
        if (af_f(b, 1u)) {
          int32_t val = 0;
          fh->seg_feature_mask[i] |= (uint8_t)(1u << j);
          if (seg_signed[j]) {
            uint32_t bits = seg_bits[j];
            int32_t lim = (int32_t)seg_max[j];
            val = af_su(b, bits + 1u);
            if (val < -lim) val = -lim;
            if (val > lim) val = lim;
          } else if (seg_bits[j] > 0u) {
            val = (int32_t)af_f(b, seg_bits[j]);
            if (val > (int32_t)seg_max[j]) val = (int32_t)seg_max[j];
          }
          fh->seg_feature_data[i][j] = (int16_t)val;
        }
      }
    }
  } else if (fh->primary_ref_frame != AV1_PRIMARY_REF_NONE) {
    uint8_t slot = fh->ref_frame_idx[fh->primary_ref_frame];
    for (i = 0u; i < AV1_MAX_SEGMENTS; ++i) {
      fh->seg_feature_mask[i] = st->ref_seg_mask[slot][i];
      for (j = 0u; j < AV1_SEG_LVL_MAX; ++j) {
        fh->seg_feature_data[i][j] = st->ref_seg_data[slot][i][j];
      }
    }
  }
  fh->seg_last_active_id = 0u;
  for (i = 0u; i < AV1_MAX_SEGMENTS; ++i) {
    if (fh->seg_feature_mask[i] != 0u) fh->seg_last_active_id = (uint8_t)i;
  }
}

static void af_lf_params(struct af_br *b, const struct av1_seq_header *seq,
                         struct av1_frame_header *fh) {
  uint32_t i;
  fh->lf_level[0] = (uint8_t)af_f(b, 6u);
  fh->lf_level[1] = (uint8_t)af_f(b, 6u);
  if (!seq->mono_chrome && (fh->lf_level[0] || fh->lf_level[1])) {
    fh->lf_level[2] = (uint8_t)af_f(b, 6u);
    fh->lf_level[3] = (uint8_t)af_f(b, 6u);
  }
  fh->lf_sharpness = (uint8_t)af_f(b, 3u);
  fh->lf_delta_enabled = (uint8_t)af_f(b, 1u);
  if (fh->lf_delta_enabled && af_f(b, 1u)) {
    for (i = 0u; i < AV1_NUM_REF_FRAMES; ++i) {
      if (af_f(b, 1u)) fh->lf_ref_deltas[i] = (int8_t)af_su(b, 7u);
    }
    for (i = 0u; i < 2u; ++i) {
      if (af_f(b, 1u)) fh->lf_mode_deltas[i] = (int8_t)af_su(b, 7u);
    }
  }
}

static void af_cdef_params(struct af_br *b, const struct av1_seq_header *seq,
                           struct av1_frame_header *fh, int allow_intrabc) {
  uint32_t i, n;
  if (fh->coded_lossless || allow_intrabc || !seq->enable_cdef) return;
  fh->cdef_damping = (uint8_t)(af_f(b, 2u) + 3u);
  fh->cdef_bits = (uint8_t)af_f(b, 2u);
  n = 1u << fh->cdef_bits;
  for (i = 0u; i < n; ++i) {
    fh->cdef_y_pri[i] = (uint8_t)af_f(b, 4u);
    fh->cdef_y_sec[i] = (uint8_t)af_f(b, 2u);
    if (!seq->mono_chrome) {
      fh->cdef_uv_pri[i] = (uint8_t)af_f(b, 4u);
      fh->cdef_uv_sec[i] = (uint8_t)af_f(b, 2u);
    }
  }
}

static void af_lr_params(struct af_br *b, const struct av1_seq_header *seq,
                         struct av1_frame_header *fh, int allow_intrabc) {
  static const uint8_t remap_lr[4] = {0u, 3u, 1u, 2u};
  uint32_t num_planes = seq->mono_chrome ? 1u : 3u, i;
  int uses_lr = 0, uses_chroma_lr = 0;
  if (fh->all_lossless || allow_intrabc || !seq->enable_restoration) return;
  for (i = 0u; i < num_planes; ++i) {
    fh->lr_type[i] = remap_lr[af_f(b, 2u) & 3u];
    if (fh->lr_type[i] != AV1_RESTORE_NONE) {
      uses_lr = 1;
      if (i > 0u) uses_chroma_lr = 1;
    }
  }
  if (uses_lr) {
    uint32_t unit_sz = seq->use_128x128_superblock ? 128u : 64u;
    if (seq->use_128x128_superblock) {
      if (af_f(b, 1u)) unit_sz <<= 1;
    } else {
      if (af_f(b, 1u)) {
        unit_sz <<= 1;
        if (af_f(b, 1u)) unit_sz <<= 1;
      }
    }
    fh->lr_unit_size[0] = unit_sz;
    if (uses_chroma_lr && seq->subsampling_x && seq->subsampling_y) {
      uint32_t shift = af_f(b, 1u);
      fh->lr_unit_size[1] = fh->lr_unit_size[2] = unit_sz >> shift;
    } else {
      fh->lr_unit_size[1] = fh->lr_unit_size[2] = unit_sz;
    }
  }
}

static void af_skip_global_motion(struct af_br *b, const struct av1_frame_header *fh) {
  uint32_t ref;
  if (af_is_intra(fh->frame_type)) return;
  for (ref = 1u; ref <= 7u; ++ref) {
    if (af_f(b, 1u)) { /* is_global */
      if (af_f(b, 1u)) { /* is_rot_zoom */
        (void)af_su(b, 12u); /* alpha */
        (void)af_su(b, 12u); /* beta */
      } else if (af_f(b, 1u)) { /* is_translation */
        (void)af_su(b, fh->allow_high_precision_mv ? 12u : 11u);
        (void)af_su(b, fh->allow_high_precision_mv ? 12u : 11u);
      } else { /* affine */
        (void)af_su(b, 12u); (void)af_su(b, 12u);
        (void)af_su(b, 12u); (void)af_su(b, 12u);
      }
      (void)af_su(b, 12u); (void)af_su(b, 12u);
    }
  }
}

void av1_frame_state_init(struct av1_frame_state *st) {
  uint32_t i;
  if (!st) return;
  af_zero(st, sizeof(*st));
  for (i = 0u; i < AV1_NUM_REF_FRAMES; ++i) {
    af_default_deltas(st->ref_lf_deltas[i], st->ref_mode_deltas[i]);
  }
}

/* Internal placeholder removed by clean parameter passing below. */
int av1_parse_frame_header(const uint8_t *payload, size_t len,
                           const struct av1_seq_header *seq,
                           struct av1_frame_state *st,
                           struct av1_frame_header *out) {
  struct af_br b;
  uint32_t i, id_len = 0u, allow_intrabc = 0u, all_frames = 0xFFu;
  int frame_is_intra;

  if (!payload || !seq || !seq->valid || !st || !out) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  af_zero(out, sizeof(*out));
  af_default_deltas(out->lf_ref_deltas, out->lf_mode_deltas);
  if (len == 0u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  b.d = payload; b.len = len; b.pos = 0u; b.err = 0;
  if (seq->frame_id_numbers_present) {
    id_len = (uint32_t)(seq->additional_frame_id_length + seq->delta_frame_id_length);
  }

  if (seq->reduced_still_picture_header) {
    out->frame_type = AV1_KEY_FRAME;
    out->show_frame = 1u;
    out->showable_frame = 0u;
    out->error_resilient_mode = 1u;
    out->disable_cdf_update = 0u;
    out->allow_screen_content_tools = 0u;
    out->force_integer_mv = 0u;
    out->primary_ref_frame = AV1_PRIMARY_REF_NONE;
    out->refresh_frame_flags = all_frames;
    af_frame_size(&b, seq, out);
    af_render_size(&b, out);
  } else {
    out->show_existing_frame = (uint8_t)af_f(&b, 1u);
    if (out->show_existing_frame) {
      out->frame_to_show_map_idx = (uint8_t)af_f(&b, 3u);
      if (seq->decoder_model_info_present && !seq->equal_picture_interval) {
        (void)af_f(&b, seq->frame_presentation_time_length);
      }
      if (seq->frame_id_numbers_present) (void)af_f(&b, id_len);
      af_byte_align(&b);
      if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      out->header_bytes = b.pos >> 3;
      out->valid = 1u;
      return CAPY_VIDEO_OK;
    }
    out->frame_type = (uint8_t)af_f(&b, 2u);
    out->show_frame = (uint8_t)af_f(&b, 1u);
    if (out->show_frame && seq->decoder_model_info_present &&
        !seq->equal_picture_interval) {
      (void)af_f(&b, seq->frame_presentation_time_length);
    }
    out->showable_frame = out->show_frame ? (uint8_t)(out->frame_type != AV1_KEY_FRAME)
                                          : (uint8_t)af_f(&b, 1u);
    if (out->frame_type == AV1_SWITCH_FRAME ||
        (out->frame_type == AV1_KEY_FRAME && out->show_frame)) {
      out->error_resilient_mode = 1u;
    } else {
      out->error_resilient_mode = (uint8_t)af_f(&b, 1u);
    }
    out->disable_cdf_update = (uint8_t)af_f(&b, 1u);
    if (seq->seq_force_screen_content_tools == 2u) {
      out->allow_screen_content_tools = (uint8_t)af_f(&b, 1u);
    } else {
      out->allow_screen_content_tools = seq->seq_force_screen_content_tools;
    }
    if (out->allow_screen_content_tools) {
      if (seq->seq_force_integer_mv == 2u) {
        out->force_integer_mv = (uint8_t)af_f(&b, 1u);
      } else {
        out->force_integer_mv = seq->seq_force_integer_mv;
      }
    } else {
      out->force_integer_mv = 0u;
    }
    if (seq->frame_id_numbers_present) (void)af_f(&b, id_len);
    if (out->frame_type == AV1_SWITCH_FRAME) {
      out->frame_size_override_flag = 1u;
    } else {
      out->frame_size_override_flag = (uint8_t)af_f(&b, 1u);
    }
    if (seq->enable_order_hint) {
      out->order_hint = af_f(&b, seq->order_hint_bits);
    }
    frame_is_intra = af_is_intra(out->frame_type);
    if (frame_is_intra || out->error_resilient_mode) {
      out->primary_ref_frame = AV1_PRIMARY_REF_NONE;
    } else {
      out->primary_ref_frame = (uint8_t)af_f(&b, 3u);
    }
    if (seq->decoder_model_info_present && seq->op0_decoder_model_present) {
      (void)af_f(&b, seq->buffer_removal_time_length);
    }
    if (out->frame_type == AV1_SWITCH_FRAME ||
        (out->frame_type == AV1_KEY_FRAME && out->show_frame)) {
      out->refresh_frame_flags = all_frames;
    } else {
      out->refresh_frame_flags = (uint8_t)af_f(&b, 8u);
    }
    if (!frame_is_intra || out->refresh_frame_flags != all_frames) {
      if (out->error_resilient_mode && seq->enable_order_hint) {
        for (i = 0u; i < AV1_NUM_REF_FRAMES; ++i) {
          (void)af_f(&b, seq->order_hint_bits);
        }
      }
    }
    if (frame_is_intra) {
      af_frame_size(&b, seq, out);
      af_render_size(&b, out);
      if (out->allow_screen_content_tools &&
          out->upscaled_width == out->frame_width) {
        allow_intrabc = af_f(&b, 1u);
      }
    } else {
      uint32_t frame_refs_short = seq->enable_order_hint ? af_f(&b, 1u) : 0u;
      if (frame_refs_short) {
        (void)af_f(&b, 3u); /* last_frame_idx */
        (void)af_f(&b, 3u); /* gold_frame_idx */
      } else {
        for (i = 0u; i < AV1_REFS_PER_FRAME; ++i) {
          out->ref_frame_idx[i] = (uint8_t)af_f(&b, 3u);
          if (seq->frame_id_numbers_present) {
            (void)af_f(&b, seq->delta_frame_id_length);
          }
        }
      }
      if (out->frame_size_override_flag && !out->error_resilient_mode) {
        uint32_t found = 0u;
        for (i = 0u; i < AV1_REFS_PER_FRAME; ++i) {
          found = af_f(&b, 1u);
          if (found) {
            uint8_t slot = out->ref_frame_idx[i];
            if (st->ref_valid[slot]) {
              out->upscaled_width = st->ref_upscaled_width[slot];
              out->frame_width = st->ref_width[slot];
              out->frame_height = st->ref_height[slot];
              out->render_width = out->upscaled_width;
              out->render_height = out->frame_height;
            }
            af_superres_params(&b, seq, out);
            af_compute_mi(out);
            break;
          }
        }
        if (!found) {
          af_frame_size(&b, seq, out);
          af_render_size(&b, out);
        }
      } else {
        af_frame_size(&b, seq, out);
        af_render_size(&b, out);
      }
      out->allow_high_precision_mv = out->force_integer_mv ? 0u : (uint8_t)af_f(&b, 1u);
      out->interpolation_filter = af_f(&b, 1u) ? 4u : (uint8_t)af_f(&b, 2u);
      out->is_motion_mode_switchable = (uint8_t)af_f(&b, 1u);
      out->use_ref_frame_mvs =
          (!out->error_resilient_mode && seq->enable_ref_frame_mvs)
              ? (uint8_t)af_f(&b, 1u) : 0u;
    }
    if (!out->disable_cdf_update) {
      out->disable_frame_end_update_cdf = (uint8_t)af_f(&b, 1u);
    } else {
      out->disable_frame_end_update_cdf = 1u;
    }
  }

  frame_is_intra = af_is_intra(out->frame_type);
  if (out->primary_ref_frame != AV1_PRIMARY_REF_NONE) {
    uint8_t slot = out->ref_frame_idx[out->primary_ref_frame];
    for (i = 0u; i < AV1_NUM_REF_FRAMES; ++i) {
      out->lf_ref_deltas[i] = st->ref_lf_deltas[slot][i];
    }
    out->lf_mode_deltas[0] = st->ref_mode_deltas[slot][0];
    out->lf_mode_deltas[1] = st->ref_mode_deltas[slot][1];
  }

  af_tile_info(&b, seq, out);
  af_quant_params(&b, seq, out);
  af_seg_params(&b, st, out);
  out->delta_q_present = (out->base_q_idx > 0u) ? (uint8_t)af_f(&b, 1u) : 0u;
  out->delta_q_res = out->delta_q_present ? (uint8_t)af_f(&b, 2u) : 0u;
  if (out->delta_q_present && !allow_intrabc) {
    out->delta_lf_present = (uint8_t)af_f(&b, 1u);
    if (out->delta_lf_present) {
      out->delta_lf_res = (uint8_t)af_f(&b, 2u);
      out->delta_lf_multi = (uint8_t)af_f(&b, 1u);
    }
  }
  out->coded_lossless = 1u;
  for (i = 0u; i < AV1_MAX_SEGMENTS; ++i) {
    int32_t q = (int32_t)out->base_q_idx;
    if (out->seg_enabled && (out->seg_feature_mask[i] & 1u)) {
      q += (int32_t)out->seg_feature_data[i][0];
      if (q < 0) q = 0;
      if (q > 255) q = 255;
    }
    if (!(q == 0 && out->delta_q_y_dc == 0 && out->delta_q_u_dc == 0 &&
          out->delta_q_u_ac == 0 && out->delta_q_v_dc == 0 &&
          out->delta_q_v_ac == 0)) {
      out->coded_lossless = 0u;
    }
  }
  out->all_lossless = (out->coded_lossless && out->frame_width == out->upscaled_width) ? 1u : 0u;

  if (!out->coded_lossless && !allow_intrabc) {
    af_lf_params(&b, seq, out);
  }
  af_cdef_params(&b, seq, out, (int)allow_intrabc);
  af_lr_params(&b, seq, out, (int)allow_intrabc);
  out->tx_mode = out->coded_lossless ? AV1_TX_ONLY_4X4
                                     : (af_f(&b, 1u) ? AV1_TX_SELECT : AV1_TX_LARGEST);
  out->reference_select = (!frame_is_intra) ? (uint8_t)af_f(&b, 1u) : 0u;
  if (!frame_is_intra && out->reference_select) {
    out->skip_mode_present = (uint8_t)af_f(&b, 1u);
  }
  out->allow_warped_motion = (!frame_is_intra && !out->error_resilient_mode &&
                              seq->enable_warped_motion)
                                 ? (uint8_t)af_f(&b, 1u) : 0u;
  out->reduced_tx_set = (uint8_t)af_f(&b, 1u);
  af_skip_global_motion(&b, out);
  if (seq->film_grain_params_present &&
      (out->show_frame || out->showable_frame)) {
    if (af_f(&b, 1u)) { /* apply_grain -> leave tail parsing to Phase 3 */
      return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
    }
  }
  af_byte_align(&b);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  out->header_bytes = b.pos >> 3;
  out->valid = 1u;

  for (i = 0u; i < AV1_NUM_REF_FRAMES; ++i) {
    if ((out->refresh_frame_flags >> i) & 1u) {
      uint32_t s, f;
      st->ref_valid[i] = 1u;
      st->ref_order_hint[i] = out->order_hint;
      st->ref_width[i] = out->frame_width;
      st->ref_height[i] = out->frame_height;
      st->ref_upscaled_width[i] = out->upscaled_width;
      st->ref_mi_cols[i] = out->mi_cols;
      st->ref_mi_rows[i] = out->mi_rows;
      st->ref_frame_type[i] = out->frame_type;
      for (s = 0u; s < AV1_NUM_REF_FRAMES; ++s) {
        st->ref_lf_deltas[i][s] = out->lf_ref_deltas[s];
      }
      st->ref_mode_deltas[i][0] = out->lf_mode_deltas[0];
      st->ref_mode_deltas[i][1] = out->lf_mode_deltas[1];
      for (s = 0u; s < AV1_MAX_SEGMENTS; ++s) {
        st->ref_seg_mask[i][s] = out->seg_feature_mask[s];
        for (f = 0u; f < AV1_SEG_LVL_MAX; ++f) {
          st->ref_seg_data[i][s][f] = out->seg_feature_data[s][f];
        }
      }
    }
  }
  return CAPY_VIDEO_OK;
}

int av1_parse_tile_group_tiles(const uint8_t *tg_payload, size_t tg_len,
                               const struct av1_frame_header *fh,
                               struct av1_tile_slice *out_tiles,
                               uint32_t max_tiles, uint32_t *out_tile_count) {
  struct af_br b;
  uint32_t num_tiles, tg_start = 0u, tg_end, t;
  size_t pos;

  if (!tg_payload || !fh || !fh->valid || !out_tiles || !out_tile_count) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  *out_tile_count = 0u;
  num_tiles = (uint32_t)fh->tile_cols * (uint32_t)fh->tile_rows;
  if (num_tiles == 0u || num_tiles > AV1_MAX_TILES) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  tg_end = num_tiles - 1u;
  b.d = tg_payload; b.len = tg_len; b.pos = 0u; b.err = 0;

  if (num_tiles > 1u) {
    uint32_t start_end = af_f(&b, 1u);
    if (start_end) {
      uint32_t tbits = (uint32_t)(fh->tile_cols_log2 + fh->tile_rows_log2);
      tg_start = af_f(&b, tbits);
      tg_end = af_f(&b, tbits);
    }
    af_byte_align(&b);
    if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (tg_start > tg_end || tg_end >= num_tiles) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
  }
  pos = b.pos >> 3;
  if (pos >= tg_len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  for (t = tg_start; t <= tg_end; ++t) {
    size_t tsz;
    if (t == tg_end) {
      tsz = tg_len - pos;
    } else {
      uint32_t k, val = 0u;
      if (fh->tile_size_bytes == 0u || fh->tile_size_bytes > 4u) {
        return CAPY_VIDEO_ERR_CORRUPT_DATA;
      }
      if (pos + fh->tile_size_bytes > tg_len) {
        return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      }
      for (k = 0u; k < fh->tile_size_bytes; ++k) {
        val |= ((uint32_t)tg_payload[pos + k]) << (k * 8u);
      }
      pos += fh->tile_size_bytes;
      tsz = (size_t)val + 1u;
      if (tsz > tg_len - pos) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    if (*out_tile_count < max_tiles) {
      out_tiles[*out_tile_count].offset = pos;
      out_tiles[*out_tile_count].size = tsz;
      out_tiles[*out_tile_count].row = (uint16_t)(t / fh->tile_cols);
      out_tiles[*out_tile_count].col = (uint16_t)(t % fh->tile_cols);
    }
    (*out_tile_count)++;
    pos += tsz;
  }
  return CAPY_VIDEO_OK;
}

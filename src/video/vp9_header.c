/*
 * src/video/vp9_header.c — Pure C11 freestanding VP9 Profile 0-3 uncompressed
 * header, superframe index, and compressed header probability-diff parser.
 */
#include "vp9_header.h"
#include "capy_video.h"
#include "vp9_bool.h"
#include "vp9_prob_adapt.h"
#include "vp9_probs.h"

struct vp9_bitr {
  const uint8_t *d;
  size_t len;
  size_t bit_pos;
  int err;
};

static void vp9_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

static uint32_t br_u(struct vp9_bitr *b, unsigned n) {
  uint32_t v = 0u, i;
  if (n > 32u || b->err) { b->err = 1; return 0u; }
  if (b->bit_pos > b->len * 8u || n > b->len * 8u - b->bit_pos) {
    b->err = 1;
    return 0u;
  }
  for (i = 0u; i < n; ++i) {
    size_t bi = b->bit_pos >> 3;
    unsigned sh = 7u - (unsigned)(b->bit_pos & 7u);
    v = (v << 1) | ((uint32_t)(b->d[bi] >> sh) & 1u);
    b->bit_pos++;
  }
  return v;
}

static int32_t br_s(struct vp9_bitr *b, unsigned n) {
  uint32_t mag = br_u(b, n);
  uint32_t sgn = br_u(b, 1u);
  if (b->err) return 0;
  return sgn ? -(int32_t)mag : (int32_t)mag;
}

static int8_t read_delta_q(struct vp9_bitr *b) {
  if (!br_u(b, 1u)) return 0;
  return (int8_t)br_s(b, 4u);
}

static uint32_t calc_min_log2_tile_cols(uint32_t sb64_cols) {
  uint32_t min_l2 = 0u;
  while ((64u << min_l2) < sb64_cols) min_l2++;
  return min_l2;
}

static uint32_t calc_max_log2_tile_cols(uint32_t sb64_cols) {
  uint32_t max_l2 = 1u;
  while ((sb64_cols >> max_l2) >= 4u) max_l2++;
  return max_l2 - 1u;
}

int vp9_parse_superframe_index(const uint8_t *data, size_t len,
                               struct vp9_superframe_info *out) {
  uint8_t marker;
  unsigned bytes_per_sz, nframes, i, k;
  size_t idx_len, pos, off;
  if (!out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  vp9_zero(out, sizeof(*out));
  if (!data || len == 0u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  out->frame_count = 1u;
  out->offsets[0] = 0u;
  out->sizes[0] = len;

  marker = data[len - 1u];
  if ((marker & 0xE0u) != 0xC0u) return CAPY_VIDEO_OK;
  bytes_per_sz = ((marker >> 3) & 3u) + 1u;
  nframes = (marker & 7u) + 1u;
  idx_len = 2u + (size_t)nframes * (size_t)bytes_per_sz;
  if (idx_len > len || data[len - idx_len] != marker) return CAPY_VIDEO_OK;

  out->is_superframe = 1;
  out->frame_count = nframes;
  pos = len - idx_len + 1u;
  off = 0u;
  for (i = 0u; i < nframes; ++i) {
    size_t sz = 0u;
    for (k = 0u; k < bytes_per_sz; ++k) {
      sz |= (size_t)data[pos + k] << (k * 8u);
    }
    pos += bytes_per_sz;
    if (sz == 0u || sz > (len - idx_len) - off) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    out->offsets[i] = off;
    out->sizes[i] = sz;
    off += sz;
  }
  return CAPY_VIDEO_OK;
}

static int read_color_config(struct vp9_bitr *b, struct vp9_uncompressed_header *uh) {
  if (uh->profile >= 2u) {
    uh->bit_depth = br_u(b, 1u) ? 12u : 10u;
  } else {
    uh->bit_depth = 8u;
  }
  uh->color_space = (uint8_t)br_u(b, 3u);
  if (b->err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  if (uh->color_space != VP9_CS_RGB) {
    uh->full_range = (uint8_t)br_u(b, 1u);
    if (uh->profile == 1u || uh->profile == 3u) {
      uh->subsampling_x = (uint8_t)br_u(b, 1u);
      uh->subsampling_y = (uint8_t)br_u(b, 1u);
      if (br_u(b, 1u) != 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    } else {
      uh->subsampling_x = 1u;
      uh->subsampling_y = 1u;
    }
  } else {
    uh->full_range = 1u;
    if (uh->profile == 1u || uh->profile == 3u) {
      uh->subsampling_x = 0u;
      uh->subsampling_y = 0u;
      if (br_u(b, 1u) != 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    } else {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
  }
  return b->err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
}

static int read_frame_size(struct vp9_bitr *b, struct vp9_uncompressed_header *uh) {
  uh->width = br_u(b, 16u) + 1u;
  uh->height = br_u(b, 16u) + 1u;
  if (b->err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  uh->mi_cols = (uh->width + 7u) >> 3;
  uh->mi_rows = (uh->height + 7u) >> 3;
  uh->sb64_cols = (uh->mi_cols + 7u) >> 3;
  uh->sb64_rows = (uh->mi_rows + 7u) >> 3;
  return CAPY_VIDEO_OK;
}

static int read_render_size(struct vp9_bitr *b, struct vp9_uncompressed_header *uh) {
  if (br_u(b, 1u)) {
    uh->render_width = br_u(b, 16u) + 1u;
    uh->render_height = br_u(b, 16u) + 1u;
  } else {
    uh->render_width = uh->width;
    uh->render_height = uh->height;
  }
  return b->err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
}

static int read_loop_filter_params(struct vp9_bitr *b,
                                   struct vp9_uncompressed_header *uh) {
  int i;
  uh->loop_filter_level = (uint8_t)br_u(b, 6u);
  uh->loop_filter_sharpness = (uint8_t)br_u(b, 3u);
  uh->loop_filter_delta_enabled = (int)br_u(b, 1u);
  if (uh->loop_filter_delta_enabled) {
    uh->loop_filter_delta_update = (int)br_u(b, 1u);
    if (uh->loop_filter_delta_update) {
      for (i = 0; i < 4; ++i) {
        if (br_u(b, 1u)) uh->loop_filter_ref_deltas[i] = (int8_t)br_s(b, 6u);
      }
      for (i = 0; i < 2; ++i) {
        if (br_u(b, 1u)) uh->loop_filter_mode_deltas[i] = (int8_t)br_s(b, 6u);
      }
    }
  }
  return b->err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
}

static int read_seg_params(struct vp9_bitr *b, struct vp9_uncompressed_header *uh) {
  static const uint8_t k_seg_bits[VP9_SEG_LVL_MAX] = { 8u, 6u, 2u, 0u };
  static const uint8_t k_seg_signed[VP9_SEG_LVL_MAX] = { 1u, 1u, 0u, 0u };
  uint32_t i, j;
  uh->seg_enabled = (int)br_u(b, 1u);
  if (!uh->seg_enabled) return b->err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
  uh->seg_update_map = (int)br_u(b, 1u);
  if (uh->seg_update_map) {
    for (i = 0u; i < 7u; ++i) {
      uh->seg_tree_probs[i] = br_u(b, 1u) ? (uint8_t)br_u(b, 8u) : 255u;
    }
    uh->seg_temporal_update = (int)br_u(b, 1u);
    for (i = 0u; i < 3u; ++i) {
      uh->seg_pred_prob[i] = (uh->seg_temporal_update && br_u(b, 1u))
                                 ? (uint8_t)br_u(b, 8u) : 255u;
    }
  }
  uh->seg_update_data = (int)br_u(b, 1u);
  if (uh->seg_update_data) {
    uh->seg_abs_or_delta = (int)br_u(b, 1u);
    for (i = 0u; i < VP9_MAX_SEGMENTS; ++i) {
      for (j = 0u; j < VP9_SEG_LVL_MAX; ++j) {
        uh->seg_feature_enabled[i][j] = (uint8_t)br_u(b, 1u);
        uh->seg_feature_data[i][j] = 0;
        if (uh->seg_feature_enabled[i][j] && k_seg_bits[j] > 0u) {
          int32_t v = k_seg_signed[j] ? br_s(b, k_seg_bits[j])
                                      : (int32_t)br_u(b, k_seg_bits[j]);
          uh->seg_feature_data[i][j] = (int16_t)v;
        }
      }
    }
  }
  return b->err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
}

int vp9_parse_uncompressed_header(const uint8_t *data, size_t len,
                                  const uint32_t ref_w[VP9_NUM_REF_FRAMES],
                                  const uint32_t ref_h[VP9_NUM_REF_FRAMES],
                                  struct vp9_uncompressed_header *out) {
  static const uint8_t k_filter_map[4] = {
    VP9_FILTER_EIGHTTAP_SMOOTH, VP9_FILTER_EIGHTTAP,
    VP9_FILTER_EIGHTTAP_SHARP, VP9_FILTER_BILINEAR
  };
  struct vp9_bitr b;
  uint32_t marker, prof_lo, prof_hi, i;
  uint32_t min_l2, max_l2, inc;
  size_t hdr_bytes;
  int rc;

  if (!out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  vp9_zero(out, sizeof(*out));
  out->bit_depth = 8u;
  if (!data || len < 1u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  b.d = data; b.len = len; b.bit_pos = 0u; b.err = 0;
  marker = br_u(&b, 2u);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  if (marker != 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  prof_lo = br_u(&b, 1u);
  prof_hi = br_u(&b, 1u);
  out->profile = (uint8_t)((prof_hi << 1) | prof_lo);
  if (out->profile == 3u) {
    if (br_u(&b, 1u) != 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  out->show_existing_frame = (int)br_u(&b, 1u);
  if (out->show_existing_frame) {
    out->frame_to_show_map_idx = (uint8_t)br_u(&b, 3u);
    return b.err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
  }
  out->is_keyframe = (br_u(&b, 1u) == 0u);
  out->show_frame = (int)br_u(&b, 1u);
  out->error_resilient_mode = (int)br_u(&b, 1u);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  if (out->is_keyframe) {
    if (br_u(&b, 8u) != 0x49u || br_u(&b, 8u) != 0x83u || br_u(&b, 8u) != 0x42u) {
      return b.err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    rc = read_color_config(&b, out);
    if (rc != CAPY_VIDEO_OK) return rc;
    rc = read_frame_size(&b, out);
    if (rc != CAPY_VIDEO_OK) return rc;
    rc = read_render_size(&b, out);
    if (rc != CAPY_VIDEO_OK) return rc;
    out->refresh_frame_flags = 0xFFu;
  } else {
    if (!out->show_frame) out->intra_only = (int)br_u(&b, 1u);
    if (!out->error_resilient_mode) out->reset_frame_context = (uint8_t)br_u(&b, 2u);
    if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (out->intra_only) {
      if (br_u(&b, 8u) != 0x49u || br_u(&b, 8u) != 0x83u || br_u(&b, 8u) != 0x42u) {
        return b.err ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_ERR_CORRUPT_DATA;
      }
      if (out->profile > 0u) {
        rc = read_color_config(&b, out);
        if (rc != CAPY_VIDEO_OK) return rc;
      } else {
        out->color_space = VP9_CS_BT_601;
        out->subsampling_x = 1u;
        out->subsampling_y = 1u;
      }
      out->refresh_frame_flags = (uint8_t)br_u(&b, 8u);
      rc = read_frame_size(&b, out);
      if (rc != CAPY_VIDEO_OK) return rc;
      rc = read_render_size(&b, out);
      if (rc != CAPY_VIDEO_OK) return rc;
    } else {
      int found_ref = 0;
      out->refresh_frame_flags = (uint8_t)br_u(&b, 8u);
      for (i = 0u; i < VP9_REFS_PER_FRAME; ++i) {
        out->ref_frame_idx[i] = (uint8_t)br_u(&b, 3u);
        out->ref_frame_sign_bias[i + 1u] = (uint8_t)br_u(&b, 1u);
      }
      for (i = 0u; i < VP9_REFS_PER_FRAME; ++i) {
        found_ref = (int)br_u(&b, 1u);
        if (found_ref) {
          uint8_t r = out->ref_frame_idx[i];
          if (ref_w && ref_h && ref_w[r] > 0u && ref_h[r] > 0u) {
            out->width = ref_w[r];
            out->height = ref_h[r];
            out->mi_cols = (out->width + 7u) >> 3;
            out->mi_rows = (out->height + 7u) >> 3;
            out->sb64_cols = (out->mi_cols + 7u) >> 3;
            out->sb64_rows = (out->mi_rows + 7u) >> 3;
          }
          break;
        }
      }
      if (!found_ref) {
        rc = read_frame_size(&b, out);
        if (rc != CAPY_VIDEO_OK) return rc;
      }
      rc = read_render_size(&b, out);
      if (rc != CAPY_VIDEO_OK) return rc;
      out->allow_high_precision_mv = (int)br_u(&b, 1u);
      out->interp_filter = br_u(&b, 1u) ? VP9_FILTER_SWITCHABLE
                                        : k_filter_map[br_u(&b, 2u) & 3u];
      if (out->profile == 0u || out->profile == 2u) {
        out->subsampling_x = 1u;
        out->subsampling_y = 1u;
      }
    }
  }
  if (!out->error_resilient_mode) {
    out->refresh_frame_context = (int)br_u(&b, 1u);
    out->frame_parallel_decoding_mode = (int)br_u(&b, 1u);
  }
  out->frame_context_idx = (uint8_t)br_u(&b, 2u);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  rc = read_loop_filter_params(&b, out);
  if (rc != CAPY_VIDEO_OK) return rc;

  out->base_q_idx = (uint8_t)br_u(&b, 8u);
  out->delta_q_y_dc = read_delta_q(&b);
  out->delta_q_uv_dc = read_delta_q(&b);
  out->delta_q_uv_ac = read_delta_q(&b);
  out->lossless = (out->base_q_idx == 0u && out->delta_q_y_dc == 0 &&
                   out->delta_q_uv_dc == 0 && out->delta_q_uv_ac == 0);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  rc = read_seg_params(&b, out);
  if (rc != CAPY_VIDEO_OK) return rc;

  if (out->sb64_cols > 0u) {
    min_l2 = calc_min_log2_tile_cols(out->sb64_cols);
    max_l2 = calc_max_log2_tile_cols(out->sb64_cols);
    out->tile_cols_log2 = min_l2;
    while (out->tile_cols_log2 < max_l2) {
      inc = br_u(&b, 1u);
      if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      if (!inc) break;
      out->tile_cols_log2++;
    }
    out->tile_rows_log2 = br_u(&b, 1u);
    if (out->tile_rows_log2) out->tile_rows_log2 += br_u(&b, 1u);
    if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  } else {
    /* Inter frame reusing reference dims without ref_w/ref_h supplied:
     * cannot determine min/max tile cols without prior ref state. */
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }

  out->compressed_header_size = (size_t)br_u(&b, 16u);
  if (b.err) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  /* Byte-align trailing padding bits (VP9 §6.2 trailing_bits). */
  hdr_bytes = (b.bit_pos + 7u) >> 3;
  if (hdr_bytes > len || out->compressed_header_size > len - hdr_bytes) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  out->uncompressed_header_bytes = hdr_bytes;
  out->compressed_header_offset = hdr_bytes;
  out->tile_data_offset = hdr_bytes + out->compressed_header_size;
  out->tile_data_size = len - out->tile_data_offset;
  return CAPY_VIDEO_OK;
}

static void vp9_copy_bytes(void *dst, const void *src, size_t n);
static void upd_diff(struct vp9_bool_dec *bd, uint8_t *p, uint32_t *cnt);
static void upd_mv(struct vp9_bool_dec *bd, uint8_t *p, uint32_t *cnt);

int vp9_parse_uncompressed_header_ex(const uint8_t *data, size_t len,
                                     struct vp9_header_state *st,
                                     struct vp9_uncompressed_header *out) {
  int rc;
  uint32_t i, j;
  if (!st || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  rc = vp9_parse_uncompressed_header(data, len, st->ref_w, st->ref_h, out);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (out->show_existing_frame) return CAPY_VIDEO_OK;

  st->raw_frame_context_idx = out->frame_context_idx;
  st->saved_reset_ctx = out->reset_frame_context;
  st->setup_past_indep = (out->is_keyframe || out->intra_only || out->error_resilient_mode) ? 1 : 0;

  if (st->setup_past_indep) {
    vp9_zero(st->seg_feature_enabled, sizeof(st->seg_feature_enabled));
    vp9_zero(st->seg_feature_data, sizeof(st->seg_feature_data));
    st->seg_abs_or_delta = 0;
    st->lf_ref_deltas[0] = 1;
    st->lf_ref_deltas[1] = 0;
    st->lf_ref_deltas[2] = -1;
    st->lf_ref_deltas[3] = -1;
    st->lf_mode_deltas[0] = 0;
    st->lf_mode_deltas[1] = 0;
    vp9_zero(st->ref_frame_sign_bias, sizeof(st->ref_frame_sign_bias));
    /* Spec §6.2 line 1650: reset frame_context_idx to 0 after save_probs. */
    out->frame_context_idx = 0u;
    if (out->error_resilient_mode) {
      out->refresh_frame_context = 0;
      out->frame_parallel_decoding_mode = 1;
    }
  }
  if (out->is_keyframe || out->intra_only) {
    out->ref_frame_sign_bias[1] = out->ref_frame_sign_bias[2] = out->ref_frame_sign_bias[3] = 0u;
    st->bit_depth = out->bit_depth;
    st->subsampling_x = out->subsampling_x;
    st->subsampling_y = out->subsampling_y;
  } else {
    st->ref_frame_sign_bias[1] = out->ref_frame_sign_bias[1];
    st->ref_frame_sign_bias[2] = out->ref_frame_sign_bias[2];
    st->ref_frame_sign_bias[3] = out->ref_frame_sign_bias[3];
    if (st->bit_depth != 0u) out->bit_depth = st->bit_depth;
    else if (out->profile >= 2u) out->bit_depth = 10u;
    if (out->profile == 1u || out->profile == 3u) {
      out->subsampling_x = st->subsampling_x;
      out->subsampling_y = st->subsampling_y;
    }
  }

  /* Merge loop filter deltas with persistent state. */
  if (out->loop_filter_delta_enabled && out->loop_filter_delta_update) {
    struct vp9_bitr b;
    {
      b.d = data; b.len = len; b.bit_pos = 0u; b.err = 0;
      (void)br_u(&b, 2u); /* marker */
      { uint32_t pl = br_u(&b, 1u), ph = br_u(&b, 1u);
        if (((ph << 1) | pl) == 3u) (void)br_u(&b, 1u); }
      (void)br_u(&b, 1u); /* show_existing */
      (void)br_u(&b, 1u); /* frame_type */
      (void)br_u(&b, 1u); /* show_frame */
      (void)br_u(&b, 1u); /* error_resilient */
      if (out->is_keyframe) {
        (void)br_u(&b, 24u);
        if (out->profile >= 2u) (void)br_u(&b, 1u);
        { uint32_t cs = br_u(&b, 3u);
          if (cs != VP9_CS_RGB) { (void)br_u(&b, 1u); if (out->profile == 1u || out->profile == 3u) (void)br_u(&b, 3u); }
          else if (out->profile == 1u || out->profile == 3u) (void)br_u(&b, 1u); }
        (void)br_u(&b, 32u);
        if (br_u(&b, 1u)) (void)br_u(&b, 32u);
      } else {
        if (!out->show_frame) (void)br_u(&b, 1u);
        if (!out->error_resilient_mode) (void)br_u(&b, 2u);
        if (out->intra_only) {
          (void)br_u(&b, 24u);
          if (out->profile > 0u) {
            if (out->profile >= 2u) (void)br_u(&b, 1u);
            { uint32_t cs = br_u(&b, 3u);
              if (cs != VP9_CS_RGB) { (void)br_u(&b, 1u); if (out->profile == 1u || out->profile == 3u) (void)br_u(&b, 3u); }
              else if (out->profile == 1u || out->profile == 3u) (void)br_u(&b, 1u); }
          }
          (void)br_u(&b, 8u);
          (void)br_u(&b, 32u);
          if (br_u(&b, 1u)) (void)br_u(&b, 32u);
        } else {
          int found = 0;
          (void)br_u(&b, 8u);
          (void)br_u(&b, 12u);
          for (i = 0u; i < 3u; ++i) { if (br_u(&b, 1u)) { found = 1; break; } }
          if (!found) (void)br_u(&b, 32u);
          if (br_u(&b, 1u)) (void)br_u(&b, 32u);
          (void)br_u(&b, 1u);
          if (!br_u(&b, 1u)) (void)br_u(&b, 2u);
        }
      }
      if (!out->error_resilient_mode) (void)br_u(&b, 2u);
      (void)br_u(&b, 2u);
      (void)br_u(&b, 6u);
      (void)br_u(&b, 3u);
      (void)br_u(&b, 1u);
      (void)br_u(&b, 1u);
      for (i = 0u; i < 4u; ++i) {
        if (br_u(&b, 1u)) st->lf_ref_deltas[i] = (int8_t)br_s(&b, 6u);
      }
      for (i = 0u; i < 2u; ++i) {
        if (br_u(&b, 1u)) st->lf_mode_deltas[i] = (int8_t)br_s(&b, 6u);
      }
    }
  }
  for (i = 0u; i < 4u; ++i) out->loop_filter_ref_deltas[i] = st->lf_ref_deltas[i];
  for (i = 0u; i < 2u; ++i) out->loop_filter_mode_deltas[i] = st->lf_mode_deltas[i];

  /* Merge segmentation state with persistent state. */
  if (out->seg_enabled) {
    if (out->seg_update_map) {
      vp9_copy_bytes(st->seg_tree_probs, out->seg_tree_probs, 7u);
      vp9_copy_bytes(st->seg_pred_prob, out->seg_pred_prob, 3u);
    } else {
      vp9_copy_bytes(out->seg_tree_probs, st->seg_tree_probs, 7u);
      vp9_copy_bytes(out->seg_pred_prob, st->seg_pred_prob, 3u);
    }
    if (out->seg_update_data) {
      st->seg_abs_or_delta = out->seg_abs_or_delta;
      for (i = 0u; i < VP9_MAX_SEGMENTS; ++i) {
        for (j = 0u; j < VP9_SEG_LVL_MAX; ++j) {
          st->seg_feature_enabled[i][j] = out->seg_feature_enabled[i][j];
          st->seg_feature_data[i][j] = out->seg_feature_data[i][j];
        }
      }
    } else {
      out->seg_abs_or_delta = st->seg_abs_or_delta;
      for (i = 0u; i < VP9_MAX_SEGMENTS; ++i) {
        for (j = 0u; j < VP9_SEG_LVL_MAX; ++j) {
          out->seg_feature_enabled[i][j] = st->seg_feature_enabled[i][j];
          out->seg_feature_data[i][j] = st->seg_feature_data[i][j];
        }
      }
    }
  }
  return CAPY_VIDEO_OK;
}

int vp9_parse_compressed_header_ex(const uint8_t *data, size_t len,
                                   const struct vp9_uncompressed_header *uh,
                                   struct vp9_frame_probs *probs,
                                   uint8_t *out_tx_mode,
                                   uint8_t *out_ref_mode,
                                   int8_t *out_comp_fixed_ref,
                                   int8_t out_comp_var_ref[2]) {
  struct vp9_bool_dec bd;
  uint32_t tx_mode, i, j, k, l;
  int max_tx;
  uint8_t ref_mode = VP9_SINGLE_REFERENCE;

  if (!data || !uh || !probs || !out_tx_mode || !out_ref_mode ||
      !out_comp_fixed_ref || !out_comp_var_ref) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  *out_comp_fixed_ref = 3;
  out_comp_var_ref[0] = 1;
  out_comp_var_ref[1] = 2;
  if (uh->show_existing_frame || uh->compressed_header_size == 0u) {
    *out_tx_mode = VP9_ONLY_4X4;
    *out_ref_mode = VP9_SINGLE_REFERENCE;
    return CAPY_VIDEO_OK;
  }
  if (uh->compressed_header_offset > len ||
      uh->compressed_header_size > len - uh->compressed_header_offset) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  if (vp9_bool_init(&bd, data + uh->compressed_header_offset,
                    uh->compressed_header_size) != 0) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  if (vp9_bool_check_marker(&bd) != 0) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  if (uh->lossless) {
    tx_mode = VP9_ONLY_4X4;
  } else {
    tx_mode = vp9_bool_read_literal(&bd, 2);
    if (tx_mode == VP9_ALLOW_32X32) tx_mode += (uint32_t)vp9_bool_read_bit(&bd);
    if (tx_mode == VP9_TX_MODE_SELECT) {
      for (i = 0u; i < 2u; ++i) upd_diff(&bd, &probs->tx_8x8[i][0], 0);
      for (i = 0u; i < 2u; ++i)
        for (j = 0u; j < 2u; ++j) upd_diff(&bd, &probs->tx_16x16[i][j], 0);
      for (i = 0u; i < 2u; ++i)
        for (j = 0u; j < 3u; ++j) upd_diff(&bd, &probs->tx_32x32[i][j], 0);
    }
  }
  if (vp9_bool_error(&bd)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  max_tx = (tx_mode == VP9_TX_MODE_SELECT) ? 3 : (int)tx_mode;
  for (i = 0u; i <= (uint32_t)max_tx; ++i) {
    if (vp9_bool_read_bit(&bd)) {
      for (j = 0u; j < 2u; ++j) {
        for (k = 0u; k < 2u; ++k) {
          uint32_t band;
          for (band = 0u; band < 6u; ++band) {
            uint32_t max_ctx = (band == 0u) ? 3u : 6u;
            uint32_t ctx;
            for (ctx = 0u; ctx < max_ctx; ++ctx) {
              for (l = 0u; l < 3u; ++l) {
                upd_diff(&bd, &probs->coef_probs[i][j][k][band][ctx][l], 0);
              }
            }
          }
        }
      }
    }
    if (vp9_bool_error(&bd)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }

  for (i = 0u; i < 3u; ++i) upd_diff(&bd, &probs->skip_probs[i], 0);

  if (!uh->is_keyframe && !uh->intra_only) {
    uint8_t ref0 = uh->ref_frame_sign_bias[1];
    int allow_compound = (ref0 != uh->ref_frame_sign_bias[2]) ||
                         (ref0 != uh->ref_frame_sign_bias[3]);
    for (i = 0u; i < 7u; ++i)
      for (j = 0u; j < 3u; ++j) upd_diff(&bd, &probs->inter_mode_probs[i][j], 0);
    if (uh->interp_filter == VP9_FILTER_SWITCHABLE) {
      for (i = 0u; i < 4u; ++i)
        for (j = 0u; j < 2u; ++j) upd_diff(&bd, &probs->interp_filter_probs[i][j], 0);
    }
    for (i = 0u; i < 4u; ++i) upd_diff(&bd, &probs->is_inter_probs[i], 0);
    if (allow_compound) {
      ref_mode = vp9_bool_read_bit(&bd)
                     ? (uint8_t)(vp9_bool_read_bit(&bd)
                                     ? VP9_REFERENCE_MODE_SELECT
                                     : VP9_COMPOUND_REFERENCE)
                     : (uint8_t)VP9_SINGLE_REFERENCE;
      if (ref_mode != VP9_SINGLE_REFERENCE) {
        if (uh->ref_frame_sign_bias[1] == uh->ref_frame_sign_bias[2]) {
          *out_comp_fixed_ref = 3;
          out_comp_var_ref[0] = 1;
          out_comp_var_ref[1] = 2;
        } else if (uh->ref_frame_sign_bias[1] == uh->ref_frame_sign_bias[3]) {
          *out_comp_fixed_ref = 2;
          out_comp_var_ref[0] = 1;
          out_comp_var_ref[1] = 3;
        } else {
          *out_comp_fixed_ref = 1;
          out_comp_var_ref[0] = 2;
          out_comp_var_ref[1] = 3;
        }
      }
    }
    if (ref_mode == VP9_REFERENCE_MODE_SELECT) {
      for (i = 0u; i < 5u; ++i) upd_diff(&bd, &probs->comp_mode_prob[i], 0);
    }
    if (ref_mode != VP9_SINGLE_REFERENCE) {
      for (i = 0u; i < 5u; ++i) upd_diff(&bd, &probs->comp_ref_prob[i], 0);
    }
    if (ref_mode != VP9_COMPOUND_REFERENCE) {
      for (i = 0u; i < 5u; ++i) {
        upd_diff(&bd, &probs->single_ref_prob[i][0], 0);
        upd_diff(&bd, &probs->single_ref_prob[i][1], 0);
      }
    }
    for (i = 0u; i < 4u; ++i)
      for (j = 0u; j < 9u; ++j) upd_diff(&bd, &probs->y_mode_probs[i][j], 0);
    for (i = 0u; i < 16u; ++i)
      for (j = 0u; j < 3u; ++j) upd_diff(&bd, &probs->partition_probs[i][j], 0);
    for (i = 0u; i < 3u; ++i) upd_mv(&bd, &probs->mv.joints[i], 0);
    for (i = 0u; i < 2u; ++i) {
      upd_mv(&bd, &probs->mv.sign[i], 0);
      for (j = 0u; j < 10u; ++j) upd_mv(&bd, &probs->mv.classes[i][j], 0);
      upd_mv(&bd, &probs->mv.class0[i][0], 0);
      for (j = 0u; j < 10u; ++j) upd_mv(&bd, &probs->mv.bits[i][j], 0);
    }
    for (i = 0u; i < 2u; ++i) {
      for (j = 0u; j < 2u; ++j)
        for (k = 0u; k < 3u; ++k) upd_mv(&bd, &probs->mv.class0_fp[i][j][k], 0);
      for (j = 0u; j < 3u; ++j) upd_mv(&bd, &probs->mv.fp[i][j], 0);
    }
    if (uh->allow_high_precision_mv) {
      for (i = 0u; i < 2u; ++i) {
        upd_mv(&bd, &probs->mv.class0_hp[i], 0);
        upd_mv(&bd, &probs->mv.hp[i], 0);
      }
    }
  }
  if (vp9_bool_error(&bd)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  *out_tx_mode = (uint8_t)tx_mode;
  *out_ref_mode = ref_mode;
  return CAPY_VIDEO_OK;
}

static void vp9_copy_bytes(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

static void vp9_init_default_probs(struct vp9_compressed_header *ch) {
  vp9_copy_bytes(ch->tx_8x8, vp9_default_tx_8x8_probs, sizeof(ch->tx_8x8));
  vp9_copy_bytes(ch->tx_16x16, vp9_default_tx_16x16_probs, sizeof(ch->tx_16x16));
  vp9_copy_bytes(ch->tx_32x32, vp9_default_tx_32x32_probs, sizeof(ch->tx_32x32));
  vp9_copy_bytes(ch->skip_probs, vp9_default_skip_prob, sizeof(ch->skip_probs));
  vp9_copy_bytes(ch->inter_mode_probs, vp9_default_inter_mode_probs,
                 sizeof(ch->inter_mode_probs));
  vp9_copy_bytes(ch->interp_filter_probs, vp9_default_interp_filter_probs,
                 sizeof(ch->interp_filter_probs));
  vp9_copy_bytes(ch->is_inter_probs, vp9_default_is_inter_prob,
                 sizeof(ch->is_inter_probs));
  vp9_copy_bytes(ch->comp_mode_prob, vp9_default_comp_mode_prob,
                 sizeof(ch->comp_mode_prob));
  vp9_copy_bytes(ch->comp_ref_prob, vp9_default_comp_ref_prob,
                 sizeof(ch->comp_ref_prob));
  vp9_copy_bytes(ch->single_ref_prob, vp9_default_single_ref_prob,
                 sizeof(ch->single_ref_prob));
  vp9_copy_bytes(ch->y_mode_probs, vp9_default_y_mode_probs,
                 sizeof(ch->y_mode_probs));
  vp9_copy_bytes(ch->partition_probs, vp9_default_partition_probs,
                 sizeof(ch->partition_probs));
  vp9_copy_bytes(ch->coef_probs, vp9_default_coef_probs,
                 sizeof(ch->coef_probs));
  vp9_copy_bytes(ch->mv.joints, vp9_default_mv_joint_probs,
                 sizeof(ch->mv.joints));
  vp9_copy_bytes(ch->mv.sign, vp9_default_mv_sign_prob, sizeof(ch->mv.sign));
  vp9_copy_bytes(ch->mv.classes, vp9_default_mv_class_probs,
                 sizeof(ch->mv.classes));
  ch->mv.class0[0][0] = vp9_default_mv_class0_bit_prob[0];
  ch->mv.class0[1][0] = vp9_default_mv_class0_bit_prob[1];
  vp9_copy_bytes(ch->mv.bits, vp9_default_mv_bits_prob, sizeof(ch->mv.bits));
  vp9_copy_bytes(ch->mv.class0_fp, vp9_default_mv_class0_fr_probs,
                 sizeof(ch->mv.class0_fp));
  vp9_copy_bytes(ch->mv.fp, vp9_default_mv_fr_probs, sizeof(ch->mv.fp));
  vp9_copy_bytes(ch->mv.class0_hp, vp9_default_mv_class0_hp_prob,
                 sizeof(ch->mv.class0_hp));
  vp9_copy_bytes(ch->mv.hp, vp9_default_mv_hp_prob, sizeof(ch->mv.hp));
}

static void upd_diff(struct vp9_bool_dec *bd, uint8_t *p, uint32_t *cnt) {
  uint8_t old_v = *p;
  *p = vp9_bool_read_prob_diff(bd, old_v);
  if (*p != old_v && cnt) (*cnt)++;
}

static void upd_mv(struct vp9_bool_dec *bd, uint8_t *p, uint32_t *cnt) {
  uint8_t old_v = *p;
  *p = vp9_bool_read_mv_prob(bd, old_v);
  if (*p != old_v && cnt) (*cnt)++;
}

int vp9_parse_compressed_header(const uint8_t *data, size_t len,
                                const struct vp9_uncompressed_header *uh,
                                struct vp9_compressed_header *out) {
  struct vp9_bool_dec bd;
  uint32_t tx_mode, i, j, k, l;
  int max_tx;

  if (!data || !uh || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  vp9_zero(out, sizeof(*out));
  if (uh->show_existing_frame) return CAPY_VIDEO_OK;
  if (uh->compressed_header_offset > len ||
      uh->compressed_header_size > len - uh->compressed_header_offset) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  vp9_init_default_probs(out);
  if (vp9_bool_init(&bd, data + uh->compressed_header_offset,
                    uh->compressed_header_size) != 0) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  if (vp9_bool_check_marker(&bd) != 0) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  /* 1. tx_mode (VP9 §6.3.1) */
  if (uh->lossless) {
    tx_mode = VP9_ONLY_4X4;
  } else {
    tx_mode = vp9_bool_read_literal(&bd, 2);
    if (tx_mode == VP9_ALLOW_32X32) tx_mode += (uint32_t)vp9_bool_read_bit(&bd);
    if (tx_mode == VP9_TX_MODE_SELECT) {
      for (i = 0u; i < 2u; ++i) upd_diff(&bd, &out->tx_8x8[i][0], &out->tx_prob_updates);
      for (i = 0u; i < 2u; ++i) {
        for (j = 0u; j < 2u; ++j) upd_diff(&bd, &out->tx_16x16[i][j], &out->tx_prob_updates);
      }
      for (i = 0u; i < 2u; ++i) {
        for (j = 0u; j < 3u; ++j) upd_diff(&bd, &out->tx_32x32[i][j], &out->tx_prob_updates);
      }
    }
  }
  out->tx_mode = (uint8_t)tx_mode;
  if (vp9_bool_error(&bd)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  /* 2. coef_probs (VP9 §6.3.3) */
  max_tx = (tx_mode == VP9_TX_MODE_SELECT) ? 3 : (int)tx_mode;
  for (i = 0u; i <= (uint32_t)max_tx; ++i) {
    if (vp9_bool_read_bit(&bd)) {
      for (j = 0u; j < 2u; ++j) {          /* plane: luma/chroma */
        for (k = 0u; k < 2u; ++k) {        /* type: intra/inter */
          uint32_t band;
          for (band = 0u; band < 6u; ++band) {
            uint32_t num_ctx = (band == 0u) ? 3u : 6u;
            uint32_t ctx;
            for (ctx = 0u; ctx < num_ctx; ++ctx) {
              for (l = 0u; l < 3u; ++l) {
                upd_diff(&bd, &out->coef_probs[i][j][k][band][ctx][l],
                         &out->coef_prob_updates);
              }
            }
          }
        }
      }
    }
    if (vp9_bool_error(&bd)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }

  /* 3. skip_probs (VP9 §6.3.5) */
  for (i = 0u; i < 3u; ++i) upd_diff(&bd, &out->skip_probs[i], &out->mode_prob_updates);

  /* 4. Inter-frame probability updates (VP9 §6.3.6..§6.3.16) */
  if (!uh->is_keyframe && !uh->intra_only) {
    uint8_t ref0 = uh->ref_frame_sign_bias[1];
    int allow_compound = (ref0 != uh->ref_frame_sign_bias[2]) ||
                         (ref0 != uh->ref_frame_sign_bias[3]);
    for (i = 0u; i < 7u; ++i) {
      for (j = 0u; j < 3u; ++j) {
        upd_diff(&bd, &out->inter_mode_probs[i][j], &out->mode_prob_updates);
      }
    }
    if (uh->interp_filter == VP9_FILTER_SWITCHABLE) {
      for (i = 0u; i < 4u; ++i) {
        for (j = 0u; j < 2u; ++j) {
          upd_diff(&bd, &out->interp_filter_probs[i][j], &out->mode_prob_updates);
        }
      }
    }
    for (i = 0u; i < 4u; ++i) {
      upd_diff(&bd, &out->is_inter_probs[i], &out->mode_prob_updates);
    }
    if (allow_compound) {
      out->ref_mode = vp9_bool_read_bit(&bd)
                          ? (uint8_t)(vp9_bool_read_bit(&bd)
                                          ? VP9_REFERENCE_MODE_SELECT
                                          : VP9_COMPOUND_REFERENCE)
                          : (uint8_t)VP9_SINGLE_REFERENCE;
    } else {
      out->ref_mode = VP9_SINGLE_REFERENCE;
    }
    if (out->ref_mode == VP9_REFERENCE_MODE_SELECT) {
      for (i = 0u; i < 5u; ++i) {
        upd_diff(&bd, &out->comp_mode_prob[i], &out->mode_prob_updates);
      }
    }
    if (out->ref_mode != VP9_SINGLE_REFERENCE) {
      for (i = 0u; i < 5u; ++i) {
        upd_diff(&bd, &out->comp_ref_prob[i], &out->mode_prob_updates);
      }
    }
    if (out->ref_mode != VP9_COMPOUND_REFERENCE) {
      for (i = 0u; i < 5u; ++i) {
        upd_diff(&bd, &out->single_ref_prob[i][0], &out->mode_prob_updates);
        upd_diff(&bd, &out->single_ref_prob[i][1], &out->mode_prob_updates);
      }
    }
    for (i = 0u; i < 4u; ++i) {
      for (j = 0u; j < 9u; ++j) {
        upd_diff(&bd, &out->y_mode_probs[i][j], &out->mode_prob_updates);
      }
    }
    for (i = 0u; i < 16u; ++i) {
      for (j = 0u; j < 3u; ++j) {
        upd_diff(&bd, &out->partition_probs[i][j], &out->mode_prob_updates);
      }
    }
    /* MV probabilities (VP9 §6.3.16) */
    for (i = 0u; i < 3u; ++i) upd_mv(&bd, &out->mv.joints[i], &out->mv_prob_updates);
    for (i = 0u; i < 2u; ++i) {
      upd_mv(&bd, &out->mv.sign[i], &out->mv_prob_updates);
      for (j = 0u; j < 10u; ++j) upd_mv(&bd, &out->mv.classes[i][j], &out->mv_prob_updates);
      upd_mv(&bd, &out->mv.class0[i][0], &out->mv_prob_updates);
      for (j = 0u; j < 10u; ++j) upd_mv(&bd, &out->mv.bits[i][j], &out->mv_prob_updates);
    }
    for (i = 0u; i < 2u; ++i) {
      for (j = 0u; j < 2u; ++j) {
        for (k = 0u; k < 3u; ++k) {
          upd_mv(&bd, &out->mv.class0_fp[i][j][k], &out->mv_prob_updates);
        }
      }
      for (j = 0u; j < 3u; ++j) upd_mv(&bd, &out->mv.fp[i][j], &out->mv_prob_updates);
    }
    if (uh->allow_high_precision_mv) {
      for (i = 0u; i < 2u; ++i) {
        upd_mv(&bd, &out->mv.class0_hp[i], &out->mv_prob_updates);
        upd_mv(&bd, &out->mv.hp[i], &out->mv_prob_updates);
      }
    }
  }
  if (vp9_bool_error(&bd)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  out->bytes_consumed = vp9_bool_pos(&bd);
  if (out->bytes_consumed > uh->compressed_header_size) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  return CAPY_VIDEO_OK;
}

/*
 * src/video/vp9_decoder.c — Pure C11 freestanding stateful VP9 Profile 0
 * multi-frame decoder (refs, superframes, show_existing_frame, altref,
 * inter/intra tiles, probability adaptation, and in-loop deblocking).
 */
#include "internal/vp9_dec_internal.h"
#include "capy_video.h"
#include "vp9_hbd.h"
#include "vp9_intra.h"
#include "vp9_loopfilter.h"
#include "vp9_txfm.h"

void vp9_dec_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

void vp9_dec_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

int vp9_dec_seg_active(const struct vp9_uncompressed_header *uh,
                       uint8_t seg, int feat) {
  return uh->seg_enabled && uh->seg_feature_enabled[seg][feat];
}

static void *dec_alloc(const struct capy_image_allocator *a, size_t n) {
  void *p = a->alloc(n ? n : 1u, a->user_data);
  if (p && n) vp9_dec_zero(p, n);
  return p;
}

static void dec_free(const struct capy_image_allocator *a, void **p) {
  if (*p && a && a->free) a->free(*p, a->user_data);
  *p = 0;
}

static void dec_free_frame_bufs(struct vp9_decoder *d) {
  int i;
  for (i = 0; i < 3; ++i) {
    dec_free(&d->alloc, (void **)&d->planes[i]);
    dec_free(&d->alloc, (void **)&d->planes16[i]);
    dec_free(&d->alloc, (void **)&d->above_nz[i]);
    dec_free(&d->alloc, (void **)&d->left_nz[i]);
  }
  dec_free(&d->alloc, (void **)&d->inter_scratch16);
  dec_free(&d->alloc, (void **)&d->pred0_scratch16);
  dec_free(&d->alloc, (void **)&d->pred1_scratch16);
  dec_free(&d->alloc, (void **)&d->above_part);
  dec_free(&d->alloc, (void **)&d->left_part);
  dec_free(&d->alloc, (void **)&d->above_seg_pred);
  dec_free(&d->alloc, (void **)&d->left_seg_pred);
  dec_free(&d->alloc, (void **)&d->mi_sizes);
  dec_free(&d->alloc, (void **)&d->skips);
  dec_free(&d->alloc, (void **)&d->tx_sizes);
  dec_free(&d->alloc, (void **)&d->y_modes);
  dec_free(&d->alloc, (void **)&d->seg_ids);
  dec_free(&d->alloc, (void **)&d->interp_filters);
  dec_free(&d->alloc, (void **)&d->ref_frames);
  dec_free(&d->alloc, (void **)&d->mvs);
  dec_free(&d->alloc, (void **)&d->sub_mvs);
  dec_free(&d->alloc, (void **)&d->sub_modes);
  d->plane_cap_y = d->plane_cap_uv = 0u;
  d->plane16_cap_y = d->plane16_cap_uv = 0u;
  d->mi_cap = d->sb_cap_w = d->sb_cap_h = 0u;
}

static void dec_free_prev_bufs(struct vp9_decoder *d) {
  dec_free(&d->alloc, (void **)&d->prev_seg_ids);
  dec_free(&d->alloc, (void **)&d->prev_ref_frames);
  dec_free(&d->alloc, (void **)&d->prev_mvs);
  d->prev_mi_cap = 0u;
}

static void dec_free_ref_slot(struct vp9_decoder *d, int slot) {
  dec_free(&d->alloc, (void **)&d->refs[slot].y);
  dec_free(&d->alloc, (void **)&d->refs[slot].u);
  dec_free(&d->alloc, (void **)&d->refs[slot].v);
  dec_free(&d->alloc, (void **)&d->refs[slot].y16);
  dec_free(&d->alloc, (void **)&d->refs[slot].u16);
  dec_free(&d->alloc, (void **)&d->refs[slot].v16);
  vp9_dec_zero(&d->refs[slot], sizeof(d->refs[slot]));
}

int vp9_decoder_open(struct vp9_decoder **out,
                     const struct capy_image_allocator *allocator,
                     uint32_t max_width, uint32_t max_height) {
  struct vp9_decoder *d;
  int i;
  if (!out || !allocator || !allocator->alloc || !allocator->free) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  *out = 0;
  d = (struct vp9_decoder *)dec_alloc(allocator, sizeof(*d));
  if (!d) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  d->alloc = *allocator;
  d->max_width = (max_width && max_width <= CAPY_VIDEO_MAX_WIDTH)
                     ? max_width : CAPY_VIDEO_MAX_WIDTH;
  d->max_height = (max_height && max_height <= CAPY_VIDEO_MAX_HEIGHT)
                      ? max_height : CAPY_VIDEO_MAX_HEIGHT;
  d->ctx_probs = (struct vp9_frame_probs *)dec_alloc(
      allocator, 4u * sizeof(struct vp9_frame_probs));
  d->cur_probs = (struct vp9_frame_probs *)dec_alloc(
      allocator, sizeof(struct vp9_frame_probs));
  d->counts = (struct vp9_prob_counts *)dec_alloc(
      allocator, sizeof(struct vp9_prob_counts));
  if (!d->ctx_probs || !d->cur_probs || !d->counts) {
    vp9_decoder_close(d);
    return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  }
  for (i = 0; i < 4; ++i) vp9_probs_load_defaults(&d->ctx_probs[i]);
  vp9_probs_load_defaults(d->cur_probs);
  *out = d;
  return CAPY_VIDEO_OK;
}

void vp9_decoder_close(struct vp9_decoder *d) {
  int i;
  struct capy_image_allocator a;
  if (!d) return;
  a = d->alloc;
  for (i = 0; i < (int)VP9_NUM_REF_FRAMES; ++i) dec_free_ref_slot(d, i);
  dec_free_frame_bufs(d);
  dec_free_prev_bufs(d);
  dec_free(&a, (void **)&d->ctx_probs);
  dec_free(&a, (void **)&d->cur_probs);
  dec_free(&a, (void **)&d->counts);
  dec_free(&a, (void **)&d);
}

static int dec_ensure_buffers(struct vp9_decoder *d) {
  size_t y_bytes = (size_t)d->stride_y * (size_t)d->plane_h_y;
  size_t uv_bytes = (size_t)d->stride_uv * (size_t)d->plane_h_uv;
  size_t mi_total = (size_t)d->mi_cols * (size_t)d->mi_rows;
  int i;

  if (d->uh.bit_depth > 8u) {
    size_t y16_b = y_bytes * 2u, uv16_b = uv_bytes * 2u;
    if (y16_b > d->plane16_cap_y || uv16_b > d->plane16_cap_uv) {
      for (i = 0; i < 3; ++i) dec_free(&d->alloc, (void **)&d->planes16[i]);
      d->planes16[0] = (uint16_t *)dec_alloc(&d->alloc, y16_b);
      d->planes16[1] = (uint16_t *)dec_alloc(&d->alloc, uv16_b);
      d->planes16[2] = (uint16_t *)dec_alloc(&d->alloc, uv16_b);
      if (!d->planes16[0] || !d->planes16[1] || !d->planes16[2]) {
        return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
      }
      d->plane16_cap_y = y16_b;
      d->plane16_cap_uv = uv16_b;
    }
    if (!d->inter_scratch16) {
      d->inter_scratch16 = (uint16_t *)dec_alloc(&d->alloc, 160u * 64u * 2u);
      d->pred0_scratch16 = (uint16_t *)dec_alloc(&d->alloc, 64u * 64u * 2u);
      d->pred1_scratch16 = (uint16_t *)dec_alloc(&d->alloc, 64u * 64u * 2u);
      if (!d->inter_scratch16 || !d->pred0_scratch16 || !d->pred1_scratch16) {
        return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
      }
    }
  } else if (y_bytes > d->plane_cap_y || uv_bytes > d->plane_cap_uv) {
    for (i = 0; i < 3; ++i) dec_free(&d->alloc, (void **)&d->planes[i]);
    d->planes[0] = (uint8_t *)dec_alloc(&d->alloc, y_bytes);
    d->planes[1] = (uint8_t *)dec_alloc(&d->alloc, uv_bytes);
    d->planes[2] = (uint8_t *)dec_alloc(&d->alloc, uv_bytes);
    if (!d->planes[0] || !d->planes[1] || !d->planes[2]) {
      return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    d->plane_cap_y = y_bytes;
    d->plane_cap_uv = uv_bytes;
  }
  if (d->sb64_cols > d->sb_cap_w) {
    for (i = 0; i < 3; ++i) {
      dec_free(&d->alloc, (void **)&d->above_nz[i]);
      d->above_nz[i] = (uint8_t *)dec_alloc(&d->alloc, (size_t)d->sb64_cols * 16u);
      if (!d->above_nz[i]) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    dec_free(&d->alloc, (void **)&d->above_part);
    dec_free(&d->alloc, (void **)&d->above_seg_pred);
    d->above_part = (uint8_t *)dec_alloc(&d->alloc, (size_t)d->sb64_cols * 8u);
    d->above_seg_pred = (uint8_t *)dec_alloc(&d->alloc, (size_t)d->sb64_cols * 8u);
    if (!d->above_part || !d->above_seg_pred) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    d->sb_cap_w = d->sb64_cols;
  }
  if (d->sb64_rows > d->sb_cap_h) {
    for (i = 0; i < 3; ++i) {
      dec_free(&d->alloc, (void **)&d->left_nz[i]);
      d->left_nz[i] = (uint8_t *)dec_alloc(&d->alloc, (size_t)d->sb64_rows * 16u);
      if (!d->left_nz[i]) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    dec_free(&d->alloc, (void **)&d->left_part);
    dec_free(&d->alloc, (void **)&d->left_seg_pred);
    d->left_part = (uint8_t *)dec_alloc(&d->alloc, (size_t)d->sb64_rows * 8u);
    d->left_seg_pred = (uint8_t *)dec_alloc(&d->alloc, (size_t)d->sb64_rows * 8u);
    if (!d->left_part || !d->left_seg_pred) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    d->sb_cap_h = d->sb64_rows;
  }
  if (mi_total > (size_t)d->mi_cap) {
    dec_free(&d->alloc, (void **)&d->mi_sizes);
    dec_free(&d->alloc, (void **)&d->skips);
    dec_free(&d->alloc, (void **)&d->tx_sizes);
    dec_free(&d->alloc, (void **)&d->y_modes);
    dec_free(&d->alloc, (void **)&d->seg_ids);
    dec_free(&d->alloc, (void **)&d->interp_filters);
    dec_free(&d->alloc, (void **)&d->ref_frames);
    dec_free(&d->alloc, (void **)&d->mvs);
    dec_free(&d->alloc, (void **)&d->sub_mvs);
    dec_free(&d->alloc, (void **)&d->sub_modes);
    d->mi_sizes = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->skips = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->tx_sizes = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->y_modes = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->seg_ids = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->interp_filters = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->ref_frames = (int8_t *)dec_alloc(&d->alloc, mi_total * 2u);
    d->mvs = (struct vp9_mv *)dec_alloc(&d->alloc, mi_total * 2u * sizeof(struct vp9_mv));
    d->sub_mvs = (struct vp9_mv *)dec_alloc(&d->alloc, mi_total * 8u * sizeof(struct vp9_mv));
    d->sub_modes = (uint8_t *)dec_alloc(&d->alloc, mi_total * 4u);
    if (!d->mi_sizes || !d->skips || !d->tx_sizes || !d->y_modes ||
        !d->seg_ids || !d->interp_filters || !d->ref_frames || !d->mvs ||
        !d->sub_mvs || !d->sub_modes) {
      return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    d->mi_cap = (uint32_t)mi_total;
  }
  if (mi_total > d->prev_mi_cap) {
    dec_free_prev_bufs(d);
    d->prev_seg_ids = (uint8_t *)dec_alloc(&d->alloc, mi_total);
    d->prev_ref_frames = (int8_t *)dec_alloc(&d->alloc, mi_total * 2u);
    d->prev_mvs = (struct vp9_mv *)dec_alloc(&d->alloc, mi_total * 2u * sizeof(struct vp9_mv));
    if (!d->prev_seg_ids || !d->prev_ref_frames || !d->prev_mvs) {
      return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    d->prev_mi_cap = mi_total;
  }
  return CAPY_VIDEO_OK;
}

static inline int dec_clip_q(int v) {
  return (v < 0) ? 0 : ((v > 255) ? 255 : v);
}

static int dec_get_qindex(const struct vp9_uncompressed_header *uh, uint8_t seg) {
  if (vp9_dec_seg_active(uh, seg, VP9_SEG_LVL_ALT_Q)) {
    int q = (int)uh->seg_feature_data[seg][VP9_SEG_LVL_ALT_Q];
    return dec_clip_q(uh->seg_abs_or_delta ? q : (q + (int)uh->base_q_idx));
  }
  return (int)uh->base_q_idx;
}

static int32_t dec_read_coef(struct vp9_bool_dec *bd, int tok, int bd_bits) {
  int cat = vp9_extra_bits[tok][0];
  int num_extra = vp9_extra_bits[tok][1];
  int32_t coef = vp9_extra_bits[tok][2];
  int e, pad = (tok == 10 && bd_bits > 8) ? (bd_bits - 8) : 0;
  for (e = 0; e < pad; ++e) {
    coef += vp9_bool_read(bd, 255u) << (num_extra + pad - 1 - e);
  }
  for (e = 0; e < num_extra; ++e) {
    coef += vp9_bool_read(bd, vp9_cat_probs[cat][e]) << (num_extra - 1 - e);
  }
  return coef;
}

static int dec_read_token(struct vp9_bool_dec *bd, const uint8_t probs3[3]) {
  int i = 0, guard = 0;
  do {
    int node = i >> 1;
    uint8_t p = (node == 0) ? probs3[1] : vp9_pareto(node, probs3[2]);
    if (++guard > 32) { bd->error = 1; return 0; }
    i = vp9_token_tree[i + vp9_bool_read(bd, p)];
    if (bd->error) return 0;
  } while (i > 0);
  return -i;
}

static int dec_tokens(struct vp9_decoder *d, int plane, uint32_t st_x,
                      uint32_t st_y, int tx_sz, int tx_type) {
  int n0 = 4 << tx_sz;
  int seg_eob = n0 * n0;
  int pt = (plane > 0) ? 1 : 0;
  int is_i = d->cur_is_inter ? 1 : 0;
  uint32_t sx = (plane > 0) ? (uint32_t)d->uh.subsampling_x : 0u;
  uint32_t sy = (plane > 0) ? (uint32_t)d->uh.subsampling_y : 0u;
  uint32_t max_x4 = (d->mi_cols * 2u) >> sx, max_y4 = (d->mi_rows * 2u) >> sy;
  uint32_t x4 = st_x >> 2, y4 = st_y >> 2;
  int step = 1 << tx_sz, kind = (tx_type == VP9_ADST_DCT) ? 2 : ((tx_type == VP9_DCT_ADST) ? 1 : 0);
  const uint8_t *scan8 = (tx_sz == VP9_TX_4X4) ? vp9_scan_4x4[kind]
                         : ((tx_sz == VP9_TX_8X8) ? vp9_scan_8x8[kind] : 0);
  const uint16_t *scan16 = (tx_sz == VP9_TX_16X16) ? vp9_scan_16x16[kind]
                           : ((tx_sz == VP9_TX_32X32) ? vp9_scan_32x32 : 0);
  int check_eob = 1, c, i;

  vp9_dec_zero(d->dequant, (size_t)seg_eob * sizeof(d->dequant[0]));
  vp9_dec_zero(d->token_cache, (size_t)seg_eob);
  for (c = 0; c < seg_eob; ++c) {
    uint32_t pos = scan8 ? (uint32_t)scan8[c] : (uint32_t)scan16[c];
    uint32_t band = (tx_sz == VP9_TX_4X4) ? (uint32_t)vp9_coefband_4x4[c]
                                           : (uint32_t)vp9_coefband_8x8plus((uint32_t)c);
    uint32_t ctx;
    const uint8_t *probs3;
    int tok;
    if (c == 0) {
      uint32_t ab = 0u, lf = 0u;
      for (i = 0; i < step; ++i) {
        if (x4 + (uint32_t)i < max_x4) ab |= d->above_nz[plane][x4 + (uint32_t)i];
        if (y4 + (uint32_t)i < max_y4) lf |= d->left_nz[plane][y4 + (uint32_t)i];
      }
      ctx = ab + lf;
    } else {
      uint32_t row = pos >> (2 + tx_sz), col = pos & (uint32_t)(n0 - 1);
      uint32_t nb0, nb1;
      if (row > 0u && col > 0u) {
        uint32_t a = (row - 1u) * (uint32_t)n0 + col;
        uint32_t a2 = row * (uint32_t)n0 + col - 1u;
        if (tx_type == VP9_DCT_ADST) { nb0 = nb1 = a; }
        else if (tx_type == VP9_ADST_DCT) { nb0 = nb1 = a2; }
        else { nb0 = a; nb1 = a2; }
      } else if (row > 0u) {
        nb0 = nb1 = (row - 1u) * (uint32_t)n0 + col;
      } else {
        nb0 = nb1 = row * (uint32_t)n0 + col - 1u;
      }
      ctx = (1u + d->token_cache[nb0] + d->token_cache[nb1]) >> 1;
    }
    probs3 = d->cur_probs->coef_probs[tx_sz][pt][is_i][band][ctx];
    if (check_eob) {
      int more = vp9_bool_read(&d->bd, probs3[0]);
      if (vp9_bool_error(&d->bd)) return -1;
      if (d->do_counts) d->counts->more_coefs[tx_sz][pt][is_i][band][ctx][more & 1]++;
      if (!more) break;
    }
    tok = dec_read_token(&d->bd, probs3);
    if (vp9_bool_error(&d->bd)) return -1;
    if (d->do_counts) {
      int tmin = (tok < 2) ? tok : 2;
      d->counts->token[tx_sz][pt][is_i][band][ctx][tmin]++;
    }
    d->token_cache[pos] = vp9_energy_class[tok];
    if (tok == VP9_ZERO_TOKEN) {
      d->dequant[pos] = 0;
      check_eob = 0;
    } else {
      int32_t mag = dec_read_coef(&d->bd, tok, (int)d->uh.bit_depth);
      int sign = vp9_bool_read_bit(&d->bd);
      if (vp9_bool_error(&d->bd)) return -1;
      d->dequant[pos] = sign ? -mag : mag;
      check_eob = 1;
    }
  }
  d->cur_eob_total += (c > 0);
  return (c > 0) ? 1 : 0;
}

static int dec_block(struct vp9_decoder *d, uint32_t r, uint32_t c,
                     uint8_t subsize) {
  int rc = vp9_dec_read_mode_info(d, r, c, subsize);
  int plane, base_bsize, bd = (int)d->uh.bit_depth, bd_idx = (bd == 12) ? 2 : ((bd == 10) ? 1 : 0);
  uint32_t y, x;
  if (rc != CAPY_VIDEO_OK) return rc;

  d->cur_eob_total = 0;
  base_bsize = (subsize < VP9_BLOCK_8X8) ? VP9_BLOCK_8X8 : (int)subsize;
  for (plane = 0; plane < 3; ++plane) {
    uint32_t sx = (plane > 0) ? (uint32_t)d->uh.subsampling_x : 0u;
    uint32_t sy = (plane > 0) ? (uint32_t)d->uh.subsampling_y : 0u;
    uint32_t base_x = (c * 8u) >> sx, base_y = (r * 8u) >> sy;
    uint32_t maxx = (d->mi_cols * 8u) >> sx, maxy = (d->mi_rows * 8u) >> sy;
    uint32_t stride = (plane == 0) ? d->stride_y : d->stride_uv;
    uint32_t n4w = (uint32_t)vp9_num_4x4_w[base_bsize] >> sx;
    uint32_t n4h = (uint32_t)vp9_num_4x4_h[base_bsize] >> sy;
    int tx_p, step, q_idx, dc_q, ac_q, dq_denom, block_idx = 0;
    uint32_t by, bx;

    if (plane > 0) {
      uint32_t n4min = (n4w < n4h) ? n4w : n4h;
      int uvm = (n4min >= 8u) ? 3 : ((n4min >= 4u) ? 2 : ((n4min >= 2u) ? 1 : 0));
      tx_p = (subsize < VP9_BLOCK_8X8) ? 0 : ((d->cur_tx_sz < uvm) ? d->cur_tx_sz : uvm);
    } else {
      tx_p = d->cur_tx_sz;
    }
    if (d->cur_is_inter) {
      uint32_t bw = (subsize < VP9_BLOCK_8X8) ? 4u : (n4w * 4u);
      uint32_t bh = (subsize < VP9_BLOCK_8X8) ? 4u : (n4h * 4u);
      uint32_t ny = (subsize < VP9_BLOCK_8X8) ? n4h : 1u;
      uint32_t nx = (subsize < VP9_BLOCK_8X8) ? n4w : 1u;
      for (by = 0u; by < ny; ++by) {
        for (bx = 0u; bx < nx; ++bx) {
          int bidx = (subsize < VP9_BLOCK_8X8) ? (int)(by * n4w + bx) : 0;
          if (bd > 8) {
            rc = vp9_inter_predict_block_hbd(
                plane, d->uh.subsampling_x, d->uh.subsampling_y, bd,
                d->width, d->height, r, c, subsize,
                base_x + 4u * bx, base_y + 4u * by, bw, bh, bidx,
                d->cur_ref, d->uh.ref_frame_idx, d->refs,
                d->cur_block_mvs[0], d->cur_block_mvs[1], (int)d->cur_interp,
                d->planes16[plane], stride, d->inter_scratch16,
                d->pred0_scratch16, d->pred1_scratch16);
          } else {
            rc = vp9_inter_predict_block_ss(
                plane, d->uh.subsampling_x, d->uh.subsampling_y,
                d->width, d->height, r, c, subsize,
                base_x + 4u * bx, base_y + 4u * by, bw, bh, bidx,
                d->cur_ref, d->uh.ref_frame_idx, d->refs,
                d->cur_block_mvs[0], d->cur_block_mvs[1], (int)d->cur_interp,
                d->planes[plane], stride, d->inter_scratch,
                d->pred0_scratch, d->pred1_scratch);
          }
          if (rc != CAPY_VIDEO_OK) return rc;
        }
      }
    }

    step = 1 << tx_p;
    q_idx = dec_get_qindex(&d->uh, d->cur_seg);
    dc_q = (int)vp9_dc_qlookup[bd_idx][dec_clip_q(q_idx + (int)(plane ? d->uh.delta_q_uv_dc : d->uh.delta_q_y_dc))];
    ac_q = (int)vp9_ac_qlookup[bd_idx][dec_clip_q(q_idx + (int)(plane ? d->uh.delta_q_uv_ac : 0))];
    dq_denom = (tx_p == VP9_TX_32X32) ? 2 : 1;

    for (by = 0u; by < n4h; by += (uint32_t)step) {
      for (bx = 0u; bx < n4w; bx += (uint32_t)step) {
        uint32_t st_x = base_x + 4u * bx, st_y = base_y + 4u * by, k;
        uint8_t nonzero = 0u;
        if (st_x < maxx && st_y < maxy) {
          int mode = (plane > 0) ? (int)d->cur_uv_mode
                     : ((subsize < VP9_BLOCK_8X8) ? (int)d->cur_block_sub[block_idx] : (int)d->cur_y_mode);
          int tx_type = (plane > 0 || tx_p == VP9_TX_32X32 ||
                         d->cur_is_inter ||
                         (tx_p == VP9_TX_4X4 && d->uh.lossless))
                            ? VP9_DCT_DCT : (int)vp9_mode2txfm_map[mode];
          if (!d->cur_is_inter) {
            if (bd > 8) {
              vp9_intra_predict_hbd(mode, tx_p, d->cur_avail_l || bx > 0u,
                                    d->cur_avail_u || by > 0u,
                                    (bx + (uint32_t)step) < n4w, bd,
                                    d->planes16[plane], stride, st_x, st_y,
                                    maxx - 1u, maxy - 1u);
            } else {
              vp9_intra_predict_8bit(mode, tx_p, d->cur_avail_l || bx > 0u,
                                     d->cur_avail_u || by > 0u,
                                     (bx + (uint32_t)step) < n4w,
                                     d->planes[plane], stride, st_x, st_y,
                                     maxx - 1u, maxy - 1u);
            }
          }
          if (!d->cur_skip) {
            int nz = dec_tokens(d, plane, st_x, st_y, tx_p, tx_type);
            if (nz < 0) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            nonzero = (uint8_t)nz;
            if (nonzero) {
              uint32_t cnt = (uint32_t)(16 << (tx_p << 1));
              d->dequant[0] = (int32_t)(((int64_t)d->dequant[0] * dc_q) / dq_denom);
              for (k = 1u; k < cnt; ++k) {
                if (d->dequant[k] != 0) {
                  d->dequant[k] = (int32_t)(((int64_t)d->dequant[k] * ac_q) / dq_denom);
                }
              }
              if (bd > 8) {
                vp9_itxfm_2d_add_hbd(tx_p, tx_type, d->uh.lossless, bd,
                                     d->dequant,
                                     d->planes16[plane] + st_y * stride + st_x, stride);
              } else {
                vp9_itxfm_2d_add_8bit(tx_p, tx_type, d->uh.lossless, d->dequant,
                                      d->planes[plane] + st_y * stride + st_x, stride);
              }
            }
          }
        }
        for (k = 0u; k < (uint32_t)step; ++k) {
          d->above_nz[plane][(st_x >> 2) + k] = nonzero;
          d->left_nz[plane][(st_y >> 2) + k] = nonzero;
        }
        block_idx++;
      }
    }
  }
  if (d->cur_is_inter && subsize >= VP9_BLOCK_8X8 && d->cur_eob_total == 0) {
    d->cur_skip = 1;
  }
  for (y = 0u; y < vp9_num_8x8_h[subsize]; ++y) {
    if (r + y >= d->mi_rows) break;
    for (x = 0u; x < vp9_num_8x8_w[subsize]; ++x) {
      size_t mi;
      int rl, b;
      if (c + x >= d->mi_cols) break;
      mi = (size_t)(r + y) * d->mi_cols + (c + x);
      d->skips[mi] = (uint8_t)d->cur_skip;
      d->tx_sizes[mi] = (uint8_t)d->cur_tx_sz;
      d->mi_sizes[mi] = subsize;
      d->y_modes[mi] = d->cur_y_mode;
      d->seg_ids[mi] = d->cur_seg;
      d->ref_frames[mi * 2u] = d->cur_ref[0];
      d->ref_frames[mi * 2u + 1u] = d->cur_ref[1];
      if (d->cur_is_inter) {
        d->interp_filters[mi] = d->cur_interp;
        for (rl = 0; rl < 2; ++rl) {
          d->mvs[mi * 2u + (size_t)rl] = d->cur_block_mvs[rl][3];
          for (b = 0; b < 4; ++b) {
            d->sub_mvs[(mi * 2u + (size_t)rl) * 4u + (size_t)b] = d->cur_block_mvs[rl][b];
          }
        }
      } else {
        for (b = 0; b < 4; ++b) d->sub_modes[mi * 4u + (size_t)b] = d->cur_block_sub[b];
      }
    }
  }
  return CAPY_VIDEO_OK;
}

static int dec_partition(struct vp9_decoder *d, uint32_t r, uint32_t c,
                         uint8_t bsize) {
  uint32_t num8x8, half, bsl, boffset, i;
  int has_rows, has_cols, part, rc;
  uint8_t ab = 0u, lf = 0u, subsize;
  const uint8_t *ptbl;

  if (r >= d->mi_rows || c >= d->mi_cols) return CAPY_VIDEO_OK;
  num8x8 = vp9_num_8x8_w[bsize];
  half = num8x8 >> 1;
  has_rows = (r + half) < d->mi_rows;
  has_cols = (c + half) < d->mi_cols;
  bsl = vp9_mi_width_log2[bsize];
  boffset = 3u - bsl;
  for (i = 0u; i < num8x8; ++i) {
    ab |= d->above_part[c + i];
    lf |= d->left_part[r + i];
  }
  {
    int ctx = (int)bsl * 4 + (((lf & (1u << boffset)) != 0u) ? 2 : 0) +
              (((ab & (1u << boffset)) != 0u) ? 1 : 0);
    ptbl = d->frame_is_intra ? vp9_kf_partition_probs[ctx]
                             : d->cur_probs->partition_probs[ctx];
    if (has_rows && has_cols) {
      part = vp9_bool_read_tree(&d->bd, vp9_partition_tree, ptbl, 0);
      if (d->do_counts && !vp9_bool_error(&d->bd)) d->counts->partition[ctx][part]++;
    } else if (has_cols) {
      part = vp9_bool_read(&d->bd, ptbl[1]) ? VP9_PARTITION_SPLIT : VP9_PARTITION_HORZ;
      if (d->do_counts && !vp9_bool_error(&d->bd)) d->counts->partition[ctx][part]++;
    } else if (has_rows) {
      part = vp9_bool_read(&d->bd, ptbl[2]) ? VP9_PARTITION_SPLIT : VP9_PARTITION_VERT;
      if (d->do_counts && !vp9_bool_error(&d->bd)) d->counts->partition[ctx][part]++;
    } else {
      part = VP9_PARTITION_SPLIT;
      if (d->do_counts) d->counts->partition[ctx][part]++;
    }
  }
  if (vp9_bool_error(&d->bd)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  subsize = vp9_subsize_lookup[part][bsize];
  if (subsize >= VP9_BLOCK_INVALID) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  if (subsize < VP9_BLOCK_8X8 || part == VP9_PARTITION_NONE) {
    rc = dec_block(d, r, c, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
  } else if (part == VP9_PARTITION_HORZ) {
    if ((rc = dec_block(d, r, c, subsize)) != CAPY_VIDEO_OK) return rc;
    if (has_rows && (rc = dec_block(d, r + half, c, subsize)) != CAPY_VIDEO_OK) return rc;
  } else if (part == VP9_PARTITION_VERT) {
    if ((rc = dec_block(d, r, c, subsize)) != CAPY_VIDEO_OK) return rc;
    if (has_cols && (rc = dec_block(d, r, c + half, subsize)) != CAPY_VIDEO_OK) return rc;
  } else {
    if ((rc = dec_partition(d, r, c, subsize)) != CAPY_VIDEO_OK) return rc;
    if ((rc = dec_partition(d, r, c + half, subsize)) != CAPY_VIDEO_OK) return rc;
    if ((rc = dec_partition(d, r + half, c, subsize)) != CAPY_VIDEO_OK) return rc;
    if ((rc = dec_partition(d, r + half, c + half, subsize)) != CAPY_VIDEO_OK) return rc;
  }
  if (bsize == VP9_BLOCK_8X8 || part != VP9_PARTITION_SPLIT) {
    uint8_t av = (uint8_t)(15u >> vp9_b_width_log2[subsize]);
    uint8_t lv = (uint8_t)(15u >> vp9_b_height_log2[subsize]);
    for (i = 0u; i < num8x8; ++i) {
      d->above_part[c + i] = av;
      d->left_part[r + i] = lv;
    }
  }
  return CAPY_VIDEO_OK;
}

static int dec_emit_planes(const struct capy_image_allocator *alloc,
                           uint32_t w, uint32_t h, uint32_t sy, uint32_t suv,
                           uint32_t ph_y, uint32_t ph_uv,
                           uint8_t bd, uint8_t sub_x, uint8_t sub_y,
                           const void *y, const void *u, const void *v,
                           struct vp9_kf_frame *out) {
  size_t bpp = (bd > 8u) ? 2u : 1u;
  size_t yb = (size_t)sy * (size_t)ph_y * bpp;
  size_t uvb = (size_t)suv * (size_t)ph_uv * bpp;
  void *oy = dec_alloc(alloc, yb);
  void *ou = dec_alloc(alloc, uvb);
  void *ov = dec_alloc(alloc, uvb);
  if (!oy || !ou || !ov) {
    dec_free(alloc, &oy); dec_free(alloc, &ou); dec_free(alloc, &ov);
    return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  }
  vp9_dec_copy(oy, y, yb); vp9_dec_copy(ou, u, uvb); vp9_dec_copy(ov, v, uvb);
  vp9_dec_zero(out, sizeof(*out));
  out->width = w; out->height = h;
  out->stride_y = sy; out->stride_uv = suv;
  out->bit_depth = bd; out->subsampling_x = sub_x; out->subsampling_y = sub_y;
  if (bd > 8u) {
    out->y16 = (uint16_t *)oy; out->u16 = (uint16_t *)ou; out->v16 = (uint16_t *)ov;
  } else {
    out->y = (uint8_t *)oy; out->u = (uint8_t *)ou; out->v = (uint8_t *)ov;
  }
  out->allocator = *alloc;
  return CAPY_VIDEO_OK;
}

static int dec_decode_one_frame(struct vp9_decoder *d, const uint8_t *data,
                                size_t len, struct vp9_kf_frame *out_frame,
                                int *out_has_frame) {
  struct vp9_uncompressed_header uh;
  uint32_t tile_cols, tile_rows, tr, tc_idx, r, c;
  size_t tile_off, tile_rem, mi_total;
  int rc, i;

  *out_has_frame = 0;
  rc = vp9_parse_uncompressed_header_ex(data, len, &d->hst, &uh);
  if (rc != CAPY_VIDEO_OK) return rc;
  d->uh = uh;

  if (uh.show_existing_frame) {
    uint8_t idx = uh.frame_to_show_map_idx & 7u;
    const struct vp9_ref_buf *rb = &d->refs[idx];
    uint32_t sb_h = (rb->height + 63u) >> 6;
    if (!rb->valid) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    rc = dec_emit_planes(&d->alloc, rb->width, rb->height,
                         rb->stride_y, rb->stride_uv,
                         sb_h * 64u, sb_h * (64u >> rb->subsampling_y),
                         rb->bit_depth ? rb->bit_depth : 8u,
                         rb->subsampling_x, rb->subsampling_y,
                         rb->bit_depth > 8u ? (const void *)rb->y16 : (const void *)rb->y,
                         rb->bit_depth > 8u ? (const void *)rb->u16 : (const void *)rb->u,
                         rb->bit_depth > 8u ? (const void *)rb->v16 : (const void *)rb->v,
                         out_frame);
    if (rc == CAPY_VIDEO_OK) *out_has_frame = 1;
    return rc;
  }

  if (uh.color_space == VP9_CS_RGB ||
      !((uh.profile == 0u && uh.bit_depth == 8u && uh.subsampling_x == 1u && uh.subsampling_y == 1u) ||
        (uh.profile == 1u && uh.bit_depth == 8u && !(uh.subsampling_x == 1u && uh.subsampling_y == 1u)) ||
        (uh.profile == 2u && (uh.bit_depth == 10u || uh.bit_depth == 12u) && uh.subsampling_x == 1u && uh.subsampling_y == 1u) ||
        (uh.profile == 3u && (uh.bit_depth == 10u || uh.bit_depth == 12u) && !(uh.subsampling_x == 1u && uh.subsampling_y == 1u)))) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  if (uh.width == 0u || uh.height == 0u ||
      uh.width > d->max_width || uh.height > d->max_height) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }
  if (uh.tile_cols_log2 > 6u || uh.tile_rows_log2 > 2u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  if (uh.compressed_header_size == 0u) return CAPY_VIDEO_OK;

  d->frame_is_intra = (uh.is_keyframe || uh.intra_only) ? 1 : 0;
  d->width = uh.width;
  d->height = uh.height;
  d->mi_cols = uh.mi_cols;
  d->mi_rows = uh.mi_rows;
  d->sb64_cols = uh.sb64_cols;
  d->sb64_rows = uh.sb64_rows;
  d->stride_y = d->sb64_cols * 64u; d->plane_h_y = d->sb64_rows * 64u;
  d->stride_uv = d->sb64_cols * (64u >> uh.subsampling_x); d->plane_h_uv = d->sb64_rows * (64u >> uh.subsampling_y);

  rc = dec_ensure_buffers(d);
  if (rc != CAPY_VIDEO_OK) return rc;
  mi_total = (size_t)d->mi_cols * (size_t)d->mi_rows;
  if (!d->has_decoded_frame || d->last_w != d->width || d->last_h != d->height ||
      d->hst.setup_past_indep) {
    if (!d->has_decoded_frame || d->last_w != d->width || d->last_h != d->height) {
      vp9_dec_zero(d->prev_seg_ids, mi_total);
      d->use_prev_frame_mvs = 0;
    } else {
      d->use_prev_frame_mvs = (d->last_show_frame && !uh.error_resilient_mode &&
                               !d->frame_is_intra &&
                               d->prev_mi_cols == d->mi_cols &&
                               d->prev_mi_rows == d->mi_rows) ? 1 : 0;
    }
    if (d->hst.setup_past_indep) vp9_dec_zero(d->prev_seg_ids, mi_total);
  } else {
    d->use_prev_frame_mvs = (d->last_show_frame && !uh.error_resilient_mode &&
                             !d->frame_is_intra &&
                             d->prev_mi_cols == d->mi_cols &&
                             d->prev_mi_rows == d->mi_rows) ? 1 : 0;
  }

  /* setup_past_independence context resets (§6.2 lines 1640-1651) */
  if (d->hst.setup_past_indep) {
    vp9_probs_load_defaults(d->cur_probs);
    if (uh.is_keyframe || uh.error_resilient_mode || d->hst.saved_reset_ctx == 3u) {
      for (i = 0; i < 4; ++i) d->ctx_probs[i] = *d->cur_probs;
    } else if (d->hst.saved_reset_ctx == 2u) {
      d->ctx_probs[d->hst.raw_frame_context_idx & 3u] = *d->cur_probs;
    }
  }
  *d->cur_probs = d->ctx_probs[uh.frame_context_idx & 3u];
  d->do_counts = (!uh.error_resilient_mode && !uh.frame_parallel_decoding_mode) ? 1 : 0;
  if (d->do_counts) vp9_probs_clear_counts(d->counts);

  rc = vp9_parse_compressed_header_ex(data, len, &uh, d->cur_probs,
                                      &d->tx_mode, &d->ref_mode,
                                      &d->comp_fixed_ref, d->comp_var_ref);
  if (rc != CAPY_VIDEO_OK) return rc;

  for (i = 0; i < 3; ++i) vp9_dec_zero(d->above_nz[i], (size_t)d->sb64_cols * 16u);
  vp9_dec_zero(d->above_part, (size_t)d->sb64_cols * 8u);
  vp9_dec_zero(d->above_seg_pred, (size_t)d->sb64_cols * 8u);

  tile_cols = 1u << uh.tile_cols_log2;
  tile_rows = 1u << uh.tile_rows_log2;
  tile_off = uh.tile_data_offset;
  tile_rem = uh.tile_data_size;
  for (tr = 0u; tr < tile_rows; ++tr) {
    for (tc_idx = 0u; tc_idx < tile_cols; ++tc_idx) {
      int last_tile = (tr + 1u == tile_rows) && (tc_idx + 1u == tile_cols);
      size_t tsz;
      if (last_tile) {
        tsz = tile_rem;
      } else {
        if (tile_rem < 4u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
        tsz = ((size_t)data[tile_off] << 24) | ((size_t)data[tile_off + 1u] << 16) |
              ((size_t)data[tile_off + 2u] << 8) | (size_t)data[tile_off + 3u];
        tile_off += 4u;
        tile_rem -= 4u;
        if (tsz > tile_rem) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      }
      d->mi_row_start = ((tr * d->sb64_rows) >> uh.tile_rows_log2) << 3;
      d->mi_row_end = (((tr + 1u) * d->sb64_rows) >> uh.tile_rows_log2) << 3;
      d->mi_col_start = ((tc_idx * d->sb64_cols) >> uh.tile_cols_log2) << 3;
      d->mi_col_end = (((tc_idx + 1u) * d->sb64_cols) >> uh.tile_cols_log2) << 3;
      if (d->mi_row_start > d->mi_rows) d->mi_row_start = d->mi_rows;
      if (d->mi_row_end > d->mi_rows) d->mi_row_end = d->mi_rows;
      if (d->mi_col_start > d->mi_cols) d->mi_col_start = d->mi_cols;
      if (d->mi_col_end > d->mi_cols) d->mi_col_end = d->mi_cols;
      if (d->mi_row_start < d->mi_row_end && d->mi_col_start < d->mi_col_end) {
        if (vp9_bool_init(&d->bd, data + tile_off, tsz) != 0) {
          return CAPY_VIDEO_ERR_TRUNCATED_DATA;
        }
        if (vp9_bool_check_marker(&d->bd) != 0) {
          return CAPY_VIDEO_ERR_CORRUPT_DATA;
        }
        for (r = d->mi_row_start; r < d->mi_row_end; r += 8u) {
          for (i = 0; i < 3; ++i) vp9_dec_zero(d->left_nz[i], (size_t)d->sb64_rows * 16u);
          vp9_dec_zero(d->left_part, (size_t)d->sb64_rows * 8u);
          vp9_dec_zero(d->left_seg_pred, (size_t)d->sb64_rows * 8u);
          for (c = d->mi_col_start; c < d->mi_col_end; c += 8u) {
            rc = dec_partition(d, r, c, VP9_BLOCK_64X64);
            if (rc != CAPY_VIDEO_OK) return rc;
          }
        }
      }
      tile_off += tsz;
      tile_rem -= tsz;
    }
  }

  /* refresh_probs (§6.1.2) */
  if (d->do_counts) {
    uint8_t cidx = uh.frame_context_idx & 3u;
    vp9_probs_copy_main(d->cur_probs, &d->ctx_probs[cidx]);
    vp9_probs_adapt_coef(d->cur_probs, d->counts, d->frame_is_intra,
                         d->last_was_keyframe);
    if (!d->frame_is_intra) {
      vp9_probs_copy_tx_skip(d->cur_probs, &d->ctx_probs[cidx]);
      vp9_probs_adapt_noncoef(d->cur_probs, d->counts, (int)uh.interp_filter,
                              (int)d->tx_mode, uh.allow_high_precision_mv);
    }
  }
  if (uh.refresh_frame_context) {
    d->ctx_probs[uh.frame_context_idx & 3u] = *d->cur_probs;
  }

  /* In-loop deblocking (§8.8) */
  if (uh.loop_filter_level > 0u) {
    if (uh.bit_depth > 8u) {
      struct vp9_lf_hbd_input lfh = {
        &uh, d->mi_cols, d->mi_rows, d->stride_y, d->stride_uv,
        uh.subsampling_x, uh.subsampling_y, (int)uh.bit_depth,
        { d->planes16[0], d->planes16[1], d->planes16[2] },
        d->mi_sizes, d->tx_sizes, d->skips, d->y_modes, d->seg_ids,
        (const uint8_t *)d->ref_frames, uh.loop_filter_ref_deltas,
        uh.loop_filter_mode_deltas
      };
      vp9_loop_filter_frame_hbd(&lfh);
    } else {
      struct vp9_lf_input lfi = {
        &uh, d->mi_cols, d->mi_rows, d->stride_y, d->stride_uv,
        { d->planes[0], d->planes[1], d->planes[2] },
        d->mi_sizes, d->tx_sizes, d->skips, d->y_modes, d->seg_ids,
        (const uint8_t *)d->ref_frames, uh.loop_filter_ref_deltas,
        uh.loop_filter_mode_deltas
      };
      vp9_loop_filter_frame_8bit_ss(&lfi, uh.subsampling_x, uh.subsampling_y);
    }
  }

  /* Emit visible frame copy before refreshing reference slots. */
  if (uh.show_frame) {
    rc = dec_emit_planes(&d->alloc, d->width, d->height, d->stride_y,
                         d->stride_uv, d->plane_h_y, d->plane_h_uv,
                         uh.bit_depth, uh.subsampling_x, uh.subsampling_y,
                         uh.bit_depth > 8u ? (const void *)d->planes16[0] : (const void *)d->planes[0],
                         uh.bit_depth > 8u ? (const void *)d->planes16[1] : (const void *)d->planes[1],
                         uh.bit_depth > 8u ? (const void *)d->planes16[2] : (const void *)d->planes[2],
                         out_frame);
    if (rc != CAPY_VIDEO_OK) return rc;
    *out_has_frame = 1;
  }

  /* Update reference frame slots (§8.10) */
  for (i = 0; i < (int)VP9_NUM_REF_FRAMES; ++i) {
    if ((uh.refresh_frame_flags >> i) & 1u) {
      int is10 = (uh.bit_depth > 8u);
      size_t yb = (size_t)d->stride_y * (size_t)d->plane_h_y * (is10 ? 2u : 1u);
      size_t uvb = (size_t)d->stride_uv * (size_t)d->plane_h_uv * (is10 ? 2u : 1u);
      if (d->refs[i].width != d->width || d->refs[i].height != d->height ||
          d->refs[i].stride_y != d->stride_y || d->refs[i].bit_depth != uh.bit_depth ||
          d->refs[i].subsampling_x != uh.subsampling_x ||
          d->refs[i].subsampling_y != uh.subsampling_y ||
          (is10 ? !d->refs[i].y16 : !d->refs[i].y)) {
        dec_free_ref_slot(d, i);
        if (is10) {
          d->refs[i].y16 = (uint16_t *)dec_alloc(&d->alloc, yb);
          d->refs[i].u16 = (uint16_t *)dec_alloc(&d->alloc, uvb);
          d->refs[i].v16 = (uint16_t *)dec_alloc(&d->alloc, uvb);
        } else {
          d->refs[i].y = (uint8_t *)dec_alloc(&d->alloc, yb);
          d->refs[i].u = (uint8_t *)dec_alloc(&d->alloc, uvb);
          d->refs[i].v = (uint8_t *)dec_alloc(&d->alloc, uvb);
        }
        if (is10 ? (!d->refs[i].y16 || !d->refs[i].u16 || !d->refs[i].v16)
                 : (!d->refs[i].y || !d->refs[i].u || !d->refs[i].v)) {
          dec_free_ref_slot(d, i);
          if (*out_has_frame) { vp9_kf_frame_free(out_frame); *out_has_frame = 0; }
          return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
        }
      }
      if (is10) {
        vp9_dec_copy(d->refs[i].y16, d->planes16[0], yb);
        vp9_dec_copy(d->refs[i].u16, d->planes16[1], uvb);
        vp9_dec_copy(d->refs[i].v16, d->planes16[2], uvb);
      } else {
        vp9_dec_copy(d->refs[i].y, d->planes[0], yb);
        vp9_dec_copy(d->refs[i].u, d->planes[1], uvb);
        vp9_dec_copy(d->refs[i].v, d->planes[2], uvb);
      }
      d->refs[i].valid = 1;
      d->refs[i].width = d->width; d->refs[i].height = d->height;
      d->refs[i].stride_y = d->stride_y; d->refs[i].stride_uv = d->stride_uv;
      d->refs[i].bit_depth = uh.bit_depth;
      d->refs[i].subsampling_x = uh.subsampling_x;
      d->refs[i].subsampling_y = uh.subsampling_y;
      d->hst.ref_w[i] = d->width; d->hst.ref_h[i] = d->height;
    }
  }

  /* Spec §7.4.17 step 3: only update PrevSegmentIds when seg map updated. */
  if (uh.seg_enabled && uh.seg_update_map) {
    vp9_dec_copy(d->prev_seg_ids, d->seg_ids, mi_total);
  }
  vp9_dec_copy(d->prev_ref_frames, d->ref_frames, mi_total * 2u);
  vp9_dec_copy(d->prev_mvs, d->mvs, mi_total * 2u * sizeof(struct vp9_mv));
  d->prev_mi_cols = d->mi_cols; d->prev_mi_rows = d->mi_rows;
  d->has_decoded_frame = 1; d->last_was_keyframe = uh.is_keyframe ? 1 : 0;
  d->last_show_frame = uh.show_frame ? 1 : 0;
  d->last_w = d->width; d->last_h = d->height;
  return CAPY_VIDEO_OK;
}

int vp9_decoder_decode_packet(struct vp9_decoder *dec,
                              const uint8_t *data, size_t len,
                              struct vp9_kf_frame *out_frame,
                              int *out_has_frame) {
  struct vp9_superframe_info sf;
  uint32_t i;
  int rc;
  if (!dec || !data || !len || !out_frame || !out_has_frame) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  vp9_dec_zero(out_frame, sizeof(*out_frame));
  *out_has_frame = 0;
  rc = vp9_parse_superframe_index(data, len, &sf);
  if (rc != CAPY_VIDEO_OK) return rc;
  for (i = 0u; i < sf.frame_count; ++i) {
    struct vp9_kf_frame tmp;
    int got = 0;
    vp9_dec_zero(&tmp, sizeof(tmp));
    rc = dec_decode_one_frame(dec, data + sf.offsets[i], sf.sizes[i], &tmp, &got);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (got) {
      if (*out_has_frame) vp9_kf_frame_free(out_frame);
      *out_frame = tmp;
      *out_has_frame = 1;
    }
  }
  return CAPY_VIDEO_OK;
}

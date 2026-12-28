/*
 * src/video/vp9_tile.c — Pure C11 freestanding VP9 Profile 0 keyframe tile,
 * superblock, partition, mode, token, and YUV420p reconstruction decoder
 * (VP9 Bitstream & Decoding Process Specification v0.6 §6.4, §8.6, §9.3).
 */
#include "vp9_tile.h"
#include "capy_video.h"
#include "vp9_bool.h"
#include "vp9_header.h"
#include "vp9_intra.h"
#include "vp9_probs.h"
#include "vp9_txfm.h"

struct vp9_tile_ctx {
  const struct vp9_uncompressed_header *uh;
  struct vp9_compressed_header ch;
  struct vp9_bool_dec bd;
  struct capy_image_allocator alloc;

  uint32_t mi_cols, mi_rows, sb64_cols, sb64_rows;
  uint32_t stride_y, stride_uv, plane_h_y, plane_h_uv;
  uint32_t mi_col_start, mi_col_end, mi_row_start, mi_row_end;

  uint8_t *planes[3];
  uint8_t *above_nz[3];
  uint8_t *left_nz[3];
  uint8_t *above_part;
  uint8_t *left_part;
  uint8_t *skips;
  uint8_t *tx_sizes;
  uint8_t *sub_modes; /* 4 bytes per MI cell */

  int32_t dequant[1024];
  uint8_t token_cache[1024];

  /* Active block state */
  uint32_t cur_r, cur_c;
  uint8_t cur_subsize;
  int cur_avail_u, cur_avail_l;
  uint8_t cur_seg;
  int cur_skip;
  int cur_tx_sz;
  uint8_t cur_y_mode;
  uint8_t cur_uv_mode;
  uint8_t cur_block_sub[4];
};

static void vp9_memzero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

static inline int vp9_clip_q(int v) {
  if (v < 0) return 0;
  if (v > 255) return 255;
  return v;
}

static inline uint32_t vp9_get_tile_offset(uint32_t tile_num, uint32_t mis,
                                           uint32_t log2_sz) {
  uint32_t sbs = (mis + 7u) >> 3;
  uint32_t off = ((tile_num * sbs) >> log2_sz) << 3;
  return (off < mis) ? off : mis;
}

static int vp9_seg_active(const struct vp9_uncompressed_header *uh,
                          uint8_t seg, int feat) {
  return uh->seg_enabled && uh->seg_feature_enabled[seg][feat];
}

static int vp9_get_qindex(const struct vp9_uncompressed_header *uh, uint8_t seg) {
  if (vp9_seg_active(uh, seg, VP9_SEG_LVL_ALT_Q)) {
    int d = (int)uh->seg_feature_data[seg][VP9_SEG_LVL_ALT_Q];
    if (!uh->seg_abs_or_delta) d += (int)uh->base_q_idx;
    return vp9_clip_q(d);
  }
  return (int)uh->base_q_idx;
}

static int32_t vp9_read_coef(struct vp9_bool_dec *bd, int tok) {
  int cat = vp9_extra_bits[tok][0];
  int num_extra = vp9_extra_bits[tok][1];
  int32_t coef = vp9_extra_bits[tok][2];
  int e;
  for (e = 0; e < num_extra; ++e) {
    int bit = vp9_bool_read(bd, vp9_cat_probs[cat][e]);
    coef += bit << (num_extra - 1 - e);
  }
  return coef;
}

static int vp9_read_token(struct vp9_bool_dec *bd, const uint8_t probs3[3]) {
  int i = 0;
  int guard = 0;
  do {
    int node = i >> 1;
    uint8_t p = (node == 0) ? probs3[1] : vp9_pareto(node, probs3[2]);
    if (++guard > 32) {
      bd->error = 1;
      return 0;
    }
    i = vp9_token_tree[i + vp9_bool_read(bd, p)];
    if (bd->error) return 0;
  } while (i > 0);
  return -i;
}

static int vp9_get_plane_bsize_420(int bsize, int plane) {
  static const uint8_t k_uv_420[13] = {
    VP9_BLOCK_INVALID, VP9_BLOCK_INVALID, VP9_BLOCK_INVALID,
    VP9_BLOCK_4X4, VP9_BLOCK_4X8, VP9_BLOCK_8X4,
    VP9_BLOCK_8X8, VP9_BLOCK_8X16, VP9_BLOCK_16X8,
    VP9_BLOCK_16X16, VP9_BLOCK_16X32, VP9_BLOCK_32X16,
    VP9_BLOCK_32X32
  };
  if (plane == 0) return bsize;
  if (bsize < 0 || bsize >= 13) return VP9_BLOCK_INVALID;
  return (int)k_uv_420[bsize];
}

static const uint8_t *vp9_get_scan_u8(int tx_sz, int tx_type) {
  int kind = 0;
  if (tx_type == VP9_ADST_DCT) kind = 2;
  else if (tx_type == VP9_DCT_ADST) kind = 1;
  return (tx_sz == VP9_TX_4X4) ? vp9_scan_4x4[kind] : vp9_scan_8x8[kind];
}

static const uint16_t *vp9_get_scan_u16(int tx_sz, int tx_type) {
  int kind = 0;
  if (tx_sz == VP9_TX_32X32) return vp9_scan_32x32;
  if (tx_type == VP9_ADST_DCT) kind = 2;
  else if (tx_type == VP9_DCT_ADST) kind = 1;
  return vp9_scan_16x16[kind];
}

static int vp9_decode_tokens(struct vp9_tile_ctx *tc, int plane,
                             uint32_t start_x, uint32_t start_y,
                             int tx_sz, int tx_type) {
  int n0 = 4 << tx_sz;
  int seg_eob = n0 * n0;
  int pt = (plane > 0) ? 1 : 0;
  uint32_t sx = (plane > 0) ? 1u : 0u;
  uint32_t sy = (plane > 0) ? 1u : 0u;
  uint32_t max_x4 = (tc->mi_cols * 2u) >> sx;
  uint32_t max_y4 = (tc->mi_rows * 2u) >> sy;
  uint32_t x4 = start_x >> 2;
  uint32_t y4 = start_y >> 2;
  int step = 1 << tx_sz;
  const uint8_t *scan8 = (tx_sz <= VP9_TX_8X8) ? vp9_get_scan_u8(tx_sz, tx_type) : 0;
  const uint16_t *scan16 = (tx_sz >= VP9_TX_16X16) ? vp9_get_scan_u16(tx_sz, tx_type) : 0;
  int check_eob = 1;
  int c, i;

  vp9_memzero(tc->dequant, (size_t)seg_eob * sizeof(tc->dequant[0]));
  vp9_memzero(tc->token_cache, (size_t)seg_eob);

  for (c = 0; c < seg_eob; ++c) {
    uint32_t pos = scan8 ? (uint32_t)scan8[c] : (uint32_t)scan16[c];
    uint32_t band = (tx_sz == VP9_TX_4X4)
                        ? (uint32_t)vp9_coefband_4x4[c]
                        : (uint32_t)vp9_coefband_8x8plus((uint32_t)c);
    uint32_t ctx;
    const uint8_t *probs3;
    int tok;

    if (c == 0) {
      uint32_t above = 0u, left = 0u;
      for (i = 0; i < step; ++i) {
        if (x4 + (uint32_t)i < max_x4) above |= tc->above_nz[plane][x4 + (uint32_t)i];
        if (y4 + (uint32_t)i < max_y4) left |= tc->left_nz[plane][y4 + (uint32_t)i];
      }
      ctx = above + left;
    } else {
      uint32_t row = pos >> (2 + tx_sz);
      uint32_t col = pos & (uint32_t)(n0 - 1);
      uint32_t nb0, nb1;
      if (row > 0u && col > 0u) {
        uint32_t a = (row - 1u) * (uint32_t)n0 + col;
        uint32_t a2 = row * (uint32_t)n0 + col - 1u;
        if (tx_type == VP9_DCT_ADST) { nb0 = a; nb1 = a; }
        else if (tx_type == VP9_ADST_DCT) { nb0 = a2; nb1 = a2; }
        else { nb0 = a; nb1 = a2; }
      } else if (row > 0u) {
        nb0 = nb1 = (row - 1u) * (uint32_t)n0 + col;
      } else {
        nb0 = nb1 = row * (uint32_t)n0 + col - 1u;
      }
      ctx = ((uint32_t)1u + (uint32_t)tc->token_cache[nb0] +
             (uint32_t)tc->token_cache[nb1]) >> 1;
    }

    probs3 = tc->ch.coef_probs[tx_sz][pt][0][band][ctx];
    if (check_eob) {
      int more = vp9_bool_read(&tc->bd, probs3[0]);
      if (vp9_bool_error(&tc->bd)) return -1;
      if (!more) break;
    }
    tok = vp9_read_token(&tc->bd, probs3);
    if (vp9_bool_error(&tc->bd)) return -1;
    tc->token_cache[pos] = vp9_energy_class[tok];
    if (tok == VP9_ZERO_TOKEN) {
      tc->dequant[pos] = 0;
      check_eob = 0;
    } else {
      int32_t mag = vp9_read_coef(&tc->bd, tok);
      int sign = vp9_bool_read_bit(&tc->bd);
      if (vp9_bool_error(&tc->bd)) return -1;
      tc->dequant[pos] = sign ? -mag : mag;
      check_eob = 1;
    }
  }
  return (c > 0) ? 1 : 0;
}

static int vp9_decode_block(struct vp9_tile_ctx *tc, uint32_t r, uint32_t c,
                            uint8_t subsize) {
  const struct vp9_uncompressed_header *uh = tc->uh;
  uint32_t y, x;
  int plane, bsize_uv_base;

  tc->cur_r = r;
  tc->cur_c = c;
  tc->cur_subsize = subsize;
  tc->cur_avail_u = (r > 0u);
  tc->cur_avail_l = (c > tc->mi_col_start);

  /* intra_segment_id (§6.4.7) */
  if (uh->seg_enabled && uh->seg_update_map) {
    tc->cur_seg = (uint8_t)vp9_bool_read_tree(&tc->bd, vp9_segment_tree,
                                              uh->seg_tree_probs, 0);
  } else {
    tc->cur_seg = 0u;
  }

  /* read_skip (§6.4.8) */
  if (vp9_seg_active(uh, tc->cur_seg, VP9_SEG_LVL_SKIP)) {
    tc->cur_skip = 1;
  } else {
    int ctx = 0;
    if (tc->cur_avail_u) ctx += tc->skips[(r - 1u) * tc->mi_cols + c];
    if (tc->cur_avail_l) ctx += tc->skips[r * tc->mi_cols + (c - 1u)];
    tc->cur_skip = vp9_bool_read(&tc->bd, tc->ch.skip_probs[ctx]);
  }

  /* read_tx_size (§6.4.10) */
  {
    int max_tx = (int)vp9_max_txsize_lookup[subsize];
    if (tc->ch.tx_mode == VP9_TX_MODE_SELECT && subsize >= VP9_BLOCK_8X8) {
      int ab = max_tx, lf = max_tx, ctx;
      if (tc->cur_avail_u && !tc->skips[(r - 1u) * tc->mi_cols + c]) {
        ab = tc->tx_sizes[(r - 1u) * tc->mi_cols + c];
      }
      if (tc->cur_avail_l && !tc->skips[r * tc->mi_cols + (c - 1u)]) {
        lf = tc->tx_sizes[r * tc->mi_cols + (c - 1u)];
      }
      if (!tc->cur_avail_l) lf = ab;
      if (!tc->cur_avail_u) ab = lf;
      ctx = (ab + lf > max_tx) ? 1 : 0;
      if (max_tx == VP9_TX_32X32) {
        tc->cur_tx_sz = vp9_bool_read_tree(&tc->bd, vp9_tx_size_32_tree,
                                           tc->ch.tx_32x32[ctx], 0);
      } else if (max_tx == VP9_TX_16X16) {
        tc->cur_tx_sz = vp9_bool_read_tree(&tc->bd, vp9_tx_size_16_tree,
                                           tc->ch.tx_16x16[ctx], 0);
      } else {
        tc->cur_tx_sz = vp9_bool_read_tree(&tc->bd, vp9_tx_size_8_tree,
                                           tc->ch.tx_8x8[ctx], 0);
      }
    } else {
      int cap_tx = (int)vp9_tx_mode_to_biggest[tc->ch.tx_mode];
      tc->cur_tx_sz = (max_tx < cap_tx) ? max_tx : cap_tx;
    }
  }

  /* default_intra_mode + default_uv_mode (§6.4.6) */
  if (subsize >= VP9_BLOCK_8X8) {
    uint8_t ab = tc->cur_avail_u
                     ? tc->sub_modes[((r - 1u) * tc->mi_cols + c) * 4u + 2u]
                     : VP9_DC_PRED;
    uint8_t lf = tc->cur_avail_l
                     ? tc->sub_modes[(r * tc->mi_cols + (c - 1u)) * 4u + 1u]
                     : VP9_DC_PRED;
    int m = vp9_bool_read_tree(&tc->bd, vp9_intra_mode_tree,
                               vp9_kf_y_mode_probs[ab][lf], 0);
    tc->cur_y_mode = (uint8_t)m;
    tc->cur_block_sub[0] = tc->cur_block_sub[1] = (uint8_t)m;
    tc->cur_block_sub[2] = tc->cur_block_sub[3] = (uint8_t)m;
  } else {
    uint32_t n4w = vp9_num_4x4_w[subsize];
    uint32_t n4h = vp9_num_4x4_h[subsize];
    uint32_t idy, idx, y2, x2;
    int last_m = VP9_DC_PRED;
    for (idy = 0u; idy < 2u; idy += n4h) {
      for (idx = 0u; idx < 2u; idx += n4w) {
        uint8_t ab = idy ? tc->cur_block_sub[idx]
                         : (tc->cur_avail_u
                                ? tc->sub_modes[((r - 1u) * tc->mi_cols + c) * 4u + 2u + idx]
                                : VP9_DC_PRED);
        uint8_t lf = idx ? tc->cur_block_sub[idy * 2u]
                         : (tc->cur_avail_l
                                ? tc->sub_modes[(r * tc->mi_cols + (c - 1u)) * 4u + 1u + idy * 2u]
                                : VP9_DC_PRED);
        last_m = vp9_bool_read_tree(&tc->bd, vp9_intra_mode_tree,
                                    vp9_kf_y_mode_probs[ab][lf], 0);
        for (y2 = 0u; y2 < n4h; ++y2) {
          for (x2 = 0u; x2 < n4w; ++x2) {
            tc->cur_block_sub[(idy + y2) * 2u + idx + x2] = (uint8_t)last_m;
          }
        }
      }
    }
    tc->cur_y_mode = (uint8_t)last_m;
  }
  tc->cur_uv_mode = (uint8_t)vp9_bool_read_tree(
      &tc->bd, vp9_intra_mode_tree, vp9_kf_uv_mode_probs[tc->cur_y_mode], 0);
  if (vp9_bool_error(&tc->bd)) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  /* Residual & reconstruction (§6.4.21, §8.6.2) */
  bsize_uv_base = (subsize < VP9_BLOCK_8X8) ? VP9_BLOCK_8X8 : (int)subsize;
  for (plane = 0; plane < 3; ++plane) {
    int p_sz = vp9_get_plane_bsize_420(bsize_uv_base, plane);
    int tx_p, step, q_idx, dc_q, ac_q, dq_denom;
    uint32_t sx = (plane > 0) ? 1u : 0u;
    uint32_t sy = (plane > 0) ? 1u : 0u;
    uint32_t base_x = (c * 8u) >> sx;
    uint32_t base_y = (r * 8u) >> sy;
    uint32_t maxx = (tc->mi_cols * 8u) >> sx;
    uint32_t maxy = (tc->mi_rows * 8u) >> sy;
    uint32_t stride = (plane == 0) ? tc->stride_y : tc->stride_uv;
    uint32_t n4w, n4h, by, bx;
    int block_idx = 0;

    if (p_sz == VP9_BLOCK_INVALID) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (plane > 0) {
      if (subsize < VP9_BLOCK_8X8) tx_p = VP9_TX_4X4;
      else {
        int uv_max = (int)vp9_max_txsize_lookup[p_sz];
        tx_p = (tc->cur_tx_sz < uv_max) ? tc->cur_tx_sz : uv_max;
      }
    } else {
      tx_p = tc->cur_tx_sz;
    }
    step = 1 << tx_p;
    n4w = vp9_num_4x4_w[p_sz];
    n4h = vp9_num_4x4_h[p_sz];

    q_idx = vp9_get_qindex(uh, tc->cur_seg);
    if (plane == 0) {
      dc_q = (int)vp9_dc_qlookup[0][vp9_clip_q(q_idx + (int)uh->delta_q_y_dc)];
      ac_q = (int)vp9_ac_qlookup[0][vp9_clip_q(q_idx)];
    } else {
      dc_q = (int)vp9_dc_qlookup[0][vp9_clip_q(q_idx + (int)uh->delta_q_uv_dc)];
      ac_q = (int)vp9_ac_qlookup[0][vp9_clip_q(q_idx + (int)uh->delta_q_uv_ac)];
    }
    dq_denom = (tx_p == VP9_TX_32X32) ? 2 : 1;

    for (by = 0u; by < n4h; by += (uint32_t)step) {
      for (bx = 0u; bx < n4w; bx += (uint32_t)step) {
        uint32_t st_x = base_x + 4u * bx;
        uint32_t st_y = base_y + 4u * by;
        uint8_t nonzero = 0u;
        uint32_t k;

        if (st_x < maxx && st_y < maxy) {
          int mode = (plane > 0)
                         ? (int)tc->cur_uv_mode
                         : ((subsize < VP9_BLOCK_8X8)
                                ? (int)tc->cur_block_sub[block_idx]
                                : (int)tc->cur_y_mode);
          int tx_type = (plane > 0 || tx_p == VP9_TX_32X32 ||
                         (tx_p == VP9_TX_4X4 && uh->lossless))
                            ? VP9_DCT_DCT
                            : (int)vp9_mode2txfm_map[mode];
          vp9_intra_predict_8bit(mode, tx_p,
                                 tc->cur_avail_l || bx > 0u,
                                 tc->cur_avail_u || by > 0u,
                                 (bx + (uint32_t)step) < n4w,
                                 tc->planes[plane], stride, st_x, st_y,
                                 maxx - 1u, maxy - 1u);
          if (!tc->cur_skip) {
            int nz = vp9_decode_tokens(tc, plane, st_x, st_y, tx_p, tx_type);
            if (nz < 0) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            nonzero = (uint8_t)nz;
            if (nonzero) {
              uint32_t cnt = (uint32_t)(16 << (tx_p << 1));
              tc->dequant[0] = (int32_t)(((int64_t)tc->dequant[0] * (int64_t)dc_q) / dq_denom);
              for (k = 1u; k < cnt; ++k) {
                if (tc->dequant[k] != 0) {
                  tc->dequant[k] = (int32_t)(((int64_t)tc->dequant[k] * (int64_t)ac_q) / dq_denom);
                }
              }
              vp9_itxfm_2d_add_8bit(tx_p, tx_type, uh->lossless, tc->dequant,
                                    tc->planes[plane] + st_y * stride + st_x,
                                    stride);
            }
          }
        }
        for (k = 0u; k < (uint32_t)step; ++k) {
          tc->above_nz[plane][(st_x >> 2) + k] = nonzero;
          tc->left_nz[plane][(st_y >> 2) + k] = nonzero;
        }
        block_idx++;
      }
    }
  }

  /* Store MI metadata (§6.4.4) */
  for (y = 0u; y < vp9_num_8x8_h[subsize]; ++y) {
    if (r + y >= tc->mi_rows) break;
    for (x = 0u; x < vp9_num_8x8_w[subsize]; ++x) {
      uint32_t mi;
      if (c + x >= tc->mi_cols) break;
      mi = (r + y) * tc->mi_cols + (c + x);
      tc->skips[mi] = (uint8_t)tc->cur_skip;
      tc->tx_sizes[mi] = (uint8_t)tc->cur_tx_sz;
      tc->sub_modes[mi * 4u + 0u] = tc->cur_block_sub[0];
      tc->sub_modes[mi * 4u + 1u] = tc->cur_block_sub[1];
      tc->sub_modes[mi * 4u + 2u] = tc->cur_block_sub[2];
      tc->sub_modes[mi * 4u + 3u] = tc->cur_block_sub[3];
    }
  }
  return CAPY_VIDEO_OK;
}

static int vp9_decode_partition(struct vp9_tile_ctx *tc, uint32_t r, uint32_t c,
                                uint8_t bsize) {
  uint32_t num8x8, half, bsl, boffset, i;
  int has_rows, has_cols, part, rc;
  uint8_t above = 0u, left = 0u, subsize;

  if (r >= tc->mi_rows || c >= tc->mi_cols) return CAPY_VIDEO_OK;
  num8x8 = vp9_num_8x8_w[bsize];
  half = num8x8 >> 1;
  has_rows = (r + half) < tc->mi_rows;
  has_cols = (c + half) < tc->mi_cols;

  bsl = vp9_mi_width_log2[bsize];
  boffset = 3u - bsl;
  for (i = 0u; i < num8x8; ++i) {
    above |= tc->above_part[c + i];
    left |= tc->left_part[r + i];
  }
  {
    int ctx = (int)bsl * 4 +
              (((left & (1u << boffset)) != 0u) ? 2 : 0) +
              (((above & (1u << boffset)) != 0u) ? 1 : 0);
    if (has_rows && has_cols) {
      part = vp9_bool_read_tree(&tc->bd, vp9_partition_tree,
                                vp9_kf_partition_probs[ctx], 0);
    } else if (has_cols) {
      part = vp9_bool_read(&tc->bd, vp9_kf_partition_probs[ctx][1])
                 ? VP9_PARTITION_SPLIT
                 : VP9_PARTITION_HORZ;
    } else if (has_rows) {
      part = vp9_bool_read(&tc->bd, vp9_kf_partition_probs[ctx][2])
                 ? VP9_PARTITION_SPLIT
                 : VP9_PARTITION_VERT;
    } else {
      part = VP9_PARTITION_SPLIT;
    }
  }
  if (vp9_bool_error(&tc->bd)) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  subsize = vp9_subsize_lookup[part][bsize];
  if (subsize >= VP9_BLOCK_INVALID) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  if (subsize < VP9_BLOCK_8X8 || part == VP9_PARTITION_NONE) {
    rc = vp9_decode_block(tc, r, c, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
  } else if (part == VP9_PARTITION_HORZ) {
    rc = vp9_decode_block(tc, r, c, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (has_rows) {
      rc = vp9_decode_block(tc, r + half, c, subsize);
      if (rc != CAPY_VIDEO_OK) return rc;
    }
  } else if (part == VP9_PARTITION_VERT) {
    rc = vp9_decode_block(tc, r, c, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (has_cols) {
      rc = vp9_decode_block(tc, r, c + half, subsize);
      if (rc != CAPY_VIDEO_OK) return rc;
    }
  } else {
    rc = vp9_decode_partition(tc, r, c, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
    rc = vp9_decode_partition(tc, r, c + half, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
    rc = vp9_decode_partition(tc, r + half, c, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
    rc = vp9_decode_partition(tc, r + half, c + half, subsize);
    if (rc != CAPY_VIDEO_OK) return rc;
  }

  if (bsize == VP9_BLOCK_8X8 || part != VP9_PARTITION_SPLIT) {
    uint8_t av = (uint8_t)(15u >> vp9_b_width_log2[subsize]);
    uint8_t lv = (uint8_t)(15u >> vp9_b_height_log2[subsize]);
    for (i = 0u; i < num8x8; ++i) {
      tc->above_part[c + i] = av;
      tc->left_part[r + i] = lv;
    }
  }
  return CAPY_VIDEO_OK;
}

static void vp9_free_buf(const struct capy_image_allocator *a, void **p) {
  if (*p && a && a->free) a->free(*p, a->user_data);
  *p = 0;
}

static void *vp9_alloc_zero(const struct capy_image_allocator *a, size_t n) {
  void *p = a->alloc(n ? n : 1u, a->user_data);
  if (p && n) vp9_memzero(p, n);
  return p;
}

static void vp9_tile_ctx_free_scratch(struct vp9_tile_ctx *tc) {
  int i;
  for (i = 0; i < 3; ++i) {
    vp9_free_buf(&tc->alloc, (void **)&tc->above_nz[i]);
    vp9_free_buf(&tc->alloc, (void **)&tc->left_nz[i]);
  }
  vp9_free_buf(&tc->alloc, (void **)&tc->above_part);
  vp9_free_buf(&tc->alloc, (void **)&tc->left_part);
  vp9_free_buf(&tc->alloc, (void **)&tc->skips);
  vp9_free_buf(&tc->alloc, (void **)&tc->tx_sizes);
  vp9_free_buf(&tc->alloc, (void **)&tc->sub_modes);
}

void vp9_kf_frame_free(struct vp9_kf_frame *frame) {
  if (!frame) return;
  vp9_free_buf(&frame->allocator, (void **)&frame->y);
  vp9_free_buf(&frame->allocator, (void **)&frame->u);
  vp9_free_buf(&frame->allocator, (void **)&frame->v);
  vp9_free_buf(&frame->allocator, (void **)&frame->y16);
  vp9_free_buf(&frame->allocator, (void **)&frame->u16);
  vp9_free_buf(&frame->allocator, (void **)&frame->v16);
  vp9_memzero(frame, sizeof(*frame));
}

int vp9_decode_keyframe_yuv420(const uint8_t *data, size_t len,
                               const struct capy_image_allocator *allocator,
                               uint32_t max_width, uint32_t max_height,
                               struct vp9_kf_frame *out) {
  struct vp9_uncompressed_header uh;
  struct vp9_tile_ctx *tc = 0;
  size_t mi_total, y_bytes, uv_bytes, tile_rem, tile_off;
  uint32_t tile_cols, tile_rows, tr, tc_idx, r, c;
  int rc, i;

  if (!data || !out || !allocator || !allocator->alloc || !allocator->free) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  vp9_memzero(out, sizeof(*out));
  if (max_width == 0u || max_width > CAPY_VIDEO_MAX_WIDTH) max_width = CAPY_VIDEO_MAX_WIDTH;
  if (max_height == 0u || max_height > CAPY_VIDEO_MAX_HEIGHT) max_height = CAPY_VIDEO_MAX_HEIGHT;

  rc = vp9_parse_uncompressed_header(data, len, 0, 0, &uh);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (uh.show_existing_frame || uh.profile != 0u ||
      (!uh.is_keyframe && !uh.intra_only) ||
      uh.bit_depth != 8u || uh.subsampling_x != 1u || uh.subsampling_y != 1u) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  if (uh.width == 0u || uh.height == 0u ||
      uh.width > max_width || uh.height > max_height) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }
  if (uh.tile_cols_log2 > 6u || uh.tile_rows_log2 > 2u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }

  tc = (struct vp9_tile_ctx *)vp9_alloc_zero(allocator, sizeof(*tc));
  if (!tc) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  tc->uh = &uh;
  tc->alloc = *allocator;
  tc->mi_cols = uh.mi_cols;
  tc->mi_rows = uh.mi_rows;
  tc->sb64_cols = uh.sb64_cols;
  tc->sb64_rows = uh.sb64_rows;
  tc->stride_y = tc->sb64_cols * 64u;
  tc->plane_h_y = tc->sb64_rows * 64u;
  tc->stride_uv = tc->sb64_cols * 32u;
  tc->plane_h_uv = tc->sb64_rows * 32u;

  rc = vp9_parse_compressed_header(data, len, &uh, &tc->ch);
  if (rc != CAPY_VIDEO_OK) goto fail;

  if ((size_t)tc->mi_cols > (size_t)-1 / (size_t)tc->mi_rows) {
    rc = CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    goto fail;
  }
  mi_total = (size_t)tc->mi_cols * (size_t)tc->mi_rows;
  y_bytes = (size_t)tc->stride_y * (size_t)tc->plane_h_y;
  uv_bytes = (size_t)tc->stride_uv * (size_t)tc->plane_h_uv;

  tc->planes[0] = (uint8_t *)vp9_alloc_zero(allocator, y_bytes);
  tc->planes[1] = (uint8_t *)vp9_alloc_zero(allocator, uv_bytes);
  tc->planes[2] = (uint8_t *)vp9_alloc_zero(allocator, uv_bytes);
  for (i = 0; i < 3; ++i) {
    size_t anx = (size_t)tc->sb64_cols * 16u;
    size_t lnx = (size_t)tc->sb64_rows * 16u;
    tc->above_nz[i] = (uint8_t *)vp9_alloc_zero(allocator, anx);
    tc->left_nz[i] = (uint8_t *)vp9_alloc_zero(allocator, lnx);
  }
  tc->above_part = (uint8_t *)vp9_alloc_zero(allocator, (size_t)tc->sb64_cols * 8u);
  tc->left_part = (uint8_t *)vp9_alloc_zero(allocator, (size_t)tc->sb64_rows * 8u);
  tc->skips = (uint8_t *)vp9_alloc_zero(allocator, mi_total);
  tc->tx_sizes = (uint8_t *)vp9_alloc_zero(allocator, mi_total);
  tc->sub_modes = (uint8_t *)vp9_alloc_zero(allocator, mi_total * 4u);
  if (!tc->planes[0] || !tc->planes[1] || !tc->planes[2] ||
      !tc->above_nz[0] || !tc->above_nz[1] || !tc->above_nz[2] ||
      !tc->left_nz[0] || !tc->left_nz[1] || !tc->left_nz[2] ||
      !tc->above_part || !tc->left_part || !tc->skips || !tc->tx_sizes ||
      !tc->sub_modes) {
    rc = CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    goto fail;
  }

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
        if (tile_rem < 4u) { rc = CAPY_VIDEO_ERR_TRUNCATED_DATA; goto fail; }
        tsz = ((size_t)data[tile_off] << 24) |
              ((size_t)data[tile_off + 1u] << 16) |
              ((size_t)data[tile_off + 2u] << 8) |
              (size_t)data[tile_off + 3u];
        tile_off += 4u;
        tile_rem -= 4u;
        if (tsz > tile_rem) { rc = CAPY_VIDEO_ERR_TRUNCATED_DATA; goto fail; }
      }
      tc->mi_row_start = vp9_get_tile_offset(tr, tc->mi_rows, uh.tile_rows_log2);
      tc->mi_row_end = vp9_get_tile_offset(tr + 1u, tc->mi_rows, uh.tile_rows_log2);
      tc->mi_col_start = vp9_get_tile_offset(tc_idx, tc->mi_cols, uh.tile_cols_log2);
      tc->mi_col_end = vp9_get_tile_offset(tc_idx + 1u, tc->mi_cols, uh.tile_cols_log2);

      if (tc->mi_row_start < tc->mi_row_end && tc->mi_col_start < tc->mi_col_end) {
        if (vp9_bool_init(&tc->bd, data + tile_off, tsz) != 0) {
          rc = CAPY_VIDEO_ERR_TRUNCATED_DATA;
          goto fail;
        }
        if (vp9_bool_check_marker(&tc->bd) != 0) {
          rc = CAPY_VIDEO_ERR_CORRUPT_DATA;
          goto fail;
        }
        for (r = tc->mi_row_start; r < tc->mi_row_end; r += 8u) {
          for (i = 0; i < 3; ++i) {
            vp9_memzero(tc->left_nz[i], (size_t)tc->sb64_rows * 16u);
          }
          vp9_memzero(tc->left_part, (size_t)tc->sb64_rows * 8u);
          for (c = tc->mi_col_start; c < tc->mi_col_end; c += 8u) {
            rc = vp9_decode_partition(tc, r, c, VP9_BLOCK_64X64);
            if (rc != CAPY_VIDEO_OK) goto fail;
          }
        }
      }
      tile_off += tsz;
      tile_rem -= tsz;
    }
  }

  out->width = uh.width;
  out->height = uh.height;
  out->stride_y = tc->stride_y;
  out->stride_uv = tc->stride_uv;
  out->y = tc->planes[0];
  out->u = tc->planes[1];
  out->v = tc->planes[2];
  out->allocator = *allocator;
  vp9_tile_ctx_free_scratch(tc);
  vp9_free_buf(allocator, (void **)&tc);
  return CAPY_VIDEO_OK;

fail:
  vp9_free_buf(allocator, (void **)&tc->planes[0]);
  vp9_free_buf(allocator, (void **)&tc->planes[1]);
  vp9_free_buf(allocator, (void **)&tc->planes[2]);
  vp9_tile_ctx_free_scratch(tc);
  vp9_free_buf(allocator, (void **)&tc);
  return rc;
}

/*
 * src/video/vp9_dec_mode.c — Pure C11 freestanding VP9 intra/inter block
 * mode info, reference frame selection, MV coding, and §9.3.4 counting.
 */
#include "internal/vp9_dec_internal.h"
#include "capy_video.h"

static int dm_read_bool_cnt(struct vp9_decoder *d, uint8_t prob,
                            uint32_t *ct2) {
  int bit = vp9_bool_read(&d->bd, prob);
  if (d->do_counts && ct2 && !vp9_bool_error(&d->bd)) ct2[bit & 1]++;
  return bit;
}

static int dm_read_tree_cnt(struct vp9_decoder *d, const int8_t *tree,
                            const uint8_t *probs, uint32_t *ct) {
  int sym = vp9_bool_read_tree(&d->bd, tree, probs, 0);
  if (d->do_counts && ct && !vp9_bool_error(&d->bd)) ct[sym]++;
  return sym;
}

static uint8_t dm_get_predicted_seg(const struct vp9_decoder *d,
                                    uint32_t r, uint32_t c, uint8_t subsize) {
  uint32_t bw = vp9_num_8x8_w[subsize];
  uint32_t bh = vp9_num_8x8_h[subsize];
  uint32_t xmis = (d->mi_cols - c < bw) ? (d->mi_cols - c) : bw;
  uint32_t ymis = (d->mi_rows - r < bh) ? (d->mi_rows - r) : bh;
  uint8_t seg = 7u;
  uint32_t y, x;
  if (!d->prev_seg_ids || d->prev_mi_cols != d->mi_cols ||
      d->prev_mi_rows != d->mi_rows) {
    return 0u;
  }
  for (y = 0u; y < ymis; ++y) {
    for (x = 0u; x < xmis; ++x) {
      uint8_t v = d->prev_seg_ids[(r + y) * d->mi_cols + (c + x)];
      if (v < seg) seg = v;
    }
  }
  return seg;
}

static void dm_read_tx_size(struct vp9_decoder *d, int allow_select) {
  uint32_t r = d->cur_r, c = d->cur_c;
  uint8_t subsize = d->cur_subsize;
  int max_tx = (int)vp9_max_txsize_lookup[subsize];
  if (allow_select && d->tx_mode == VP9_TX_MODE_SELECT &&
      subsize >= VP9_BLOCK_8X8) {
    int ab = max_tx, lf = max_tx, ctx, tx;
    if (d->cur_avail_u && !d->skips[(r - 1u) * d->mi_cols + c]) {
      ab = (int)d->tx_sizes[(r - 1u) * d->mi_cols + c];
    }
    if (d->cur_avail_l && !d->skips[r * d->mi_cols + (c - 1u)]) {
      lf = (int)d->tx_sizes[r * d->mi_cols + (c - 1u)];
    }
    if (!d->cur_avail_l) lf = ab;
    if (!d->cur_avail_u) ab = lf;
    ctx = (ab + lf > max_tx) ? 1 : 0;
    if (max_tx == VP9_TX_32X32) {
      tx = dm_read_tree_cnt(d, vp9_tx_size_32_tree, d->cur_probs->tx_32x32[ctx],
                            d->counts->tx_size[VP9_TX_32X32][ctx]);
    } else if (max_tx == VP9_TX_16X16) {
      tx = dm_read_tree_cnt(d, vp9_tx_size_16_tree, d->cur_probs->tx_16x16[ctx],
                            d->counts->tx_size[VP9_TX_16X16][ctx]);
    } else {
      tx = dm_read_tree_cnt(d, vp9_tx_size_8_tree, d->cur_probs->tx_8x8[ctx],
                            d->counts->tx_size[VP9_TX_8X8][ctx]);
    }
    d->cur_tx_sz = tx;
  } else {
    int cap_tx = (int)vp9_tx_mode_to_biggest[d->tx_mode];
    d->cur_tx_sz = (max_tx < cap_tx) ? max_tx : cap_tx;
  }
}

static void dm_read_skip(struct vp9_decoder *d) {
  if (vp9_dec_seg_active(&d->uh, d->cur_seg, VP9_SEG_LVL_SKIP)) {
    d->cur_skip = 1;
  } else {
    int ctx = 0;
    if (d->cur_avail_u) ctx += d->skips[(d->cur_r - 1u) * d->mi_cols + d->cur_c];
    if (d->cur_avail_l) ctx += d->skips[d->cur_r * d->mi_cols + (d->cur_c - 1u)];
    d->cur_skip = dm_read_bool_cnt(d, d->cur_probs->skip_probs[ctx],
                                   d->counts->skip[ctx]);
  }
}

static int dm_comp_mode_ctx(int au, int al, int ai, int li, int as, int ls,
                            int8_t ar0, int8_t lr0, int8_t fixed) {
  if (au && al) {
    if (as && ls) return (ar0 == fixed) ^ (lr0 == fixed);
    if (as) return 2 + (ar0 == fixed || ai);
    if (ls) return 2 + (lr0 == fixed || li);
    return 4;
  }
  if (au) return as ? (ar0 == fixed) : 3;
  if (al) return ls ? (lr0 == fixed) : 3;
  return 1;
}

static int dm_comp_ref_ctx(int au, int al, int ai, int li, int as, int ls,
                           const int8_t ar[2], const int8_t lr[2],
                           int8_t fixed, const int8_t var[2], int var_idx) {
  if (au && al) {
    if (ai && li) return 2;
    if (li) return 1 + 2 * ((as ? ar[0] : ar[var_idx]) != var[1]);
    if (ai) return 1 + 2 * ((ls ? lr[0] : lr[var_idx]) != var[1]);
    {
      int8_t va = as ? ar[0] : ar[var_idx];
      int8_t vl = ls ? lr[0] : lr[var_idx];
      if (va == vl && var[1] == va) return 0;
      if (ls && as) {
        if ((va == fixed && vl == var[0]) || (vl == fixed && va == var[0])) return 4;
        return (va == vl) ? 3 : 1;
      }
      if (ls || as) {
        int8_t vc = ls ? va : vl;
        int8_t rs = as ? va : vl;
        if (vc == var[1] && rs != var[1]) return 1;
        if (rs == var[1] && vc != var[1]) return 2;
        return 4;
      }
      return (va == vl) ? 4 : 2;
    }
  }
  if (au) {
    if (ai) return 2;
    return as ? (3 * (ar[0] != var[1])) : (4 * (ar[var_idx] != var[1]));
  }
  if (al) {
    if (li) return 2;
    return ls ? (3 * (lr[0] != var[1])) : (4 * (lr[var_idx] != var[1]));
  }
  return 2;
}

static int dm_sref_p1_ctx(int au, int al, int ai, int li, int as, int ls,
                          const int8_t ar[2], const int8_t lr[2]) {
  if (au && al) {
    if (ai && li) return 2;
    if (li) return as ? (4 * (ar[0] == VP9_REF_LAST))
                      : (1 + (ar[0] == VP9_REF_LAST || ar[1] == VP9_REF_LAST));
    if (ai) return ls ? (4 * (lr[0] == VP9_REF_LAST))
                      : (1 + (lr[0] == VP9_REF_LAST || lr[1] == VP9_REF_LAST));
    if (as && ls) return 2 * (ar[0] == VP9_REF_LAST) + 2 * (lr[0] == VP9_REF_LAST);
    if (!as && !ls) {
      return 1 + (ar[0] == VP9_REF_LAST || ar[1] == VP9_REF_LAST ||
                  lr[0] == VP9_REF_LAST || lr[1] == VP9_REF_LAST);
    }
    {
      int8_t rfs = as ? ar[0] : lr[0];
      int8_t c1 = as ? lr[0] : ar[0];
      int8_t c2 = as ? lr[1] : ar[1];
      int has = (c1 == VP9_REF_LAST || c2 == VP9_REF_LAST);
      return (rfs == VP9_REF_LAST) ? (3 + has) : has;
    }
  }
  if (au) {
    if (ai) return 2;
    return as ? (4 * (ar[0] == VP9_REF_LAST))
              : (1 + (ar[0] == VP9_REF_LAST || ar[1] == VP9_REF_LAST));
  }
  if (al) {
    if (li) return 2;
    return ls ? (4 * (lr[0] == VP9_REF_LAST))
              : (1 + (lr[0] == VP9_REF_LAST || lr[1] == VP9_REF_LAST));
  }
  return 2;
}

static int dm_sref_p2_ctx(int au, int al, int ai, int li, int as, int ls,
                          const int8_t ar[2], const int8_t lr[2]) {
  if (au && al) {
    if (ai && li) return 2;
    if (li) {
      if (as) return (ar[0] == VP9_REF_LAST) ? 3 : (4 * (ar[0] == VP9_REF_GOLDEN));
      return 1 + 2 * (ar[0] == VP9_REF_GOLDEN || ar[1] == VP9_REF_GOLDEN);
    }
    if (ai) {
      if (ls) return (lr[0] == VP9_REF_LAST) ? 3 : (4 * (lr[0] == VP9_REF_GOLDEN));
      return 1 + 2 * (lr[0] == VP9_REF_GOLDEN || lr[1] == VP9_REF_GOLDEN);
    }
    if (as && ls) {
      if (ar[0] == VP9_REF_LAST && lr[0] == VP9_REF_LAST) return 3;
      if (ar[0] == VP9_REF_LAST) return 4 * (lr[0] == VP9_REF_GOLDEN);
      if (lr[0] == VP9_REF_LAST) return 4 * (ar[0] == VP9_REF_GOLDEN);
      return 2 * (ar[0] == VP9_REF_GOLDEN) + 2 * (lr[0] == VP9_REF_GOLDEN);
    }
    if (!as && !ls) {
      if (ar[0] == lr[0] && ar[1] == lr[1]) {
        return 3 * (ar[0] == VP9_REF_GOLDEN || ar[1] == VP9_REF_GOLDEN);
      }
      return 2;
    }
    {
      int8_t rfs = as ? ar[0] : lr[0];
      int8_t c1 = as ? lr[0] : ar[0];
      int8_t c2 = as ? lr[1] : ar[1];
      int has = (c1 == VP9_REF_GOLDEN || c2 == VP9_REF_GOLDEN);
      if (rfs == VP9_REF_GOLDEN) return 3 + has;
      if (rfs == VP9_REF_ALTREF) return has;
      return 1 + 2 * has;
    }
  }
  if (au) {
    if (ai || (ar[0] == VP9_REF_LAST && as)) return 2;
    if (as) return 4 * (ar[0] == VP9_REF_GOLDEN);
    return 3 * (ar[0] == VP9_REF_GOLDEN || ar[1] == VP9_REF_GOLDEN);
  }
  if (al) {
    if (li || (lr[0] == VP9_REF_LAST && ls)) return 2;
    if (ls) return 4 * (lr[0] == VP9_REF_GOLDEN);
    return 3 * (lr[0] == VP9_REF_GOLDEN || lr[1] == VP9_REF_GOLDEN);
  }
  return 2;
}

static int16_t dm_read_mv_comp(struct vp9_decoder *d, int comp, int use_hp) {
  struct vp9_mv_probs *mp = &d->cur_probs->mv;
  int sign = dm_read_bool_cnt(d, mp->sign[comp], d->counts->mv_sign[comp]);
  int cls = dm_read_tree_cnt(d, vp9_mv_class_tree, mp->classes[comp],
                             d->counts->mv_class[comp]);
  int32_t mag;
  if (cls == 0) {
    int c0 = dm_read_bool_cnt(d, mp->class0[comp][0],
                              d->counts->mv_class0_bit[comp]);
    int fr = dm_read_tree_cnt(d, vp9_mv_fr_tree, mp->class0_fp[comp][c0],
                              d->counts->mv_class0_fr[comp][c0]);
    int hp = use_hp ? dm_read_bool_cnt(d, mp->class0_hp[comp],
                                       d->counts->mv_class0_hp[comp])
                    : 1;
    /* Spec/libvpx vp9_inc_mv counts implicit hp=1 when allow_hp=1 even if !use_hp. */
    if (!use_hp && d->uh.allow_high_precision_mv && d->do_counts) {
      d->counts->mv_class0_hp[comp][1]++;
    }
    mag = (int32_t)((c0 << 3) | (fr << 1) | hp) + 1;
  } else {
    int32_t bits = 0;
    int i, fr, hp;
    for (i = 0; i < cls; ++i) {
      int b = dm_read_bool_cnt(d, mp->bits[comp][i],
                               d->counts->mv_bits[comp][i]);
      bits |= b << i;
    }
    mag = (int32_t)(2 << (cls + 2));
    fr = dm_read_tree_cnt(d, vp9_mv_fr_tree, mp->fp[comp],
                          d->counts->mv_fr[comp]);
    hp = use_hp ? dm_read_bool_cnt(d, mp->hp[comp], d->counts->mv_hp[comp]) : 1;
    if (!use_hp && d->uh.allow_high_precision_mv && d->do_counts) {
      d->counts->mv_hp[comp][1]++;
    }
    mag += (int32_t)((bits << 3) | (fr << 1) | hp) + 1;
  }
  return (int16_t)(sign ? -mag : mag);
}

static struct vp9_mv dm_read_mv(struct vp9_decoder *d, int ref_list) {
  int use_hp = d->uh.allow_high_precision_mv &&
               vp9_use_mv_hp(d->cur_best[ref_list]);
  int jnt = dm_read_tree_cnt(d, vp9_mv_joint_tree, d->cur_probs->mv.joints,
                             d->counts->mv_joint);
  struct vp9_mv out = d->cur_best[ref_list];
  if (jnt == 2 || jnt == 3) {
    out.row = (int16_t)(out.row + dm_read_mv_comp(d, 0, use_hp));
  }
  if (jnt == 1 || jnt == 3) {
    out.col = (int16_t)(out.col + dm_read_mv_comp(d, 1, use_hp));
  }
  return out;
}

static void dm_fill_mv_ctx(const struct vp9_decoder *d, struct vp9_mv_ctx *mc) {
  mc->mi_cols = d->mi_cols;
  mc->mi_rows = d->mi_rows;
  mc->mi_col_start = d->mi_col_start;
  mc->mi_col_end = d->mi_col_end;
  mc->mi_row = d->cur_r;
  mc->mi_col = d->cur_c;
  mc->mi_size = d->cur_subsize;
  mc->use_prev_mvs = d->use_prev_frame_mvs;
  mc->allow_high_precision_mv = d->uh.allow_high_precision_mv;
  mc->ref_frame_sign_bias = d->uh.ref_frame_sign_bias;
  mc->y_modes = d->y_modes;
  mc->ref_frames = d->ref_frames;
  mc->mvs = d->mvs;
  mc->sub_mvs = d->sub_mvs;
  mc->prev_ref_frames = d->prev_ref_frames;
  mc->prev_mvs = d->prev_mvs;
}

int vp9_dec_read_mode_info(struct vp9_decoder *d, uint32_t r, uint32_t c,
                           uint8_t subsize) {
  uint32_t au = (r > 0u), al = (c > d->mi_col_start);
  d->cur_r = r;
  d->cur_c = c;
  d->cur_subsize = subsize;
  d->cur_avail_u = (int)au;
  d->cur_avail_l = (int)al;
  d->cur_interp = d->uh.interp_filter;
  vp9_dec_zero(d->cur_block_mvs, sizeof(d->cur_block_mvs));

  if (d->frame_is_intra) {
    /* intra_frame_mode_info (§6.4.6) */
    d->cur_seg = (d->uh.seg_enabled && d->uh.seg_update_map)
                     ? (uint8_t)vp9_bool_read_tree(&d->bd, vp9_segment_tree,
                                                   d->uh.seg_tree_probs, 0)
                     : 0u;
    dm_read_skip(d);
    dm_read_tx_size(d, 1);
    d->cur_ref[0] = VP9_REF_INTRA;
    d->cur_ref[1] = VP9_REF_NONE;
    d->cur_is_inter = 0;
    if (subsize >= VP9_BLOCK_8X8) {
      uint8_t ab = au ? d->sub_modes[((r - 1u) * d->mi_cols + c) * 4u + 2u] : 0u;
      uint8_t lf = al ? d->sub_modes[(r * d->mi_cols + (c - 1u)) * 4u + 1u] : 0u;
      int m = vp9_bool_read_tree(&d->bd, vp9_intra_mode_tree,
                                 vp9_kf_y_mode_probs[ab][lf], 0);
      d->cur_y_mode = (uint8_t)m;
      d->cur_block_sub[0] = d->cur_block_sub[1] = (uint8_t)m;
      d->cur_block_sub[2] = d->cur_block_sub[3] = (uint8_t)m;
    } else {
      uint32_t n4w = vp9_num_4x4_w[subsize], n4h = vp9_num_4x4_h[subsize];
      uint32_t idy, idx, y2, x2;
      int m = 0;
      for (idy = 0u; idy < 2u; idy += n4h) {
        for (idx = 0u; idx < 2u; idx += n4w) {
          uint8_t ab = idy ? d->cur_block_sub[idx]
                           : (au ? d->sub_modes[((r - 1u) * d->mi_cols + c) * 4u + 2u + idx] : 0u);
          uint8_t lf = idx ? d->cur_block_sub[idy * 2u]
                           : (al ? d->sub_modes[(r * d->mi_cols + (c - 1u)) * 4u + 1u + idy * 2u] : 0u);
          m = vp9_bool_read_tree(&d->bd, vp9_intra_mode_tree,
                                 vp9_kf_y_mode_probs[ab][lf], 0);
          for (y2 = 0u; y2 < n4h; ++y2)
            for (x2 = 0u; x2 < n4w; ++x2)
              d->cur_block_sub[(idy + y2) * 2u + idx + x2] = (uint8_t)m;
        }
      }
      d->cur_y_mode = (uint8_t)m;
    }
    d->cur_uv_mode = (uint8_t)vp9_bool_read_tree(
        &d->bd, vp9_intra_mode_tree, vp9_kf_uv_mode_probs[d->cur_y_mode], 0);
    return vp9_bool_error(&d->bd) ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_OK;
  }

  /* inter_frame_mode_info (§6.4.11) */
  {
    int8_t lr[2] = { VP9_REF_INTRA, VP9_REF_NONE };
    int8_t ar[2] = { VP9_REF_INTRA, VP9_REF_NONE };
    int li, ai, ls, as;
    if (al) {
      size_t ml = (size_t)r * d->mi_cols + (c - 1u);
      lr[0] = d->ref_frames[ml * 2u];
      lr[1] = d->ref_frames[ml * 2u + 1u];
    }
    if (au) {
      size_t ma = (size_t)(r - 1u) * d->mi_cols + c;
      ar[0] = d->ref_frames[ma * 2u];
      ar[1] = d->ref_frames[ma * 2u + 1u];
    }
    li = (lr[0] <= VP9_REF_INTRA);
    ai = (ar[0] <= VP9_REF_INTRA);
    ls = (lr[1] <= VP9_REF_NONE);
    as = (ar[1] <= VP9_REF_NONE);

    /* inter_segment_id (§6.4.12) */
    if (d->uh.seg_enabled) {
      uint8_t pred = dm_get_predicted_seg(d, r, c, subsize);
      if (d->uh.seg_update_map) {
        if (d->uh.seg_temporal_update) {
          int ctx = (int)d->left_seg_pred[r] + (int)d->above_seg_pred[c];
          int sp = vp9_bool_read(&d->bd, d->uh.seg_pred_prob[ctx]);
          uint32_t i;
          d->cur_seg = sp ? pred
                          : (uint8_t)vp9_bool_read_tree(&d->bd, vp9_segment_tree,
                                                        d->uh.seg_tree_probs, 0);
          for (i = 0u; i < vp9_num_8x8_w[subsize]; ++i) d->above_seg_pred[c + i] = (uint8_t)sp;
          for (i = 0u; i < vp9_num_8x8_h[subsize]; ++i) d->left_seg_pred[r + i] = (uint8_t)sp;
        } else {
          d->cur_seg = (uint8_t)vp9_bool_read_tree(&d->bd, vp9_segment_tree,
                                                   d->uh.seg_tree_probs, 0);
        }
      } else {
        d->cur_seg = pred;
      }
    } else {
      d->cur_seg = 0u;
    }

    dm_read_skip(d);
    /* is_inter (§6.4.13) */
    if (vp9_dec_seg_active(&d->uh, d->cur_seg, VP9_SEG_LVL_REF_FRAME)) {
      d->cur_is_inter = (d->uh.seg_feature_data[d->cur_seg][VP9_SEG_LVL_REF_FRAME] != VP9_REF_INTRA);
    } else {
      int ctx = (au && al) ? ((li && ai) ? 3 : (li || ai))
                           : ((au || al) ? (2 * (au ? ai : li)) : 0);
      d->cur_is_inter = dm_read_bool_cnt(d, d->cur_probs->is_inter_probs[ctx],
                                         d->counts->is_inter[ctx]);
    }
    dm_read_tx_size(d, !d->cur_skip || !d->cur_is_inter);

    if (!d->cur_is_inter) {
      /* intra_block_mode_info (§6.4.15) */
      static const uint8_t k_sg[13] = { 0,0,0, 1,1,1, 2,2,2, 3,3,3,3 };
      d->cur_ref[0] = VP9_REF_INTRA;
      d->cur_ref[1] = VP9_REF_NONE;
      if (subsize >= VP9_BLOCK_8X8) {
        int sg = (int)k_sg[subsize];
        int m = dm_read_tree_cnt(d, vp9_intra_mode_tree,
                                 d->cur_probs->y_mode_probs[sg],
                                 d->counts->intra_mode[sg]);
        d->cur_y_mode = (uint8_t)m;
        d->cur_block_sub[0] = d->cur_block_sub[1] = (uint8_t)m;
        d->cur_block_sub[2] = d->cur_block_sub[3] = (uint8_t)m;
      } else {
        uint32_t n4w = vp9_num_4x4_w[subsize], n4h = vp9_num_4x4_h[subsize];
        uint32_t idy, idx, y2, x2;
        int m = 0;
        for (idy = 0u; idy < 2u; idy += n4h) {
          for (idx = 0u; idx < 2u; idx += n4w) {
            m = dm_read_tree_cnt(d, vp9_intra_mode_tree,
                                 d->cur_probs->y_mode_probs[0],
                                 d->counts->intra_mode[0]);
            for (y2 = 0u; y2 < n4h; ++y2)
              for (x2 = 0u; x2 < n4w; ++x2)
                d->cur_block_sub[(idy + y2) * 2u + idx + x2] = (uint8_t)m;
          }
        }
        d->cur_y_mode = (uint8_t)m;
      }
      d->cur_uv_mode = (uint8_t)dm_read_tree_cnt(
          d, vp9_intra_mode_tree, d->cur_probs->uv_mode_probs[d->cur_y_mode],
          d->counts->uv_mode[d->cur_y_mode]);
      return vp9_bool_error(&d->bd) ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_OK;
    }

    /* inter_block_mode_info (§6.4.16) */
    if (vp9_dec_seg_active(&d->uh, d->cur_seg, VP9_SEG_LVL_REF_FRAME)) {
      d->cur_ref[0] = (int8_t)d->uh.seg_feature_data[d->cur_seg][VP9_SEG_LVL_REF_FRAME];
      d->cur_ref[1] = VP9_REF_NONE;
    } else {
      int comp_mode;
      if (d->ref_mode == VP9_REFERENCE_MODE_SELECT) {
        int ctx = dm_comp_mode_ctx((int)au, (int)al, ai, li, as, ls,
                                   ar[0], lr[0], d->comp_fixed_ref);
        comp_mode = dm_read_bool_cnt(d, d->cur_probs->comp_mode_prob[ctx],
                                     d->counts->comp_mode[ctx]);
      } else {
        comp_mode = (int)d->ref_mode;
      }
      if (comp_mode == VP9_COMPOUND_REFERENCE) {
        int fix_idx = (int)d->uh.ref_frame_sign_bias[d->comp_fixed_ref];
        int ctx = dm_comp_ref_ctx((int)au, (int)al, ai, li, as, ls, ar, lr,
                                  d->comp_fixed_ref, d->comp_var_ref, !fix_idx);
        int cr = dm_read_bool_cnt(d, d->cur_probs->comp_ref_prob[ctx],
                                  d->counts->comp_ref[ctx]);
        d->cur_ref[fix_idx] = d->comp_fixed_ref;
        d->cur_ref[!fix_idx] = d->comp_var_ref[cr];
      } else {
        int ctx1 = dm_sref_p1_ctx((int)au, (int)al, ai, li, as, ls, ar, lr);
        int p1 = dm_read_bool_cnt(d, d->cur_probs->single_ref_prob[ctx1][0],
                                  d->counts->single_ref[ctx1][0]);
        if (p1) {
          int ctx2 = dm_sref_p2_ctx((int)au, (int)al, ai, li, as, ls, ar, lr);
          int p2 = dm_read_bool_cnt(d, d->cur_probs->single_ref_prob[ctx2][1],
                                    d->counts->single_ref[ctx2][1]);
          d->cur_ref[0] = p2 ? VP9_REF_ALTREF : VP9_REF_GOLDEN;
        } else {
          d->cur_ref[0] = VP9_REF_LAST;
        }
        d->cur_ref[1] = VP9_REF_NONE;
      }
    }

    {
      struct vp9_mv_ctx mc;
      int j, is_comp = (d->cur_ref[1] > VP9_REF_INTRA);
      dm_fill_mv_ctx(d, &mc);
      for (j = 0; j < 2; ++j) {
        if (d->cur_ref[j] > VP9_REF_INTRA) {
          struct vp9_mv ref_list[2];
          uint8_t mctx = 0u;
          vp9_inter_find_mv_refs(&mc, d->cur_ref[j], -1, ref_list, &mctx);
          d->cur_mode_ctx[d->cur_ref[j]] = mctx;
          vp9_inter_find_best_ref_mvs(&mc, ref_list, &d->cur_nearest[j],
                                      &d->cur_near[j], &d->cur_best[j]);
        }
      }
      if (vp9_dec_seg_active(&d->uh, d->cur_seg, VP9_SEG_LVL_SKIP)) {
        d->cur_y_mode = VP9_ZEROMV;
      } else if (subsize >= VP9_BLOCK_8X8) {
        int mctx = (int)d->cur_mode_ctx[d->cur_ref[0]];
        int im = dm_read_tree_cnt(d, vp9_inter_mode_tree,
                                  d->cur_probs->inter_mode_probs[mctx],
                                  d->counts->inter_mode[mctx]);
        d->cur_y_mode = (uint8_t)(VP9_NEARESTMV + im);
      }
      if (d->uh.interp_filter == VP9_FILTER_SWITCHABLE) {
        int lf_i = (al && lr[0] > VP9_REF_INTRA)
                       ? (int)d->interp_filters[r * d->mi_cols + (c - 1u)] : 3;
        int ab_i = (au && ar[0] > VP9_REF_INTRA)
                       ? (int)d->interp_filters[(r - 1u) * d->mi_cols + c] : 3;
        int ctx = (lf_i == ab_i) ? lf_i
                  : ((lf_i == 3) ? ab_i : ((ab_i == 3) ? lf_i : 3));
        d->cur_interp = (uint8_t)dm_read_tree_cnt(
            d, vp9_interp_filter_tree, d->cur_probs->interp_filter_probs[ctx],
            d->counts->interp_filter[ctx]);
      } else {
        d->cur_interp = d->uh.interp_filter;
      }

      if (subsize < VP9_BLOCK_8X8) {
        uint32_t n4w = vp9_num_4x4_w[subsize], n4h = vp9_num_4x4_h[subsize];
        uint32_t idy, idx, y2, x2;
        int mctx = (int)d->cur_mode_ctx[d->cur_ref[0]];
        for (idy = 0u; idy < 2u; idy += n4h) {
          for (idx = 0u; idx < 2u; idx += n4w) {
            int im = dm_read_tree_cnt(d, vp9_inter_mode_tree,
                                      d->cur_probs->inter_mode_probs[mctx],
                                      d->counts->inter_mode[mctx]);
            struct vp9_mv mv[2];
            int rl, blk = (int)(idy * 2u + idx);
            mv[0].row = mv[0].col = mv[1].row = mv[1].col = 0;
            d->cur_y_mode = (uint8_t)(VP9_NEARESTMV + im);
            if (d->cur_y_mode == VP9_NEARESTMV || d->cur_y_mode == VP9_NEARMV) {
              for (rl = 0; rl < 1 + is_comp; ++rl) {
                vp9_inter_append_sub8x8_mvs(&mc, blk, d->cur_ref[rl],
                                            d->cur_block_mvs[rl],
                                            &d->cur_nearest[rl], &d->cur_near[rl]);
              }
            }
            for (rl = 0; rl < 1 + is_comp; ++rl) {
              if (d->cur_y_mode == VP9_NEWMV) mv[rl] = dm_read_mv(d, rl);
              else if (d->cur_y_mode == VP9_NEARESTMV) mv[rl] = d->cur_nearest[rl];
              else if (d->cur_y_mode == VP9_NEARMV) mv[rl] = d->cur_near[rl];
            }
            for (y2 = 0u; y2 < n4h; ++y2) {
              for (x2 = 0u; x2 < n4w; ++x2) {
                int b = (int)((idy + y2) * 2u + idx + x2);
                for (rl = 0; rl < 1 + is_comp; ++rl) d->cur_block_mvs[rl][b] = mv[rl];
              }
            }
          }
        }
      } else {
        struct vp9_mv mv[2];
        int rl, b;
        mv[0].row = mv[0].col = mv[1].row = mv[1].col = 0;
        for (rl = 0; rl < 1 + is_comp; ++rl) {
          if (d->cur_y_mode == VP9_NEWMV) mv[rl] = dm_read_mv(d, rl);
          else if (d->cur_y_mode == VP9_NEARESTMV) mv[rl] = d->cur_nearest[rl];
          else if (d->cur_y_mode == VP9_NEARMV) mv[rl] = d->cur_near[rl];
          for (b = 0; b < 4; ++b) d->cur_block_mvs[rl][b] = mv[rl];
        }
      }
    }
  }
  return vp9_bool_error(&d->bd) ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_OK;
}

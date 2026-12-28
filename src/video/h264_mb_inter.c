#include "internal/h264_mb_internal.h"

/* Z-order 4x4 block (bx, by) within a 16x16 MB */
static const uint8_t k_blk_bx[16] = {0,1,0,1, 2,3,2,3, 0,1,0,1, 2,3,2,3};
static const uint8_t k_blk_by[16] = {0,0,1,1, 0,0,1,1, 2,2,3,3, 2,2,3,3};

static const uint8_t k_cbp_inter[48] = {
    0,16,1,2,4,8,32,3,5,10,12,15,47,7,11,13,
    14,6,9,31,35,37,42,44,33,34,36,40,39,43,45,46,
    17,18,20,24,19,21,26,28,23,27,29,30,22,25,38,41
};

/* ITU-T H.264 Table 7-14: B-slice MB prediction flags (bit0=L0, bit1=L1) */
static const uint8_t k_b_mb_flags[22][2] = {
    {0,0}, /* 0: B_Direct_16x16 */
    {1,0}, /* 1: B_L0_16x16 */
    {2,0}, /* 2: B_L1_16x16 */
    {3,0}, /* 3: B_Bi_16x16 */
    {1,1}, {1,1}, /* 4,5: L0_L0 */
    {2,2}, {2,2}, /* 6,7: L1_L1 */
    {1,2}, {1,2}, /* 8,9: L0_L1 */
    {2,1}, {2,1}, /* 10,11: L1_L0 */
    {1,3}, {1,3}, /* 12,13: L0_Bi */
    {2,3}, {2,3}, /* 14,15: L1_Bi */
    {3,1}, {3,1}, /* 16,17: Bi_L0 */
    {3,2}, {3,2}, /* 18,19: Bi_L1 */
    {3,3}, {3,3}  /* 20,21: Bi_Bi */
};

/* ITU-T H.264 Table 7-18: B sub_mb_type pred flag (bit0=L0, bit1=L1), cnt, bw4, bh4 */
static const uint8_t k_b_sub_info[13][4] = {
    {0, 1, 2, 2}, /* 0: B_Direct_8x8 */
    {1, 1, 2, 2}, /* 1: B_L0_8x8 */
    {2, 1, 2, 2}, /* 2: B_L1_8x8 */
    {3, 1, 2, 2}, /* 3: B_Bi_8x8 */
    {1, 2, 2, 1}, /* 4: B_L0_8x4 */
    {1, 2, 1, 2}, /* 5: B_L0_4x8 */
    {2, 2, 2, 1}, /* 6: B_L1_8x4 */
    {2, 2, 1, 2}, /* 7: B_L1_4x8 */
    {3, 2, 2, 1}, /* 8: B_Bi_8x4 */
    {3, 2, 1, 2}, /* 9: B_Bi_4x8 */
    {1, 4, 1, 1}, /* 10: B_L0_4x4 */
    {2, 4, 1, 1}, /* 11: B_L1_4x4 */
    {3, 4, 1, 1}  /* 12: B_Bi_4x4 */
};

static int16_t median3(int16_t a, int16_t b, int16_t c) {
  if (a > b) { int16_t t = a; a = b; b = t; }
  if (b > c) { b = c; if (a > b) b = a; }
  return b;
}

static void read_neighbor_mv(const struct h264_dec *dec, uint32_t mbx,
                             uint32_t mby, uint16_t cur_mask, int list,
                             int nx, int ny, int *avail, int8_t *ref,
                             int16_t *mx, int16_t *my) {
  int32_t tmbx = (int32_t)mbx, tmby = (int32_t)mby;
  int bx = nx, by = ny;
  *avail = 0; *ref = -1; *mx = 0; *my = 0;
  if (bx < 0) { tmbx--; bx += 4; }
  else if (bx >= 4) { tmbx++; bx -= 4; }
  if (by < 0) { tmby--; by += 4; }
  if (tmbx == (int32_t)mbx && tmby == (int32_t)mby) {
    if ((cur_mask & (uint16_t)(1u << (by * 4 + bx))) == 0u) return;
  } else {
    if (tmby > (int32_t)mby || (tmby == (int32_t)mby && tmbx > (int32_t)mbx))
      return;
    if (!h264_mb_avail(dec, tmbx, tmby)) return;
  }
  {
    const struct h264_mb_state *m =
        &dec->mbs[(uint32_t)tmby * dec->mb_w + (uint32_t)tmbx];
    *avail = 1;
    if (!m->is_intra) {
      int p8 = ((by >> 1) << 1) | (bx >> 1);
      *ref = m->ref_idx[list][p8];
      if (*ref >= 0) {
        *mx = m->mv_x[list][by * 4 + bx];
        *my = m->mv_y[list][by * 4 + bx];
      }
    }
  }
}

static void predict_mv(const struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       uint16_t cur_mask, int list, int bx, int by, int bw4,
                       int bh4, int8_t ref_idx, int16_t *pmx, int16_t *pmy) {
  int avA, avB, avC;
  int8_t rA, rB, rC;
  int16_t ax, ay, bxv, byv, cx, cy;
  read_neighbor_mv(dec, mbx, mby, cur_mask, list, bx - 1, by, &avA, &rA, &ax, &ay);
  read_neighbor_mv(dec, mbx, mby, cur_mask, list, bx, by - 1, &avB, &rB, &bxv, &byv);
  read_neighbor_mv(dec, mbx, mby, cur_mask, list, bx + bw4, by - 1, &avC, &rC, &cx, &cy);
  if (!avC) {
    read_neighbor_mv(dec, mbx, mby, cur_mask, list, bx - 1, by - 1, &avC, &rC, &cx, &cy);
  }
  if (bw4 == 4 && bh4 == 2) {
    if (by == 0 && avB && rB == ref_idx) { *pmx = bxv; *pmy = byv; return; }
    if (by == 2 && avA && rA == ref_idx) { *pmx = ax; *pmy = ay; return; }
  } else if (bw4 == 2 && bh4 == 4) {
    if (bx == 0 && avA && rA == ref_idx) { *pmx = ax; *pmy = ay; return; }
    if (bx == 2 && avC && rC == ref_idx) { *pmx = cx; *pmy = cy; return; }
  }
  if (!avB && !avC && avA) { *pmx = ax; *pmy = ay; return; }
  {
    int mA = (avA && rA == ref_idx) ? 1 : 0;
    int mB = (avB && rB == ref_idx) ? 1 : 0;
    int mC = (avC && rC == ref_idx) ? 1 : 0;
    if (mA + mB + mC == 1) {
      if (mA) { *pmx = ax; *pmy = ay; }
      else if (mB) { *pmx = bxv; *pmy = byv; }
      else { *pmx = cx; *pmy = cy; }
      return;
    }
  }
  *pmx = median3(ax, bxv, cx);
  *pmy = median3(ay, byv, cy);
}

void h264_predict_pskip_mv(const struct h264_dec *dec, uint32_t mbx,
                             uint32_t mby, int16_t *pmx, int16_t *pmy) {
  int avA, avB;
  int8_t rA, rB;
  int16_t ax, ay, bxv, byv;
  read_neighbor_mv(dec, mbx, mby, 0u, 0, -1, 0, &avA, &rA, &ax, &ay);
  read_neighbor_mv(dec, mbx, mby, 0u, 0, 0, -1, &avB, &rB, &bxv, &byv);
  if (!avA || !avB || (rA == 0 && ax == 0 && ay == 0) ||
      (rB == 0 && bxv == 0 && byv == 0)) {
    *pmx = 0; *pmy = 0; return;
  }
  predict_mv(dec, mbx, mby, 0u, 0, 0, 0, 4, 4, 0, pmx, pmy);
}

void h264_fill_mv_rect(struct h264_mb_state *mb, uint16_t *mask, int list,
                         int bx, int by, int bw4, int bh4, int8_t ref_idx,
                         int16_t mx, int16_t my, uint16_t ax, uint16_t ay) {
  int x, y;
  for (y = by; y < by + bh4; ++y) {
    for (x = bx; x < bx + bw4; ++x) {
      int idx = y * 4 + x;
      mb->mv_x[list][idx] = mx;
      mb->mv_y[list][idx] = my;
      mb->mvd_x[list][idx] = ax;
      mb->mvd_y[list][idx] = ay;
      mb->ref_idx[list][((y >> 1) << 1) | (x >> 1)] = ref_idx;
      *mask |= (uint16_t)(1u << idx);
    }
  }
}

static void mc_rect_single_buf(const struct h264_dec *dec, int list,
                               uint32_t mbx, uint32_t mby, int bx, int by,
                               int bw4, int bh4, int8_t ref_idx, int16_t mx,
                               int16_t my, uint8_t *yd, uint8_t *cbd,
                               uint8_t *crd, uint32_t ys, uint32_t cs) {
  uint32_t rcnt = list ? dec->ref_l1_count : dec->ref_l0_count;
  uint32_t ridx = (ref_idx >= 0 && (uint32_t)ref_idx < rcnt) ? (uint32_t)ref_idx : 0u;
  const struct h264_frame *rf =
      rcnt > 0u ? (list ? dec->ref_l1[ridx] : dec->ref_l0[ridx]) : &dec->cur;
  uint32_t px = mbx * 16u + (uint32_t)bx * 4u;
  uint32_t py = mby * 16u + (uint32_t)by * 4u;
  int32_t luma_xq = (int32_t)px * 4 + (int32_t)mx;
  int32_t luma_yq = (int32_t)py * 4 + (int32_t)my;
  uint32_t cx = mbx * 8u + (uint32_t)bx * 2u;
  uint32_t cy = mby * 8u + (uint32_t)by * 2u;
  int32_t chr_xe = (int32_t)cx * 8 + (int32_t)mx;
  int32_t chr_ye = (int32_t)cy * 8 + (int32_t)my;

  h264_mc_luma(yd, ys, rf->y, dec->pic_w, dec->pic_h, luma_xq, luma_yq,
               bw4 * 4, bh4 * 4);
  h264_mc_chroma(cbd, cs, rf->cb, dec->uv_w, dec->uv_h, chr_xe, chr_ye,
                 bw4 * 2, bh4 * 2);
  h264_mc_chroma(crd, cs, rf->cr, dec->uv_w, dec->uv_h, chr_xe, chr_ye,
                 bw4 * 2, bh4 * 2);
}

void h264_mc_rect_pred(struct h264_dec *dec, const struct h264_slice_hdr *sh,
                         uint32_t mbx, uint32_t mby, int bx, int by,
                         int bw4, int bh4, int8_t r0, int16_t m0x, int16_t m0y,
                         int8_t r1, int16_t m1x, int16_t m1y) {
  uint32_t px = mbx * 16u + (uint32_t)bx * 4u;
  uint32_t py = mby * 16u + (uint32_t)by * 4u;
  uint32_t cx = mbx * 8u + (uint32_t)bx * 2u;
  uint32_t cy = mby * 8u + (uint32_t)by * 2u;
  uint8_t *yd = dec->cur.y + py * dec->pic_w + px;
  uint8_t *cbd = dec->cur.cb + cy * dec->uv_w + cx;
  uint8_t *crd = dec->cur.cr + cy * dec->uv_w + cx;
  int lw = bw4 * 4, lh = bh4 * 4, cw = bw4 * 2, ch = bh4 * 2;
  int use_exp = sh->has_pwt &&
                ((sh->slice_type == H264_SLICE_P && dec->active_pps->weighted_pred) ||
                 (sh->slice_type == H264_SLICE_B && dec->active_pps->weighted_bipred_idc == 1u));
  int use_imp = (sh->slice_type == H264_SLICE_B &&
                 dec->active_pps->weighted_bipred_idc == 2u);

  if (r0 >= 0 && r1 < 0) {
    mc_rect_single_buf(dec, 0, mbx, mby, bx, by, bw4, bh4, r0, m0x, m0y,
                       yd, cbd, crd, dec->pic_w, dec->uv_w);
    if (use_exp && (uint32_t)r0 < H264_MAX_REFS) {
      h264_weight_uni(yd, dec->pic_w, lw, lh, sh->pwt.luma_log2_denom,
                      sh->pwt.luma_w[0][r0], sh->pwt.luma_o[0][r0]);
      h264_weight_uni(cbd, dec->uv_w, cw, ch, sh->pwt.chroma_log2_denom,
                      sh->pwt.chroma_w[0][r0][0], sh->pwt.chroma_o[0][r0][0]);
      h264_weight_uni(crd, dec->uv_w, cw, ch, sh->pwt.chroma_log2_denom,
                      sh->pwt.chroma_w[0][r0][1], sh->pwt.chroma_o[0][r0][1]);
    }
  } else if (r1 >= 0 && r0 < 0) {
    mc_rect_single_buf(dec, 1, mbx, mby, bx, by, bw4, bh4, r1, m1x, m1y,
                       yd, cbd, crd, dec->pic_w, dec->uv_w);
    if (use_exp && (uint32_t)r1 < H264_MAX_REFS) {
      h264_weight_uni(yd, dec->pic_w, lw, lh, sh->pwt.luma_log2_denom,
                      sh->pwt.luma_w[1][r1], sh->pwt.luma_o[1][r1]);
      h264_weight_uni(cbd, dec->uv_w, cw, ch, sh->pwt.chroma_log2_denom,
                      sh->pwt.chroma_w[1][r1][0], sh->pwt.chroma_o[1][r1][0]);
      h264_weight_uni(crd, dec->uv_w, cw, ch, sh->pwt.chroma_log2_denom,
                      sh->pwt.chroma_w[1][r1][1], sh->pwt.chroma_o[1][r1][1]);
    }
  } else if (r0 >= 0 && r1 >= 0) {
    uint8_t p0y[256], p1y[256], p0u[64], p1u[64], p0v[64], p1v[64];
    mc_rect_single_buf(dec, 0, mbx, mby, bx, by, bw4, bh4, r0, m0x, m0y,
                       p0y, p0u, p0v, 16u, 8u);
    mc_rect_single_buf(dec, 1, mbx, mby, bx, by, bw4, bh4, r1, m1x, m1y,
                       p1y, p1u, p1v, 16u, 8u);
    if (use_imp && (uint32_t)r0 < H264_MAX_REFS && (uint32_t)r1 < H264_MAX_REFS) {
      int32_t w0 = dec->imp_w0[r0][r1], w1 = dec->imp_w1[r0][r1];
      h264_weight_bi(yd, dec->pic_w, p0y, p1y, 16u, lw, lh, 5, w0, 0, w1, 0, 1);
      h264_weight_bi(cbd, dec->uv_w, p0u, p1u, 8u, cw, ch, 5, w0, 0, w1, 0, 1);
      h264_weight_bi(crd, dec->uv_w, p0v, p1v, 8u, cw, ch, 5, w0, 0, w1, 0, 1);
    } else if (use_exp && (uint32_t)r0 < H264_MAX_REFS && (uint32_t)r1 < H264_MAX_REFS) {
      h264_weight_bi(yd, dec->pic_w, p0y, p1y, 16u, lw, lh, sh->pwt.luma_log2_denom,
                     sh->pwt.luma_w[0][r0], sh->pwt.luma_o[0][r0],
                     sh->pwt.luma_w[1][r1], sh->pwt.luma_o[1][r1], 0);
      h264_weight_bi(cbd, dec->uv_w, p0u, p1u, 8u, cw, ch, sh->pwt.chroma_log2_denom,
                     sh->pwt.chroma_w[0][r0][0], sh->pwt.chroma_o[0][r0][0],
                     sh->pwt.chroma_w[1][r1][0], sh->pwt.chroma_o[1][r1][0], 0);
      h264_weight_bi(crd, dec->uv_w, p0v, p1v, 8u, cw, ch, sh->pwt.chroma_log2_denom,
                     sh->pwt.chroma_w[0][r0][1], sh->pwt.chroma_o[0][r0][1],
                     sh->pwt.chroma_w[1][r1][1], sh->pwt.chroma_o[1][r1][1], 0);
    } else {
      h264_avg_bi(yd, dec->pic_w, p0y, p1y, 16u, lw, lh);
      h264_avg_bi(cbd, dec->uv_w, p0u, p1u, 8u, cw, ch);
      h264_avg_bi(crd, dec->uv_w, p0v, p1v, 8u, cw, ch);
    }
  }
}

static void derive_b_direct_8x8(struct h264_dec *dec,
                                const struct h264_slice_hdr *sh,
                                uint32_t mbx, uint32_t mby, int qx, int qy,
                                int8_t *out_r0, int16_t *out_m0x, int16_t *out_m0y,
                                int8_t *out_r1, int16_t *out_m1x, int16_t *out_m1y) {
  const struct h264_frame *col = (dec->ref_l1_count > 0u) ? dec->ref_l1[0] : 0;
  int bx = qx * 2, by = qy * 2;
  int inf = dec->active_sps->direct_8x8_inference ? 1 : 0;
  int col_bx = inf ? (qx ? 3 : 0) : bx;
  int col_by = inf ? (qy ? 3 : 0) : by;
  size_t cidx = ((size_t)mby * 4u + (uint32_t)col_by) * ((size_t)dec->mb_w * 4u) +
                (size_t)mbx * 4u + (uint32_t)col_bx;

  if (sh->direct_spatial_mv_pred_flag) {
    int8_t r0 = -1, r1 = -1;
    int list;
    for (list = 0; list < 2; ++list) {
      int avA, avB, avC;
      int8_t rA, rB, rC, best = -1;
      int16_t ax, ay, bxv, byv, cx, cy;
      read_neighbor_mv(dec, mbx, mby, 0u, list, -1, 0, &avA, &rA, &ax, &ay);
      read_neighbor_mv(dec, mbx, mby, 0u, list, 0, -1, &avB, &rB, &bxv, &byv);
      read_neighbor_mv(dec, mbx, mby, 0u, list, 4, -1, &avC, &rC, &cx, &cy);
      if (!avC) read_neighbor_mv(dec, mbx, mby, 0u, list, -1, -1, &avC, &rC, &cx, &cy);
      if (avA && rA >= 0 && (best < 0 || rA < best)) best = rA;
      if (avB && rB >= 0 && (best < 0 || rB < best)) best = rB;
      if (avC && rC >= 0 && (best < 0 || rC < best)) best = rC;
      if (list == 0) r0 = best; else r1 = best;
    }
    if (r0 < 0 && r1 < 0) {
      *out_r0 = 0; *out_m0x = 0; *out_m0y = 0;
      *out_r1 = 0; *out_m1x = 0; *out_m1y = 0;
      return;
    }
    {
      int col_zero = 0;
      if (col && col->col_is_intra && (col->col_is_intra[cidx] & 1u) == 0u &&
          (col->col_is_intra[cidx] & 2u) != 0u &&
          col->col_mv_x[cidx] >= -1 && col->col_mv_x[cidx] <= 1 &&
          col->col_mv_y[cidx] >= -1 && col->col_mv_y[cidx] <= 1) {
        col_zero = 1;
      }
      *out_r0 = r0; *out_r1 = r1;
      *out_m0x = 0; *out_m0y = 0; *out_m1x = 0; *out_m1y = 0;
      if (r0 >= 0 && !(col_zero && r0 == 0))
        predict_mv(dec, mbx, mby, 0u, 0, 0, 0, 4, 4, r0, out_m0x, out_m0y);
      if (r1 >= 0 && !(col_zero && r1 == 0))
        predict_mv(dec, mbx, mby, 0u, 1, 0, 0, 4, 4, r1, out_m1x, out_m1y);
    }
    return;
  }

  /* Temporal direct (§8.4.1.2.3) */
  if (!col || !col->col_is_intra || (col->col_is_intra[cidx] & 1u) != 0u) {
    *out_r0 = 0; *out_m0x = 0; *out_m0y = 0;
    *out_r1 = 0; *out_m1x = 0; *out_m1y = 0;
    return;
  }
  {
    int32_t col_poc = col->col_ref_poc[cidx];
    int16_t cmx = col->col_mv_x[cidx], cmy = col->col_mv_y[cidx];
    uint32_t i;
    int8_t r0 = 0;
    int32_t r0_poc = dec->ref_l0_count > 0u ? dec->ref_l0[0]->poc : sh->pic_order_cnt;
    for (i = 0u; i < dec->ref_l0_count; ++i) {
      if (dec->ref_l0[i]->poc == col_poc) {
        r0 = (int8_t)i;
        r0_poc = dec->ref_l0[i]->poc;
        break;
      }
    }
    *out_r0 = r0;
    *out_r1 = 0;
    {
      int32_t tb = h264_clip_i32(sh->pic_order_cnt - r0_poc, -128, 127);
      int32_t td = h264_clip_i32(col->poc - r0_poc, -128, 127);
      if (td == 0) {
        *out_m0x = cmx; *out_m0y = cmy;
        *out_m1x = 0;   *out_m1y = 0;
      } else {
        int32_t at = td < 0 ? -td : td;
        int32_t tx = (16384 + (at >> 1)) / td;
        int32_t dsf = h264_clip_i32((tb * tx + 32) >> 6, -1024, 1023);
        int16_t m0x = (int16_t)((dsf * (int32_t)cmx + 128) >> 8);
        int16_t m0y = (int16_t)((dsf * (int32_t)cmy + 128) >> 8);
        *out_m0x = m0x; *out_m0y = m0y;
        *out_m1x = (int16_t)(m0x - cmx);
        *out_m1y = (int16_t)(m0y - cmy);
      }
    }
  }
}

void h264_decode_b_direct_mb(struct h264_dec *dec,
                               const struct h264_slice_hdr *sh,
                               uint32_t mbx, uint32_t mby, int is_skip) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  uint16_t mask = 0u;
  int q;
  mb->is_direct = 1u;
  mb->is_skip = (uint8_t)is_skip;
  for (q = 0; q < 4; ++q) {
    int qx = q & 1, qy = q >> 1;
    int8_t r0, r1;
    int16_t m0x, m0y, m1x, m1y;
    derive_b_direct_8x8(dec, sh, mbx, mby, qx, qy, &r0, &m0x, &m0y, &r1, &m1x, &m1y);
    h264_fill_mv_rect(mb, &mask, 0, qx * 2, qy * 2, 2, 2, r0, m0x, m0y, 0u, 0u);
    h264_fill_mv_rect(mb, &mask, 1, qx * 2, qy * 2, 2, 2, r1, m1x, m1y, 0u, 0u);
    h264_mc_rect_pred(dec, sh, mbx, mby, qx * 2, qy * 2, 2, 2, r0, m0x, m0y, r1, m1x, m1y);
  }
}

static int decode_inter_residual(struct h264_dec *dec, struct h264_bs *bs,
                                 const struct h264_slice_hdr *sh,
                                 uint32_t mbx, uint32_t mby, int can_8x8,
                                 int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  uint8_t cbp, cbp_luma, cbp_chroma;
  int i, rc;
  if (cabac) {
    cbp = h264_cabac_cbp(dec, mbx, mby, 0);
  } else {
    uint32_t cbp_code = h264_bs_read_ue(bs);
    if (bs->error || cbp_code >= 48u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    cbp = k_cbp_inter[cbp_code];
  }
  mb->cbp = cbp;
  cbp_luma = cbp & 15u;
  cbp_chroma = cbp >> 4;
  mb->cbp_luma = cbp_luma;
  mb->cbp_chroma = cbp_chroma;
  if (cbp_luma != 0u && dec->active_pps->transform_8x8_mode_flag && can_8x8) {
    mb->tx_size_8x8 = (uint8_t)(cabac ? h264_cabac_tx_size_8x8(dec, mbx, mby)
                                      : h264_bs_read_u1(bs));
    if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  if (cbp != 0u) {
    int32_t qd = cabac ? h264_cabac_mb_qp_delta(dec) : h264_bs_read_se(bs);
    if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    *cur_qp = (*cur_qp + qd + 52) % 52;
  } else if (cabac) {
    dec->last_mb_qp_delta_nz = 0;
  }
  mb->qp = (uint8_t)*cur_qp;

  if (mb->tx_size_8x8) {
    int q8;
    for (q8 = 0; q8 < 4; ++q8) {
      if (cbp_luma & (1u << q8)) {
        int qx = q8 & 1, qy = q8 >> 1;
        int bx = qx * 2, by = qy * 2;
        int16_t coeff[64];
        uint8_t nz = 0u;
        if (cabac) {
          rc = h264_cabac_decode_block_8x8(dec, coeff, &nz);
          if (rc != CAPY_VIDEO_OK) return rc;
          mb->nz_y[by * 4 + bx] = nz;
          mb->nz_y[by * 4 + bx + 1] = nz;
          mb->nz_y[(by + 1) * 4 + bx] = nz;
          mb->nz_y[(by + 1) * 4 + bx + 1] = nz;
          mb->cbf_y[by * 4 + bx] = (nz > 0u) ? 1u : 0u;
          mb->cbf_y[by * 4 + bx + 1] = (nz > 0u) ? 1u : 0u;
          mb->cbf_y[(by + 1) * 4 + bx] = (nz > 0u) ? 1u : 0u;
          mb->cbf_y[(by + 1) * 4 + bx + 1] = (nz > 0u) ? 1u : 0u;
        } else {
          rc = h264_cavlc_decode_block_8x8(dec, bs, mbx, mby, q8, coeff, &nz);
          if (rc != CAPY_VIDEO_OK) return rc;
        }
        if (nz > 0u) {
          uint8_t *dst = dec->cur.y + (mby * 16u + (uint32_t)qy * 8u) * dec->pic_w +
                         mbx * 16u + (uint32_t)qx * 8u;
          h264_idct8x8_add(dst, dec->pic_w, coeff, *cur_qp, dec->scale8x8[1]);
        }
      }
    }
  } else for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    if (cbp_luma & (1u << (i >> 2))) {
      int16_t coeff[16];
      uint8_t nz = 0u;
      rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 2, by * 4 + bx, 0, 16,
                                 coeff, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_y[by * 4 + bx] = nz;
      if (nz > 0u) {
        uint8_t *dst = dec->cur.y + (mby * 16u + (uint32_t)by * 4u) * dec->pic_w +
                       mbx * 16u + (uint32_t)bx * 4u;
        if (dec->use_scaling_matrix) {
          h264_idct4x4_add_scaled(dst, dec->pic_w, coeff, *cur_qp, 0, 0,
                                  dec->scale4x4[3]);
        } else {
          h264_idct4x4_add(dst, dec->pic_w, coeff, *cur_qp, 0, 0);
        }
      }
    }
  }
  return h264_decode_chroma_residual(dec, bs, sh, mbx, mby, (int)cbp_chroma, *cur_qp);
}

static int16_t read_mvd_comp(struct h264_dec *dec, struct h264_bs *bs,
                             uint32_t mbx, uint32_t mby, uint16_t mask,
                             int list, int bx, int by, int comp, uint16_t *abs_out) {
  if (dec->active_pps->entropy_coding_mode) {
    return h264_cabac_mvd(dec, mbx, mby, mask, list, bx, by, comp, abs_out);
  }
  {
    int32_t v = h264_bs_read_se(bs);
    if (abs_out) *abs_out = (uint16_t)(v < 0 ? -v : v);
    return (int16_t)v;
  }
}

static int8_t read_ref_idx(struct h264_dec *dec, struct h264_bs *bs,
                           const struct h264_slice_hdr *sh, uint32_t mbx,
                           uint32_t mby, uint16_t mask, int list, int bx,
                           int by) {
  uint32_t active = list ? (uint32_t)sh->num_ref_idx_l1_active
                         : (uint32_t)sh->num_ref_idx_l0_active;
  if (active <= 1u) return 0;
  if (dec->active_pps->entropy_coding_mode) {
    return (int8_t)h264_cabac_ref_idx(dec, mbx, mby, mask, list, bx, by);
  }
  return (int8_t)h264_bs_read_te(bs, active - 1u);
}

int h264_decode_mb_p(struct h264_dec *dec, struct h264_bs *bs,
                       const struct h264_slice_hdr *sh, uint32_t mbx,
                       uint32_t mby, uint32_t ptype, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  uint16_t mask = 0u;
  int8_t refs[4] = {0, 0, 0, 0};
  int can_8x8 = 1;

  if (ptype == 0u) {
    int16_t pmx = 0, pmy = 0, mx, my, dx, dy;
    uint16_t ax = 0u, ay = 0u;
    refs[0] = read_ref_idx(dec, bs, sh, mbx, mby, mask, 0, 0, 0);
    predict_mv(dec, mbx, mby, mask, 0, 0, 0, 4, 4, refs[0], &pmx, &pmy);
    dx = read_mvd_comp(dec, bs, mbx, mby, mask, 0, 0, 0, 0, &ax);
    dy = read_mvd_comp(dec, bs, mbx, mby, mask, 0, 0, 0, 1, &ay);
    mx = (int16_t)(pmx + dx); my = (int16_t)(pmy + dy);
    if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    h264_fill_mv_rect(mb, &mask, 0, 0, 0, 4, 4, refs[0], mx, my, ax, ay);
    h264_mc_rect_pred(dec, sh, mbx, mby, 0, 0, 4, 4, refs[0], mx, my, -1, 0, 0);
  } else if (ptype == 1u || ptype == 2u) {
    int p;
    for (p = 0; p < 2; ++p) {
      int bx = (ptype == 2u) ? (p * 2) : 0;
      int by = (ptype == 1u) ? (p * 2) : 0;
      refs[p] = read_ref_idx(dec, bs, sh, mbx, mby, mask, 0, bx, by);
      h264_fill_mv_rect(mb, &mask, 0, bx, by, (ptype == 1u) ? 4 : 2,
                   (ptype == 1u) ? 2 : 4, refs[p], 0, 0, 0u, 0u);
    }
    mask = 0u; /* reset mask before MV prediction / MVD decoding */
    for (p = 0; p < 2; ++p) {
      int bx = (ptype == 2u) ? (p * 2) : 0;
      int by = (ptype == 1u) ? (p * 2) : 0;
      int bw4 = (ptype == 1u) ? 4 : 2, bh4 = (ptype == 1u) ? 2 : 4;
      int16_t pmx = 0, pmy = 0, dx, dy, mx, my;
      uint16_t ax = 0u, ay = 0u;
      predict_mv(dec, mbx, mby, mask, 0, bx, by, bw4, bh4, refs[p], &pmx, &pmy);
      dx = read_mvd_comp(dec, bs, mbx, mby, mask, 0, bx, by, 0, &ax);
      dy = read_mvd_comp(dec, bs, mbx, mby, mask, 0, bx, by, 1, &ay);
      mx = (int16_t)(pmx + dx); my = (int16_t)(pmy + dy);
      if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      h264_fill_mv_rect(mb, &mask, 0, bx, by, bw4, bh4, refs[p], mx, my, ax, ay);
      h264_mc_rect_pred(dec, sh, mbx, mby, bx, by, bw4, bh4, refs[p], mx, my, -1, 0, 0);
    }
  } else {
    uint32_t sub_type[4];
    int s;
    for (s = 0; s < 4; ++s) {
      sub_type[s] = cabac ? h264_cabac_sub_mb_type(&dec->cabac, H264_SLICE_P)
                          : h264_bs_read_ue(bs);
      if ((!cabac && bs->error) || sub_type[s] > 3u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      if (sub_type[s] != 0u) can_8x8 = 0;
    }
    if (ptype == 3u) {
      for (s = 0; s < 4; ++s) {
        int sbx = (s & 1) * 2, sby = (s >> 1) * 2;
        refs[s] = read_ref_idx(dec, bs, sh, mbx, mby, mask, 0, sbx, sby);
        h264_fill_mv_rect(mb, &mask, 0, sbx, sby, 2, 2, refs[s], 0, 0, 0u, 0u);
      }
      mask = 0u;
    }
    for (s = 0; s < 4; ++s) {
      int sbx = (s & 1) * 2, sby = (s >> 1) * 2;
      int cnt = (sub_type[s] == 0u) ? 1 : (sub_type[s] == 3u) ? 4 : 2;
      int bw4 = (sub_type[s] == 0u || sub_type[s] == 1u) ? 2 : 1;
      int bh4 = (sub_type[s] == 0u || sub_type[s] == 2u) ? 2 : 1;
      int p;
      for (p = 0; p < cnt; ++p) {
        int px = sbx + ((sub_type[s] == 2u) ? p : (sub_type[s] == 3u) ? (p & 1) : 0);
        int py = sby + ((sub_type[s] == 1u) ? p : (sub_type[s] == 3u) ? (p >> 1) : 0);
        int16_t pmx = 0, pmy = 0, dx, dy, mx, my;
        uint16_t ax = 0u, ay = 0u;
        predict_mv(dec, mbx, mby, mask, 0, px, py, bw4, bh4, refs[s], &pmx, &pmy);
        dx = read_mvd_comp(dec, bs, mbx, mby, mask, 0, px, py, 0, &ax);
        dy = read_mvd_comp(dec, bs, mbx, mby, mask, 0, px, py, 1, &ay);
        mx = (int16_t)(pmx + dx); my = (int16_t)(pmy + dy);
        if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
        h264_fill_mv_rect(mb, &mask, 0, px, py, bw4, bh4, refs[s], mx, my, ax, ay);
        h264_mc_rect_pred(dec, sh, mbx, mby, px, py, bw4, bh4, refs[s], mx, my, -1, 0, 0);
      }
    }
  }
  return decode_inter_residual(dec, bs, sh, mbx, mby, can_8x8, cur_qp);
}

int h264_decode_mb_b(struct h264_dec *dec, struct h264_bs *bs,
                       const struct h264_slice_hdr *sh, uint32_t mbx,
                       uint32_t mby, uint32_t btype, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  uint16_t mask[2] = {0u, 0u};
  int8_t ref[2][4];
  int16_t mvx[2][16], mvy[2][16];
  int list, p, s;

  if (btype == 0u) {
    h264_decode_b_direct_mb(dec, sh, mbx, mby, 0);
    return decode_inter_residual(dec, bs, sh, mbx, mby,
                                 dec->active_sps->direct_8x8_inference != 0u, cur_qp);
  }
  for (list = 0; list < 2; ++list) {
    for (p = 0; p < 4; ++p) ref[list][p] = -1;
  }
  h264_mb_zero(mvx, sizeof(mvx));
  h264_mb_zero(mvy, sizeof(mvy));

  if (btype <= 21u) {
    int npart = (btype <= 3u) ? 1 : 2;
    int is_h = (btype >= 4u && (btype & 1u) == 0u);
    int bw4 = (npart == 1) ? 4 : (is_h ? 4 : 2);
    int bh4 = (npart == 1) ? 4 : (is_h ? 2 : 4);
    for (list = 0; list < 2; ++list) {
      for (p = 0; p < npart; ++p) {
        if (k_b_mb_flags[btype][p] & (1u << list)) {
          int bx = (npart == 2 && !is_h) ? (p * 2) : 0;
          int by = (npart == 2 && is_h) ? (p * 2) : 0;
          ref[list][p] = read_ref_idx(dec, bs, sh, mbx, mby, mask[list], list, bx, by);
          h264_fill_mv_rect(mb, &mask[list], list, bx, by, bw4, bh4, ref[list][p], 0, 0, 0u, 0u);
        } else {
          int bx = (npart == 2 && !is_h) ? (p * 2) : 0;
          int by = (npart == 2 && is_h) ? (p * 2) : 0;
          h264_fill_mv_rect(mb, &mask[list], list, bx, by, bw4, bh4, -1, 0, 0, 0u, 0u);
        }
      }
    }
    mask[0] = 0u; mask[1] = 0u;
    for (list = 0; list < 2; ++list) {
      for (p = 0; p < npart; ++p) {
        if (k_b_mb_flags[btype][p] & (1u << list)) {
          int bx = (npart == 2 && !is_h) ? (p * 2) : 0;
          int by = (npart == 2 && is_h) ? (p * 2) : 0;
          int16_t pmx = 0, pmy = 0, dx, dy;
          uint16_t ax = 0u, ay = 0u;
          predict_mv(dec, mbx, mby, mask[list], list, bx, by, bw4, bh4,
                     ref[list][p], &pmx, &pmy);
          dx = read_mvd_comp(dec, bs, mbx, mby, mask[list], list, bx, by, 0, &ax);
          dy = read_mvd_comp(dec, bs, mbx, mby, mask[list], list, bx, by, 1, &ay);
          mvx[list][p] = (int16_t)(pmx + dx);
          mvy[list][p] = (int16_t)(pmy + dy);
          if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
          h264_fill_mv_rect(mb, &mask[list], list, bx, by, bw4, bh4, ref[list][p],
                       mvx[list][p], mvy[list][p], ax, ay);
        } else {
          int bx = (npart == 2 && !is_h) ? (p * 2) : 0;
          int by = (npart == 2 && is_h) ? (p * 2) : 0;
          h264_fill_mv_rect(mb, &mask[list], list, bx, by, bw4, bh4, -1, 0, 0, 0u, 0u);
        }
      }
    }
    for (p = 0; p < npart; ++p) {
      int bx = (npart == 2 && !is_h) ? (p * 2) : 0;
      int by = (npart == 2 && is_h) ? (p * 2) : 0;
      h264_mc_rect_pred(dec, sh, mbx, mby, bx, by, bw4, bh4,
                   ref[0][p], mvx[0][p], mvy[0][p],
                   ref[1][p], mvx[1][p], mvy[1][p]);
    }
    return decode_inter_residual(dec, bs, sh, mbx, mby, 1, cur_qp);
  }

  /* btype == 22: B_8x8 */
  {
    uint32_t sub_type[4];
    int8_t sr[2][4];
    int16_t smx[2][4][4], smy[2][4][4];
    int can_8x8 = 1;
    for (list = 0; list < 2; ++list) {
      for (s = 0; s < 4; ++s) sr[list][s] = -1;
    }
    h264_mb_zero(smx, sizeof(smx));
    h264_mb_zero(smy, sizeof(smy));
    for (s = 0; s < 4; ++s) {
      sub_type[s] = cabac ? h264_cabac_sub_mb_type(&dec->cabac, H264_SLICE_B)
                          : h264_bs_read_ue(bs);
      if ((!cabac && bs->error) || sub_type[s] > 12u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      if (sub_type[s] > 3u ||
          (sub_type[s] == 0u && !dec->active_sps->direct_8x8_inference)) {
        can_8x8 = 0;
      }
    }
    for (list = 0; list < 2; ++list) {
      for (s = 0; s < 4; ++s) {
        if (k_b_sub_info[sub_type[s]][0] & (1u << list)) {
          int sbx = (s & 1) * 2, sby = (s >> 1) * 2;
          sr[list][s] = read_ref_idx(dec, bs, sh, mbx, mby, mask[list], list, sbx, sby);
          h264_fill_mv_rect(mb, &mask[list], list, sbx, sby, 2, 2, sr[list][s], 0, 0, 0u, 0u);
        }
      }
    }
    mask[0] = 0u; mask[1] = 0u;
    for (s = 0; s < 4; ++s) {
      if (sub_type[s] == 0u) {
        int qx = s & 1, qy = s >> 1;
        mb->direct_8x8_mask |= (uint8_t)(1u << s);
        derive_b_direct_8x8(dec, sh, mbx, mby, qx, qy,
                            &sr[0][s], &smx[0][s][0], &smy[0][s][0],
                            &sr[1][s], &smx[1][s][0], &smy[1][s][0]);
        h264_fill_mv_rect(mb, &mask[0], 0, qx * 2, qy * 2, 2, 2, sr[0][s], smx[0][s][0], smy[0][s][0], 0u, 0u);
        h264_fill_mv_rect(mb, &mask[1], 1, qx * 2, qy * 2, 2, 2, sr[1][s], smx[1][s][0], smy[1][s][0], 0u, 0u);
      }
    }
    for (list = 0; list < 2; ++list) {
      for (s = 0; s < 4; ++s) {
        uint32_t st = sub_type[s];
        int pf = k_b_sub_info[st][0], cnt = k_b_sub_info[st][1];
        int bw4 = k_b_sub_info[st][2], bh4 = k_b_sub_info[st][3];
        int sbx = (s & 1) * 2, sby = (s >> 1) * 2;
        if (!(pf & (1u << list))) {
          if (st != 0u) {
            h264_fill_mv_rect(mb, &mask[list], list, sbx, sby, 2, 2, -1, 0, 0, 0u, 0u);
          }
          continue;
        }
        for (p = 0; p < cnt; ++p) {
          int px = sbx + ((bw4 == 1 && bh4 == 2) ? p : (cnt == 4 ? (p & 1) : 0));
          int py = sby + ((bw4 == 2 && bh4 == 1) ? p : (cnt == 4 ? (p >> 1) : 0));
          int16_t pmx = 0, pmy = 0, dx, dy;
          uint16_t ax = 0u, ay = 0u;
          predict_mv(dec, mbx, mby, mask[list], list, px, py, bw4, bh4,
                     sr[list][s], &pmx, &pmy);
          dx = read_mvd_comp(dec, bs, mbx, mby, mask[list], list, px, py, 0, &ax);
          dy = read_mvd_comp(dec, bs, mbx, mby, mask[list], list, px, py, 1, &ay);
          smx[list][s][p] = (int16_t)(pmx + dx);
          smy[list][s][p] = (int16_t)(pmy + dy);
          if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
          h264_fill_mv_rect(mb, &mask[list], list, px, py, bw4, bh4, sr[list][s],
                       smx[list][s][p], smy[list][s][p], ax, ay);
        }
      }
    }
    for (s = 0; s < 4; ++s) {
      uint32_t st = sub_type[s];
      int cnt = k_b_sub_info[st][1], bw4 = k_b_sub_info[st][2], bh4 = k_b_sub_info[st][3];
      int sbx = (s & 1) * 2, sby = (s >> 1) * 2;
      for (p = 0; p < cnt; ++p) {
        int px = sbx + ((bw4 == 1 && bh4 == 2) ? p : (cnt == 4 ? (p & 1) : 0));
        int py = sby + ((bw4 == 2 && bh4 == 1) ? p : (cnt == 4 ? (p >> 1) : 0));
        h264_mc_rect_pred(dec, sh, mbx, mby, px, py, bw4, bh4,
                     sr[0][s], smx[0][s][p], smy[0][s][p],
                     sr[1][s], smx[1][s][p], smy[1][s][p]);
      }
    }
    return decode_inter_residual(dec, bs, sh, mbx, mby, can_8x8, cur_qp);
  }
}

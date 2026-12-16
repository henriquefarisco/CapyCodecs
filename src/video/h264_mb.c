#include "h264_internal.h"

/* Z-order 4x4 block (bx, by) within a 16x16 MB */
static const uint8_t k_blk_bx[16] = {0,1,0,1, 2,3,2,3, 0,1,0,1, 2,3,2,3};
static const uint8_t k_blk_by[16] = {0,0,1,1, 0,0,1,1, 2,2,3,3, 2,2,3,3};

/* ITU-T H.264 Table 9-4: coded_block_pattern */
static const uint8_t k_cbp_intra[48] = {
    47,31,15,0,23,27,29,30,7,11,13,14,39,43,45,46,
    16,3,5,10,12,19,21,26,28,35,37,42,44,1,2,4,
    8,17,18,20,24,6,9,22,25,32,33,34,36,40,38,41
};

static const uint8_t k_cbp_inter[48] = {
    0,16,1,2,4,8,32,3,5,10,12,15,47,7,11,13,
    14,6,9,31,35,37,42,44,33,34,36,40,39,43,45,46,
    17,18,20,24,19,21,26,28,23,27,29,30,22,25,38,41
};

static void h264_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static int16_t median3(int16_t a, int16_t b, int16_t c) {
  if (a > b) { int16_t t = a; a = b; b = t; }
  if (b > c) { b = c; if (a > b) b = a; }
  return b;
}

static int mb_avail(const struct h264_dec *dec, int32_t x, int32_t y) {
  if (x < 0 || y < 0 || (uint32_t)x >= dec->mb_w || (uint32_t)y >= dec->mb_h) {
    return 0;
  }
  return dec->mbs[(uint32_t)y * dec->mb_w + (uint32_t)x].slice_id ==
         dec->cur_slice_id;
}

static int get_nc_luma(const struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       int bx, int by) {
  int avail_a = 0, avail_b = 0, na = 0, nb = 0;
  if (bx > 0) {
    avail_a = 1;
    na = (int)dec->mbs[mby * dec->mb_w + mbx].nz_y[by * 4 + (bx - 1)];
  } else if (mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    avail_a = 1;
    na = (int)dec->mbs[mby * dec->mb_w + (mbx - 1u)].nz_y[by * 4 + 3];
  }
  if (by > 0) {
    avail_b = 1;
    nb = (int)dec->mbs[mby * dec->mb_w + mbx].nz_y[(by - 1) * 4 + bx];
  } else if (mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
    avail_b = 1;
    nb = (int)dec->mbs[(mby - 1u) * dec->mb_w + mbx].nz_y[12 + bx];
  }
  if (avail_a && avail_b) return (na + nb + 1) >> 1;
  if (avail_a) return na;
  if (avail_b) return nb;
  return 0;
}

static int get_nc_chroma(const struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                         int is_cr, int bx, int by) {
  int avail_a = 0, avail_b = 0, na = 0, nb = 0;
  if (bx > 0) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + mbx];
    avail_a = 1;
    na = (int)(is_cr ? m->nz_cr[by * 2 + 0] : m->nz_cb[by * 2 + 0]);
  } else if (mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + (mbx - 1u)];
    avail_a = 1;
    na = (int)(is_cr ? m->nz_cr[by * 2 + 1] : m->nz_cb[by * 2 + 1]);
  }
  if (by > 0) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + mbx];
    avail_b = 1;
    nb = (int)(is_cr ? m->nz_cr[bx] : m->nz_cb[bx]);
  } else if (mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
    const struct h264_mb_state *m = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
    avail_b = 1;
    nb = (int)(is_cr ? m->nz_cr[2 + bx] : m->nz_cb[2 + bx]);
  }
  if (avail_a && avail_b) return (na + nb + 1) >> 1;
  if (avail_a) return na;
  if (avail_b) return nb;
  return 0;
}

static int get_i4x4_pred_mode(const struct h264_dec *dec, uint32_t mbx,
                              uint32_t mby, int bx, int by) {
  int avail_a = 0, avail_b = 0, ma = 2, mb = 2;
  int cip = (int)dec->active_pps->constrained_intra_pred;
  if (bx > 0) {
    avail_a = 1;
    ma = (int)dec->mbs[mby * dec->mb_w + mbx].intra4x4_mode[by * 4 + (bx - 1)];
  } else if (mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + (mbx - 1u)];
    avail_a = 1;
    ma = (cip && !m->is_intra) ? 2 : (int)m->intra4x4_mode[by * 4 + 3];
  }
  if (by > 0) {
    avail_b = 1;
    mb = (int)dec->mbs[mby * dec->mb_w + mbx].intra4x4_mode[(by - 1) * 4 + bx];
  } else if (mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
    const struct h264_mb_state *m = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
    avail_b = 1;
    mb = (cip && !m->is_intra) ? 2 : (int)m->intra4x4_mode[12 + bx];
  }
  if (!avail_a || !avail_b) return 2;
  return (ma < mb) ? ma : mb;
}

static void read_neighbor_mv(const struct h264_dec *dec, uint32_t mbx,
                             uint32_t mby, uint16_t cur_mask, int nx, int ny,
                             int *avail, int8_t *ref, int16_t *mx, int16_t *my) {
  int32_t tmbx = (int32_t)mbx, tmby = (int32_t)mby;
  int bx = nx, by = ny;
  *avail = 0;
  *ref = -1;
  *mx = 0;
  *my = 0;
  if (bx < 0) { tmbx--; bx += 4; }
  else if (bx >= 4) { tmbx++; bx -= 4; }
  if (by < 0) { tmby--; by += 4; }
  if (tmbx == (int32_t)mbx && tmby == (int32_t)mby) {
    if ((cur_mask & (uint16_t)(1u << (by * 4 + bx))) == 0u) return;
  } else {
    if (tmby > (int32_t)mby || (tmby == (int32_t)mby && tmbx > (int32_t)mbx)) {
      return;
    }
    if (!mb_avail(dec, tmbx, tmby)) return;
  }
  {
    const struct h264_mb_state *m =
        &dec->mbs[(uint32_t)tmby * dec->mb_w + (uint32_t)tmbx];
    *avail = 1;
    if (m->is_intra) {
      *ref = -1;
      *mx = 0;
      *my = 0;
    } else {
      int p8 = ((by >> 1) << 1) | (bx >> 1);
      *ref = m->ref_idx[p8];
      *mx = m->mv_x[by * 4 + bx];
      *my = m->mv_y[by * 4 + bx];
    }
  }
}

static void predict_mv(const struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       uint16_t cur_mask, int bx, int by, int bw4, int bh4,
                       int8_t ref_idx, int16_t *pmx, int16_t *pmy) {
  int avA, avB, avC;
  int8_t rA, rB, rC;
  int16_t ax, ay, bxv, byv, cx, cy;
  read_neighbor_mv(dec, mbx, mby, cur_mask, bx - 1, by, &avA, &rA, &ax, &ay);
  read_neighbor_mv(dec, mbx, mby, cur_mask, bx, by - 1, &avB, &rB, &bxv, &byv);
  read_neighbor_mv(dec, mbx, mby, cur_mask, bx + bw4, by - 1, &avC, &rC, &cx, &cy);
  if (!avC) {
    read_neighbor_mv(dec, mbx, mby, cur_mask, bx - 1, by - 1, &avC, &rC, &cx, &cy);
  }
  if (bw4 == 4 && bh4 == 2) {
    if (by == 0 && avB && rB == ref_idx) { *pmx = bxv; *pmy = byv; return; }
    if (by == 2 && avA && rA == ref_idx) { *pmx = ax; *pmy = ay; return; }
  } else if (bw4 == 2 && bh4 == 4) {
    if (bx == 0 && avA && rA == ref_idx) { *pmx = ax; *pmy = ay; return; }
    if (bx == 2 && avC && rC == ref_idx) { *pmx = cx; *pmy = cy; return; }
  }
  if (!avB && !avC && avA) {
    *pmx = ax;
    *pmy = ay;
    return;
  }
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

static void predict_pskip_mv(const struct h264_dec *dec, uint32_t mbx,
                             uint32_t mby, int16_t *pmx, int16_t *pmy) {
  int avA, avB;
  int8_t rA, rB;
  int16_t ax, ay, bxv, byv;
  read_neighbor_mv(dec, mbx, mby, 0u, -1, 0, &avA, &rA, &ax, &ay);
  read_neighbor_mv(dec, mbx, mby, 0u, 0, -1, &avB, &rB, &bxv, &byv);
  if (!avA || !avB || (rA == 0 && ax == 0 && ay == 0) ||
      (rB == 0 && bxv == 0 && byv == 0)) {
    *pmx = 0;
    *pmy = 0;
    return;
  }
  predict_mv(dec, mbx, mby, 0u, 0, 0, 4, 4, 0, pmx, pmy);
}

static int decode_chroma_residual(struct h264_dec *dec, struct h264_bs *bs,
                                  uint32_t mbx, uint32_t mby, int cbp_chroma,
                                  int32_t qp_y) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int32_t qpc = (int32_t)h264_chroma_qp(qp_y, dec->active_pps->chroma_qp_index_offset);
  int16_t dc_cb[4], dc_cr[4];
  int rc, i;

  if (cbp_chroma == 0) return CAPY_VIDEO_OK;
  rc = h264_cavlc_decode_block(bs, -1, 4, dc_cb, 0);
  if (rc != CAPY_VIDEO_OK) return rc;
  rc = h264_cavlc_decode_block(bs, -1, 4, dc_cr, 0);
  if (rc != CAPY_VIDEO_OK) return rc;
  h264_inv_hadamard_chroma_dc(dc_cb, qpc);
  h264_inv_hadamard_chroma_dc(dc_cr, qpc);

  for (i = 0; i < 4; ++i) {
    int bx = i & 1, by = i >> 1;
    int16_t ac[16];
    uint8_t nz = 0u;
    int k;
    for (k = 0; k < 16; ++k) ac[k] = 0;
    if (cbp_chroma == 2) {
      int nC = get_nc_chroma(dec, mbx, mby, 0, bx, by);
      rc = h264_cavlc_decode_block(bs, nC, 15, ac, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_cb[i] = nz;
    }
    if (nz > 0u || dc_cb[i] != 0) {
      uint8_t *dst = dec->cur.cb + (mby * 8u + (uint32_t)by * 4u) * dec->uv_w +
                     mbx * 8u + (uint32_t)bx * 4u;
      h264_idct4x4_add(dst, dec->uv_w, ac, qpc, 1, dc_cb[i]);
    }
  }
  for (i = 0; i < 4; ++i) {
    int bx = i & 1, by = i >> 1;
    int16_t ac[16];
    uint8_t nz = 0u;
    int k;
    for (k = 0; k < 16; ++k) ac[k] = 0;
    if (cbp_chroma == 2) {
      int nC = get_nc_chroma(dec, mbx, mby, 1, bx, by);
      rc = h264_cavlc_decode_block(bs, nC, 15, ac, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_cr[i] = nz;
    }
    if (nz > 0u || dc_cr[i] != 0) {
      uint8_t *dst = dec->cur.cr + (mby * 8u + (uint32_t)by * 4u) * dec->uv_w +
                     mbx * 8u + (uint32_t)bx * 4u;
      h264_idct4x4_add(dst, dec->uv_w, ac, qpc, 1, dc_cr[i]);
    }
  }
  return CAPY_VIDEO_OK;
}

static void predict_intra_chroma_mb(struct h264_dec *dec, uint32_t mbx,
                                    uint32_t mby, int cmode) {
  int cip = (int)dec->active_pps->constrained_intra_pred;
  int has_top = mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
  int has_left = mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
  uint8_t top[8], left[8], tl = 128u;
  int k, plane;
  if (cip) {
    if (has_top && !dec->mbs[(mby - 1u) * dec->mb_w + mbx].is_intra) has_top = 0;
    if (has_left && !dec->mbs[mby * dec->mb_w + (mbx - 1u)].is_intra) has_left = 0;
  }
  for (plane = 0; plane < 2; ++plane) {
    uint8_t *buf = (plane == 0) ? dec->cur.cb : dec->cur.cr;
    uint32_t cx = mbx * 8u, cy = mby * 8u;
    for (k = 0; k < 8; ++k) {
      top[k] = has_top ? buf[(cy - 1u) * dec->uv_w + cx + (uint32_t)k] : 128u;
      left[k] = has_left ? buf[(cy + (uint32_t)k) * dec->uv_w + cx - 1u] : 128u;
    }
    tl = (has_top && has_left) ? buf[(cy - 1u) * dec->uv_w + cx - 1u] : 128u;
    h264_intra_chroma_pred(buf + cy * dec->uv_w + cx, dec->uv_w, cmode,
                           has_top, has_left, top, left, tl);
  }
}

static int decode_mb_i4x4(struct h264_dec *dec, struct h264_bs *bs,
                          uint32_t mbx, uint32_t mby, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cip = (int)dec->active_pps->constrained_intra_pred;
  uint32_t cmode, cbp_code;
  uint8_t cbp, cbp_luma, cbp_chroma;
  int i, rc;

  mb->is_intra = 1u;
  for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    int pred = get_i4x4_pred_mode(dec, mbx, mby, bx, by);
    int mode = pred;
    if (!h264_bs_read_u1(bs)) {
      int rem = (int)h264_bs_read_bits(bs, 3);
      mode = (rem < pred) ? rem : (rem + 1);
    }
    if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    mb->intra4x4_mode[by * 4 + bx] = (uint8_t)mode;
  }
  cmode = h264_bs_read_ue(bs);
  cbp_code = h264_bs_read_ue(bs);
  if (bs->error || cmode > 3u || cbp_code >= 48u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  cbp = k_cbp_intra[cbp_code];
  cbp_luma = cbp & 15u;
  cbp_chroma = cbp >> 4;
  if (cbp != 0u) {
    int32_t qd = h264_bs_read_se(bs);
    if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    *cur_qp = (*cur_qp + qd + 52) % 52;
  }
  mb->qp = (uint8_t)*cur_qp;

  for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    int q8 = i >> 2;
    uint32_t px = mbx * 16u + (uint32_t)bx * 4u;
    uint32_t py = mby * 16u + (uint32_t)by * 4u;
    int has_top = (by > 0) ? 1 : mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
    int has_left = (bx > 0) ? 1 : mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
    int has_tr = 0, has_tl = 0, k;
    uint8_t top[8], left[4], tl = 128u;
    if (cip) {
      if (by == 0 && has_top && !dec->mbs[(mby - 1u) * dec->mb_w + mbx].is_intra) has_top = 0;
      if (bx == 0 && has_left && !dec->mbs[mby * dec->mb_w + (mbx - 1u)].is_intra) has_left = 0;
    }
    if (by == 0) {
      if (bx < 3) has_tr = has_top;
      else {
        has_tr = mb_avail(dec, (int32_t)mbx + 1, (int32_t)mby - 1);
        if (cip && has_tr && !dec->mbs[(mby - 1u) * dec->mb_w + mbx + 1u].is_intra) has_tr = 0;
      }
    } else {
      has_tr = (bx == 0 || bx == 2 || (bx == 1 && by == 2)) ? 1 : 0;
    }
    if (bx > 0 && by > 0) has_tl = 1;
    else if (bx == 0 && by > 0) has_tl = has_left;
    else if (by == 0 && bx > 0) has_tl = has_top;
    else {
      has_tl = mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby - 1);
      if (cip && has_tl && !dec->mbs[(mby - 1u) * dec->mb_w + (mbx - 1u)].is_intra) has_tl = 0;
    }
    for (k = 0; k < 4; ++k) {
      top[k] = has_top ? dec->cur.y[(py - 1u) * dec->pic_w + px + (uint32_t)k] : 128u;
      left[k] = has_left ? dec->cur.y[(py + (uint32_t)k) * dec->pic_w + px - 1u] : 128u;
    }
    for (k = 0; k < 4; ++k) {
      top[4 + k] = has_tr ? dec->cur.y[(py - 1u) * dec->pic_w + px + 4u + (uint32_t)k]
                          : top[3];
    }
    tl = has_tl ? dec->cur.y[(py - 1u) * dec->pic_w + px - 1u] : 128u;

    h264_intra4x4_pred(dec->cur.y + py * dec->pic_w + px, dec->pic_w,
                       (int)mb->intra4x4_mode[by * 4 + bx], has_top, has_left,
                       has_tr, has_tl, top, left, tl);
    if (cbp_luma & (1u << q8)) {
      int16_t coeff[16];
      uint8_t nz = 0u;
      int nC = get_nc_luma(dec, mbx, mby, bx, by);
      rc = h264_cavlc_decode_block(bs, nC, 16, coeff, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_y[by * 4 + bx] = nz;
      if (nz > 0u) {
        h264_idct4x4_add(dec->cur.y + py * dec->pic_w + px, dec->pic_w,
                         coeff, *cur_qp, 0, 0);
      }
    }
  }
  predict_intra_chroma_mb(dec, mbx, mby, (int)cmode);
  return decode_chroma_residual(dec, bs, mbx, mby, (int)cbp_chroma, *cur_qp);
}

static int decode_mb_i16x16(struct h264_dec *dec, struct h264_bs *bs,
                            uint32_t mbx, uint32_t mby, uint32_t i16_idx,
                            int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cip = (int)dec->active_pps->constrained_intra_pred;
  int pred_mode = (int)(i16_idx & 3u);
  int cbp_chroma = (int)((i16_idx >> 2) % 3u);
  int cbp_luma = (i16_idx >= 12u) ? 15 : 0;
  uint32_t cmode;
  int32_t qd;
  int16_t dc[16];
  int has_top, has_left, k, i, rc;
  uint8_t top[16], left[16], tl = 128u;

  mb->is_intra = 1u;
  cmode = h264_bs_read_ue(bs);
  qd = h264_bs_read_se(bs);
  if (bs->error || cmode > 3u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  *cur_qp = (*cur_qp + qd + 52) % 52;
  mb->qp = (uint8_t)*cur_qp;

  has_top = mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
  has_left = mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
  if (cip) {
    if (has_top && !dec->mbs[(mby - 1u) * dec->mb_w + mbx].is_intra) has_top = 0;
    if (has_left && !dec->mbs[mby * dec->mb_w + (mbx - 1u)].is_intra) has_left = 0;
  }
  for (k = 0; k < 16; ++k) {
    top[k] = has_top ? dec->cur.y[(mby * 16u - 1u) * dec->pic_w + mbx * 16u + (uint32_t)k] : 128u;
    left[k] = has_left ? dec->cur.y[(mby * 16u + (uint32_t)k) * dec->pic_w + mbx * 16u - 1u] : 128u;
  }
  tl = (has_top && has_left) ? dec->cur.y[(mby * 16u - 1u) * dec->pic_w + mbx * 16u - 1u] : 128u;
  h264_intra16x16_pred(dec->cur.y + mby * 16u * dec->pic_w + mbx * 16u,
                       dec->pic_w, pred_mode, has_top, has_left, top, left, tl);

  rc = h264_cavlc_decode_block(bs, get_nc_luma(dec, mbx, mby, 0, 0), 16, dc, 0);
  if (rc != CAPY_VIDEO_OK) return rc;
  h264_inv_hadamard_luma_dc(dc, *cur_qp);

  for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    int16_t ac[16];
    uint8_t nz = 0u;
    for (k = 0; k < 16; ++k) ac[k] = 0;
    if (cbp_luma != 0) {
      rc = h264_cavlc_decode_block(bs, get_nc_luma(dec, mbx, mby, bx, by), 15, ac, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_y[by * 4 + bx] = nz;
    }
    if (nz > 0u || dc[by * 4 + bx] != 0) {
      uint8_t *dst = dec->cur.y + (mby * 16u + (uint32_t)by * 4u) * dec->pic_w +
                     mbx * 16u + (uint32_t)bx * 4u;
      h264_idct4x4_add(dst, dec->pic_w, ac, *cur_qp, 1, dc[by * 4 + bx]);
    }
  }
  predict_intra_chroma_mb(dec, mbx, mby, (int)cmode);
  return decode_chroma_residual(dec, bs, mbx, mby, cbp_chroma, *cur_qp);
}

static int decode_mb_ipcm(struct h264_dec *dec, struct h264_bs *bs,
                          uint32_t mbx, uint32_t mby, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  uint32_t y;
  int i;
  mb->is_intra = 1u;
  mb->qp = 0u;
  *cur_qp = 0;
  for (i = 0; i < 16; ++i) mb->nz_y[i] = 16u;
  for (i = 0; i < 4; ++i) { mb->nz_cb[i] = 16u; mb->nz_cr[i] = 16u; }
  for (y = 0u; y < 16u; ++y) {
    if (!h264_bs_read_aligned_bytes(
            bs, dec->cur.y + (mby * 16u + y) * dec->pic_w + mbx * 16u, 16u)) {
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
  }
  for (y = 0u; y < 8u; ++y) {
    if (!h264_bs_read_aligned_bytes(
            bs, dec->cur.cb + (mby * 8u + y) * dec->uv_w + mbx * 8u, 8u)) {
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
  }
  for (y = 0u; y < 8u; ++y) {
    if (!h264_bs_read_aligned_bytes(
            bs, dec->cur.cr + (mby * 8u + y) * dec->uv_w + mbx * 8u, 8u)) {
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
  }
  return CAPY_VIDEO_OK;
}

static void fill_mv_rect(struct h264_mb_state *mb, uint16_t *mask, int bx,
                         int by, int bw4, int bh4, int8_t ref_idx, int16_t mx,
                         int16_t my) {
  int x, y;
  for (y = by; y < by + bh4; ++y) {
    for (x = bx; x < bx + bw4; ++x) {
      int idx = y * 4 + x;
      mb->mv_x[idx] = mx;
      mb->mv_y[idx] = my;
      mb->ref_idx[((y >> 1) << 1) | (x >> 1)] = ref_idx;
      *mask |= (uint16_t)(1u << idx);
    }
  }
}

static void mc_rect(struct h264_dec *dec, uint32_t mbx, uint32_t mby, int bx,
                    int by, int bw4, int bh4, int8_t ref_idx, int16_t mx,
                    int16_t my) {
  uint32_t ridx = (ref_idx >= 0 && (uint32_t)ref_idx < dec->ref_l0_count)
                      ? (uint32_t)ref_idx
                      : 0u;
  const struct h264_frame *rf =
      (dec->ref_l0_count > 0u) ? dec->ref_l0[ridx] : &dec->cur;
  uint32_t px = mbx * 16u + (uint32_t)bx * 4u;
  uint32_t py = mby * 16u + (uint32_t)by * 4u;
  int32_t luma_xq = (int32_t)px * 4 + (int32_t)mx;
  int32_t luma_yq = (int32_t)py * 4 + (int32_t)my;
  uint32_t cx = mbx * 8u + (uint32_t)bx * 2u;
  uint32_t cy = mby * 8u + (uint32_t)by * 2u;
  int32_t chr_xe = (int32_t)cx * 8 + (int32_t)mx;
  int32_t chr_ye = (int32_t)cy * 8 + (int32_t)my;

  h264_mc_luma(dec->cur.y + py * dec->pic_w + px, dec->pic_w, rf->y, dec->pic_w,
               dec->pic_h, luma_xq, luma_yq, bw4 * 4, bh4 * 4);
  h264_mc_chroma(dec->cur.cb + cy * dec->uv_w + cx, dec->uv_w, rf->cb, dec->uv_w,
                 dec->uv_h, chr_xe, chr_ye, bw4 * 2, bh4 * 2);
  h264_mc_chroma(dec->cur.cr + cy * dec->uv_w + cx, dec->uv_w, rf->cr, dec->uv_w,
                 dec->uv_h, chr_xe, chr_ye, bw4 * 2, bh4 * 2);
}

static int decode_inter_residual(struct h264_dec *dec, struct h264_bs *bs,
                                 uint32_t mbx, uint32_t mby, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  uint32_t cbp_code = h264_bs_read_ue(bs);
  uint8_t cbp, cbp_luma, cbp_chroma;
  int i, rc;
  if (bs->error || cbp_code >= 48u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  cbp = k_cbp_inter[cbp_code];
  cbp_luma = cbp & 15u;
  cbp_chroma = cbp >> 4;
  if (cbp != 0u) {
    int32_t qd = h264_bs_read_se(bs);
    if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    *cur_qp = (*cur_qp + qd + 52) % 52;
  }
  mb->qp = (uint8_t)*cur_qp;

  for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    if (cbp_luma & (1u << (i >> 2))) {
      int16_t coeff[16];
      uint8_t nz = 0u;
      rc = h264_cavlc_decode_block(bs, get_nc_luma(dec, mbx, mby, bx, by), 16,
                                   coeff, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_y[by * 4 + bx] = nz;
      if (nz > 0u) {
        uint8_t *dst = dec->cur.y + (mby * 16u + (uint32_t)by * 4u) * dec->pic_w +
                       mbx * 16u + (uint32_t)bx * 4u;
        h264_idct4x4_add(dst, dec->pic_w, coeff, *cur_qp, 0, 0);
      }
    }
  }
  return decode_chroma_residual(dec, bs, mbx, mby, (int)cbp_chroma, *cur_qp);
}

static int decode_mb_inter(struct h264_dec *dec, struct h264_bs *bs,
                           const struct h264_slice_hdr *sh, uint32_t mbx,
                           uint32_t mby, uint32_t ptype, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  uint32_t max_ref = (sh->num_ref_idx_l0_active > 0u)
                         ? (uint32_t)(sh->num_ref_idx_l0_active - 1u)
                         : 0u;
  uint16_t mask = 0u;
  int8_t refs[4] = {0, 0, 0, 0};

  if (ptype == 0u) { /* P_L0_16x16 */
    int16_t pmx = 0, pmy = 0, mx, my;
    if (max_ref > 0u) refs[0] = (int8_t)h264_bs_read_te(bs, max_ref);
    predict_mv(dec, mbx, mby, mask, 0, 0, 4, 4, refs[0], &pmx, &pmy);
    mx = (int16_t)(pmx + h264_bs_read_se(bs));
    my = (int16_t)(pmy + h264_bs_read_se(bs));
    if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    fill_mv_rect(mb, &mask, 0, 0, 4, 4, refs[0], mx, my);
    mc_rect(dec, mbx, mby, 0, 0, 4, 4, refs[0], mx, my);
  } else if (ptype == 1u || ptype == 2u) { /* 16x8 or 8x16 */
    int p;
    if (max_ref > 0u) {
      refs[0] = (int8_t)h264_bs_read_te(bs, max_ref);
      refs[1] = (int8_t)h264_bs_read_te(bs, max_ref);
    }
    for (p = 0; p < 2; ++p) {
      int bx = (ptype == 2u) ? (p * 2) : 0;
      int by = (ptype == 1u) ? (p * 2) : 0;
      int bw4 = (ptype == 1u) ? 4 : 2;
      int bh4 = (ptype == 1u) ? 2 : 4;
      int16_t pmx = 0, pmy = 0, mx, my;
      predict_mv(dec, mbx, mby, mask, bx, by, bw4, bh4, refs[p], &pmx, &pmy);
      mx = (int16_t)(pmx + h264_bs_read_se(bs));
      my = (int16_t)(pmy + h264_bs_read_se(bs));
      if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      fill_mv_rect(mb, &mask, bx, by, bw4, bh4, refs[p], mx, my);
      mc_rect(dec, mbx, mby, bx, by, bw4, bh4, refs[p], mx, my);
    }
  } else { /* P_8x8 (3) or P_8x8ref0 (4) */
    uint32_t sub_type[4];
    int s;
    for (s = 0; s < 4; ++s) {
      sub_type[s] = h264_bs_read_ue(bs);
      if (bs->error || sub_type[s] > 3u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    if (ptype == 3u && max_ref > 0u) {
      for (s = 0; s < 4; ++s) refs[s] = (int8_t)h264_bs_read_te(bs, max_ref);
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
        int16_t pmx = 0, pmy = 0, mx, my;
        predict_mv(dec, mbx, mby, mask, px, py, bw4, bh4, refs[s], &pmx, &pmy);
        mx = (int16_t)(pmx + h264_bs_read_se(bs));
        my = (int16_t)(pmy + h264_bs_read_se(bs));
        if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
        fill_mv_rect(mb, &mask, px, py, bw4, bh4, refs[s], mx, my);
        mc_rect(dec, mbx, mby, px, py, bw4, bh4, refs[s], mx, my);
      }
    }
  }
  return decode_inter_residual(dec, bs, mbx, mby, cur_qp);
}

static void init_mb_defaults(struct h264_mb_state *mb, uint8_t slice_id,
                             uint8_t qp) {
  int i;
  h264_zero(mb, sizeof(*mb));
  mb->slice_id = slice_id;
  mb->qp = qp;
  for (i = 0; i < 16; ++i) mb->intra4x4_mode[i] = 2u;
  for (i = 0; i < 4; ++i) mb->ref_idx[i] = -1;
}


int h264_decode_slice_mbs(struct h264_dec *dec, struct h264_bs *bs,
                          const struct h264_slice_hdr *sh) {
  uint32_t total_mbs = dec->mb_w * dec->mb_h;
  uint32_t mb_idx = sh->first_mb_in_slice;
  int32_t cur_qp = sh->slice_qp;
  int rc = CAPY_VIDEO_OK;

  while (mb_idx < total_mbs) {
    uint32_t mbx, mby, mb_type;
    if (sh->slice_type == H264_SLICE_P) {
      uint32_t skip = h264_bs_read_ue(bs);
      if (bs->error) break;
      while (skip > 0u && mb_idx < total_mbs) {
        int16_t sx = 0, sy = 0;
        uint16_t smask = 0u;
        mbx = mb_idx % dec->mb_w;
        mby = mb_idx / dec->mb_w;
        init_mb_defaults(&dec->mbs[mb_idx], dec->cur_slice_id, (uint8_t)cur_qp);
        predict_pskip_mv(dec, mbx, mby, &sx, &sy);
        fill_mv_rect(&dec->mbs[mb_idx], &smask, 0, 0, 4, 4, 0, sx, sy);
        mc_rect(dec, mbx, mby, 0, 0, 4, 4, 0, sx, sy);
        mb_idx++;
        skip--;
      }
      if (mb_idx >= total_mbs) break;
      if (bs->byte_pos >= bs->size && bs->bit_cnt <= 8) {
        uint32_t rem = (bs->bit_cnt > 0) ? h264_bs_peek_bits(bs, bs->bit_cnt) : 0u;
        if (rem == 0u || (rem & (rem - 1u)) == 0u) break;
      }
    }
    mbx = mb_idx % dec->mb_w;
    mby = mb_idx / dec->mb_w;
    init_mb_defaults(&dec->mbs[mb_idx], dec->cur_slice_id, (uint8_t)cur_qp);
    mb_type = h264_bs_read_ue(bs);
    if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

    if (sh->slice_type == H264_SLICE_I) {
      if (mb_type == 0u) rc = decode_mb_i4x4(dec, bs, mbx, mby, &cur_qp);
      else if (mb_type <= 24u) rc = decode_mb_i16x16(dec, bs, mbx, mby, mb_type - 1u, &cur_qp);
      else if (mb_type == 25u) rc = decode_mb_ipcm(dec, bs, mbx, mby, &cur_qp);
      else return CAPY_VIDEO_ERR_CORRUPT_DATA;
    } else {
      if (mb_type <= 4u) rc = decode_mb_inter(dec, bs, sh, mbx, mby, mb_type, &cur_qp);
      else if (mb_type == 5u) rc = decode_mb_i4x4(dec, bs, mbx, mby, &cur_qp);
      else if (mb_type <= 29u) rc = decode_mb_i16x16(dec, bs, mbx, mby, mb_type - 6u, &cur_qp);
      else if (mb_type == 30u) rc = decode_mb_ipcm(dec, bs, mbx, mby, &cur_qp);
      else return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    if (rc != CAPY_VIDEO_OK) return rc;
    mb_idx++;
  }
  return CAPY_VIDEO_OK;
}

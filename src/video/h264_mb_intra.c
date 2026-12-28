#include "internal/h264_mb_internal.h"

/* Z-order 4x4 block (bx, by) within a 16x16 MB */
static const uint8_t k_blk_bx[16] = {0,1,0,1, 2,3,2,3, 0,1,0,1, 2,3,2,3};
static const uint8_t k_blk_by[16] = {0,0,1,1, 0,0,1,1, 2,2,3,3, 2,2,3,3};

/* ITU-T H.264 Table 9-4: coded_block_pattern */
static const uint8_t k_cbp_intra[48] = {
    47,31,15,0,23,27,29,30,7,11,13,14,39,43,45,46,
    16,3,5,10,12,19,21,26,28,35,37,42,44,1,2,4,
    8,17,18,20,24,6,9,22,25,32,33,34,36,40,38,41
};

static int get_i4x4_pred_mode(const struct h264_dec *dec, uint32_t mbx,
                              uint32_t mby, int bx, int by) {
  int avail_a = 0, avail_b = 0, ma = 2, mb = 2;
  int cip = (int)dec->active_pps->constrained_intra_pred;
  if (bx > 0) {
    avail_a = 1;
    ma = (int)dec->mbs[mby * dec->mb_w + mbx].intra4x4_mode[by * 4 + (bx - 1)];
  } else if (h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + (mbx - 1u)];
    avail_a = 1;
    ma = (cip && !m->is_intra) ? 2 : (int)m->intra4x4_mode[by * 4 + 3];
  }
  if (by > 0) {
    avail_b = 1;
    mb = (int)dec->mbs[mby * dec->mb_w + mbx].intra4x4_mode[(by - 1) * 4 + bx];
  } else if (h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
    const struct h264_mb_state *m = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
    avail_b = 1;
    mb = (cip && !m->is_intra) ? 2 : (int)m->intra4x4_mode[12 + bx];
  }
  if (!avail_a || !avail_b) return 2;
  return (ma < mb) ? ma : mb;
}

static void predict_intra_chroma_mb(struct h264_dec *dec, uint32_t mbx,
                                    uint32_t mby, int cmode) {
  int cip = (int)dec->active_pps->constrained_intra_pred;
  int has_top = h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
  int has_left = h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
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

int h264_decode_mb_i4x4(struct h264_dec *dec, struct h264_bs *bs,
                          const struct h264_slice_hdr *sh, uint32_t mbx,
                          uint32_t mby, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cip = (int)dec->active_pps->constrained_intra_pred;
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  uint32_t cmode;
  uint8_t cbp, cbp_luma, cbp_chroma;
  int i, rc;

  mb->is_intra = 1u;
  if (dec->active_pps->transform_8x8_mode_flag) {
    mb->tx_size_8x8 = (uint8_t)(cabac ? h264_cabac_tx_size_8x8(dec, mbx, mby)
                                      : h264_bs_read_u1(bs));
    if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  if (mb->tx_size_8x8) {
    for (i = 0; i < 4; ++i) {
      int bx = (i & 1) * 2, by = (i >> 1) * 2;
      int pred = get_i4x4_pred_mode(dec, mbx, mby, bx, by);
      int mode = pred;
      uint32_t prev = cabac ? h264_cabac_prev_i4x4_flag(&dec->cabac)
                            : h264_bs_read_u1(bs);
      if (!prev) {
        int rem = (int)(cabac ? h264_cabac_rem_i4x4_mode(&dec->cabac)
                              : h264_bs_read_bits(bs, 3));
        mode = (rem < pred) ? rem : (rem + 1);
      }
      if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      mb->intra4x4_mode[by * 4 + bx] = (uint8_t)mode;
      mb->intra4x4_mode[by * 4 + bx + 1] = (uint8_t)mode;
      mb->intra4x4_mode[(by + 1) * 4 + bx] = (uint8_t)mode;
      mb->intra4x4_mode[(by + 1) * 4 + bx + 1] = (uint8_t)mode;
    }
  } else {
    for (i = 0; i < 16; ++i) {
      int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
      int pred = get_i4x4_pred_mode(dec, mbx, mby, bx, by);
      int mode = pred;
      uint32_t prev = cabac ? h264_cabac_prev_i4x4_flag(&dec->cabac)
                            : h264_bs_read_u1(bs);
      if (!prev) {
        int rem = (int)(cabac ? h264_cabac_rem_i4x4_mode(&dec->cabac)
                              : h264_bs_read_bits(bs, 3));
        mode = (rem < pred) ? rem : (rem + 1);
      }
      if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      mb->intra4x4_mode[by * 4 + bx] = (uint8_t)mode;
    }
  }
  cmode = cabac ? h264_cabac_intra_chroma_mode(dec, mbx, mby)
                : h264_bs_read_ue(bs);
  if (cmode > 3u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  mb->intra_chroma_mode = (uint8_t)cmode;
  if (cabac) {
    cbp = h264_cabac_cbp(dec, mbx, mby, 1);
  } else {
    uint32_t cbp_code = h264_bs_read_ue(bs);
    if (bs->error || cbp_code >= 48u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    cbp = k_cbp_intra[cbp_code];
  }
  mb->cbp = cbp;
  cbp_luma = cbp & 15u;
  cbp_chroma = cbp >> 4;
  mb->cbp_luma = cbp_luma;
  mb->cbp_chroma = cbp_chroma;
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
      int qx = q8 & 1, qy = q8 >> 1;
      uint32_t px = mbx * 16u + (uint32_t)qx * 8u;
      uint32_t py = mby * 16u + (uint32_t)qy * 8u;
      int has_top = (qy > 0) ? 1 : h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
      int has_left = (qx > 0) ? 1 : h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
      int has_tr = 0, has_tl = 0, k;
      uint8_t top[16], left[8], tl = 128u;
      if (cip) {
        if (qy == 0 && has_top && !dec->mbs[(mby - 1u) * dec->mb_w + mbx].is_intra) has_top = 0;
        if (qx == 0 && has_left && !dec->mbs[mby * dec->mb_w + (mbx - 1u)].is_intra) has_left = 0;
      }
      if (qy == 0) {
        if (qx == 0) has_tr = has_top;
        else {
          has_tr = h264_mb_avail(dec, (int32_t)mbx + 1, (int32_t)mby - 1);
          if (cip && has_tr && !dec->mbs[(mby - 1u) * dec->mb_w + mbx + 1u].is_intra) has_tr = 0;
        }
      } else {
        has_tr = (qx == 0) ? 1 : 0;
      }
      if (qx > 0 && qy > 0) has_tl = 1;
      else if (qx == 0 && qy > 0) has_tl = has_left;
      else if (qy == 0 && qx > 0) has_tl = has_top;
      else {
        has_tl = h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby - 1);
        if (cip && has_tl && !dec->mbs[(mby - 1u) * dec->mb_w + (mbx - 1u)].is_intra) has_tl = 0;
      }
      for (k = 0; k < 8; ++k) {
        top[k] = has_top ? dec->cur.y[(py - 1u) * dec->pic_w + px + (uint32_t)k] : 128u;
        left[k] = has_left ? dec->cur.y[(py + (uint32_t)k) * dec->pic_w + px - 1u] : 128u;
      }
      for (k = 0; k < 8; ++k) {
        top[8 + k] = has_tr ? dec->cur.y[(py - 1u) * dec->pic_w + px + 8u + (uint32_t)k] : top[7];
      }
      tl = has_tl ? dec->cur.y[(py - 1u) * dec->pic_w + px - 1u] : 128u;
      h264_intra8x8_pred(dec->cur.y + py * dec->pic_w + px, dec->pic_w,
                         (int)mb->intra4x4_mode[(qy * 2) * 4 + (qx * 2)],
                         has_top, has_left, has_tr, has_tl, top, left, tl);
      if (cbp_luma & (1u << q8)) {
        int16_t coeff[64];
        uint8_t nz = 0u;
        int bx = qx * 2, by = qy * 2;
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
          h264_idct8x8_add(dec->cur.y + py * dec->pic_w + px, dec->pic_w,
                           coeff, *cur_qp, dec->scale8x8[0]);
        }
      }
    }
  } else for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    int q8 = i >> 2;
    uint32_t px = mbx * 16u + (uint32_t)bx * 4u;
    uint32_t py = mby * 16u + (uint32_t)by * 4u;
    int has_top = (by > 0) ? 1 : h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
    int has_left = (bx > 0) ? 1 : h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
    int has_tr = 0, has_tl = 0, k;
    uint8_t top[8], left[4], tl = 128u;
    if (cip) {
      if (by == 0 && has_top && !dec->mbs[(mby - 1u) * dec->mb_w + mbx].is_intra) has_top = 0;
      if (bx == 0 && has_left && !dec->mbs[mby * dec->mb_w + (mbx - 1u)].is_intra) has_left = 0;
    }
    if (by == 0) {
      if (bx < 3) has_tr = has_top;
      else {
        has_tr = h264_mb_avail(dec, (int32_t)mbx + 1, (int32_t)mby - 1);
        if (cip && has_tr && !dec->mbs[(mby - 1u) * dec->mb_w + mbx + 1u].is_intra) has_tr = 0;
      }
    } else {
      has_tr = (bx == 0 || bx == 2 || (bx == 1 && by == 2)) ? 1 : 0;
    }
    if (bx > 0 && by > 0) has_tl = 1;
    else if (bx == 0 && by > 0) has_tl = has_left;
    else if (by == 0 && bx > 0) has_tl = has_top;
    else {
      has_tl = h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby - 1);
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
      rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 2, by * 4 + bx, 0, 16,
                                 coeff, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_y[by * 4 + bx] = nz;
      if (nz > 0u) {
        if (dec->use_scaling_matrix) {
          h264_idct4x4_add_scaled(dec->cur.y + py * dec->pic_w + px, dec->pic_w,
                                  coeff, *cur_qp, 0, 0, dec->scale4x4[0]);
        } else {
          h264_idct4x4_add(dec->cur.y + py * dec->pic_w + px, dec->pic_w,
                           coeff, *cur_qp, 0, 0);
        }
      }
    }
  }
  predict_intra_chroma_mb(dec, mbx, mby, (int)cmode);
  return h264_decode_chroma_residual(dec, bs, sh, mbx, mby, (int)cbp_chroma, *cur_qp);
}

int h264_decode_mb_i16x16(struct h264_dec *dec, struct h264_bs *bs,
                            const struct h264_slice_hdr *sh, uint32_t mbx,
                            uint32_t mby, uint32_t i16_idx, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cip = (int)dec->active_pps->constrained_intra_pred;
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  int pred_mode = (int)(i16_idx & 3u);
  int cbp_chroma = (int)((i16_idx >> 2) % 3u);
  int cbp_luma = (i16_idx >= 12u) ? 15 : 0;
  uint32_t cmode;
  int32_t qd;
  int16_t dc[16];
  int has_top, has_left, k, i, rc;
  uint8_t top[16], left[16], tl = 128u;

  mb->is_intra = 1u;
  mb->is_i16x16 = 1u;
  mb->cbp_luma = (uint8_t)cbp_luma;
  mb->cbp_chroma = (uint8_t)cbp_chroma;
  mb->cbp = (uint8_t)(cbp_luma | (cbp_chroma << 4));
  cmode = cabac ? h264_cabac_intra_chroma_mode(dec, mbx, mby)
                : h264_bs_read_ue(bs);
  qd = cabac ? h264_cabac_mb_qp_delta(dec) : h264_bs_read_se(bs);
  if ((!cabac && bs->error) || cmode > 3u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  mb->intra_chroma_mode = (uint8_t)cmode;
  *cur_qp = (*cur_qp + qd + 52) % 52;
  mb->qp = (uint8_t)*cur_qp;

  has_top = h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1);
  has_left = h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby);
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

  h264_mb_zero(dc, sizeof(dc));
  rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 0, 0, 0, 16, dc, 0);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (dec->use_scaling_matrix) {
    h264_inv_hadamard_luma_dc_scaled(dc, *cur_qp, dec->scale4x4[0][0]);
  } else {
    h264_inv_hadamard_luma_dc(dc, *cur_qp);
  }

  for (i = 0; i < 16; ++i) {
    int bx = (int)k_blk_bx[i], by = (int)k_blk_by[i];
    int16_t ac[16];
    uint8_t nz = 0u;
    h264_mb_zero(ac, sizeof(ac));
    if (cbp_luma != 0) {
      rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 1, by * 4 + bx, 0, 15,
                                 ac, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_y[by * 4 + bx] = nz;
    }
    if (nz > 0u || dc[by * 4 + bx] != 0) {
      uint8_t *dst = dec->cur.y + (mby * 16u + (uint32_t)by * 4u) * dec->pic_w +
                     mbx * 16u + (uint32_t)bx * 4u;
      if (dec->use_scaling_matrix) {
        h264_idct4x4_add_scaled(dst, dec->pic_w, ac, *cur_qp, 1,
                                dc[by * 4 + bx], dec->scale4x4[0]);
      } else {
        h264_idct4x4_add(dst, dec->pic_w, ac, *cur_qp, 1, dc[by * 4 + bx]);
      }
    }
  }
  predict_intra_chroma_mb(dec, mbx, mby, (int)cmode);
  return h264_decode_chroma_residual(dec, bs, sh, mbx, mby, cbp_chroma, *cur_qp);
}

int h264_decode_mb_ipcm(struct h264_dec *dec, struct h264_bs *bs,
                          uint32_t mbx, uint32_t mby, int32_t *cur_qp) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  uint8_t raw[384];
  uint32_t y;
  int i;
  mb->is_intra = 1u;
  mb->is_ipcm = 1u;
  mb->qp = 0u;
  *cur_qp = 0;
  dec->last_mb_qp_delta_nz = 0;
  for (i = 0; i < 16; ++i) { mb->nz_y[i] = 16u; mb->cbf_y[i] = 1u; }
  for (i = 0; i < 4; ++i) {
    mb->nz_cb[i] = 16u; mb->nz_cr[i] = 16u;
    mb->cbf_cb[i] = 1u; mb->cbf_cr[i] = 1u;
  }
  mb->cbf_luma_dc = 1u; mb->cbf_cb_dc = 1u; mb->cbf_cr_dc = 1u;
  mb->cbp_luma = 15u; mb->cbp_chroma = 2u; mb->cbp = 47u;
  if (cabac) {
    if (!h264_cabac_read_ipcm_bytes(&dec->cabac, raw, 384u))
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    (void)h264_cabac_reinit_engine(&dec->cabac);
  } else {
    if (!h264_bs_read_aligned_bytes(bs, raw, 384u))
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  for (y = 0u; y < 16u; ++y) {
    uint32_t x;
    for (x = 0u; x < 16u; ++x)
      dec->cur.y[(mby * 16u + y) * dec->pic_w + mbx * 16u + x] = raw[y * 16u + x];
  }
  for (y = 0u; y < 8u; ++y) {
    uint32_t x;
    for (x = 0u; x < 8u; ++x) {
      dec->cur.cb[(mby * 8u + y) * dec->uv_w + mbx * 8u + x] = raw[256u + y * 8u + x];
      dec->cur.cr[(mby * 8u + y) * dec->uv_w + mbx * 8u + x] = raw[320u + y * 8u + x];
    }
  }
  return CAPY_VIDEO_OK;
}

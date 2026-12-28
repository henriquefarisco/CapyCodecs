#include "internal/h264_mb_internal.h"

int h264_get_nc_luma(const struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                     int bx, int by) {
  int avail_a = 0, avail_b = 0, na = 0, nb = 0;
  if (bx > 0) {
    avail_a = 1;
    na = (int)dec->mbs[mby * dec->mb_w + mbx].nz_y[by * 4 + (bx - 1)];
  } else if (h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    avail_a = 1;
    na = (int)dec->mbs[mby * dec->mb_w + (mbx - 1u)].nz_y[by * 4 + 3];
  }
  if (by > 0) {
    avail_b = 1;
    nb = (int)dec->mbs[mby * dec->mb_w + mbx].nz_y[(by - 1) * 4 + bx];
  } else if (h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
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
    na = (int)(is_cr ? m->nz_cr[by * 2] : m->nz_cb[by * 2]);
  } else if (h264_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + (mbx - 1u)];
    avail_a = 1;
    na = (int)(is_cr ? m->nz_cr[by * 2 + 1] : m->nz_cb[by * 2 + 1]);
  }
  if (by > 0) {
    const struct h264_mb_state *m = &dec->mbs[mby * dec->mb_w + mbx];
    avail_b = 1;
    nb = (int)(is_cr ? m->nz_cr[bx] : m->nz_cb[bx]);
  } else if (h264_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
    const struct h264_mb_state *m = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
    avail_b = 1;
    nb = (int)(is_cr ? m->nz_cr[2 + bx] : m->nz_cb[2 + bx]);
  }
  if (avail_a && avail_b) return (na + nb + 1) >> 1;
  if (avail_a) return na;
  if (avail_b) return nb;
  return 0;
}

int h264_decode_residual_block(struct h264_dec *dec, struct h264_bs *bs,
                                 const struct h264_slice_hdr *sh,
                                 uint32_t mbx, uint32_t mby, int cat,
                                 int blk_idx, int is_cr, int max_coeff,
                                 int16_t *coeff, uint8_t *nz) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  uint8_t cbf = 0u;
  int rc;
  if (dec->active_pps->entropy_coding_mode) {
    (void)bs;
    (void)sh;
    rc = h264_cabac_decode_block(dec, mbx, mby, cat, blk_idx, is_cr, max_coeff,
                                 coeff, nz, &cbf);
    if (cat == 0) mb->cbf_luma_dc = cbf;
    else if (cat == 3) { if (is_cr) mb->cbf_cr_dc = cbf; else mb->cbf_cb_dc = cbf; }
    else if (cat == 1 || cat == 2) mb->cbf_y[blk_idx] = cbf;
    else { if (is_cr) mb->cbf_cr[blk_idx] = cbf; else mb->cbf_cb[blk_idx] = cbf; }
    return rc;
  }
  {
    int nC = -1;
    if (cat == 0) nC = h264_get_nc_luma(dec, mbx, mby, 0, 0);
    else if (cat == 1 || cat == 2)
      nC = h264_get_nc_luma(dec, mbx, mby, blk_idx & 3, blk_idx >> 2);
    else if (cat == 4)
      nC = get_nc_chroma(dec, mbx, mby, is_cr, blk_idx & 1, blk_idx >> 1);
    return h264_cavlc_decode_block(bs, nC, max_coeff, coeff, nz);
  }
}

int h264_decode_chroma_residual(struct h264_dec *dec, struct h264_bs *bs,
                                  const struct h264_slice_hdr *sh,
                                  uint32_t mbx, uint32_t mby, int cbp_chroma,
                                  int32_t qp_y) {
  struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
  int32_t qpc_cb = (int32_t)h264_chroma_qp(qp_y, dec->active_pps->chroma_qp_index_offset);
  int32_t qpc_cr = (int32_t)h264_chroma_qp(qp_y, dec->active_pps->second_chroma_qp_index_offset);
  int s_cb = mb->is_intra ? 1 : 4;
  int s_cr = mb->is_intra ? 2 : 5;
  int16_t dc_cb[16], dc_cr[16];
  int rc, i;

  if (cbp_chroma == 0) return CAPY_VIDEO_OK;
  h264_mb_zero(dc_cb, sizeof(dc_cb));
  h264_mb_zero(dc_cr, sizeof(dc_cr));
  rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 3, 0, 0, 4, dc_cb, 0);
  if (rc != CAPY_VIDEO_OK) return rc;
  rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 3, 0, 1, 4, dc_cr, 0);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (dec->use_scaling_matrix) {
    h264_inv_hadamard_chroma_dc_scaled(dc_cb, qpc_cb, dec->scale4x4[s_cb][0]);
    h264_inv_hadamard_chroma_dc_scaled(dc_cr, qpc_cr, dec->scale4x4[s_cr][0]);
  } else {
    h264_inv_hadamard_chroma_dc(dc_cb, qpc_cb);
    h264_inv_hadamard_chroma_dc(dc_cr, qpc_cr);
  }

  for (i = 0; i < 4; ++i) {
    int bx = i & 1, by = i >> 1;
    int16_t ac[16];
    uint8_t nz = 0u;
    h264_mb_zero(ac, sizeof(ac));
    if (cbp_chroma == 2) {
      rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 4, i, 0, 15, ac, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_cb[i] = nz;
    }
    if (nz > 0u || dc_cb[i] != 0) {
      uint8_t *dst = dec->cur.cb + (mby * 8u + (uint32_t)by * 4u) * dec->uv_w +
                     mbx * 8u + (uint32_t)bx * 4u;
      if (dec->use_scaling_matrix) {
        h264_idct4x4_add_scaled(dst, dec->uv_w, ac, qpc_cb, 1, dc_cb[i],
                                dec->scale4x4[s_cb]);
      } else {
        h264_idct4x4_add(dst, dec->uv_w, ac, qpc_cb, 1, dc_cb[i]);
      }
    }
  }
  for (i = 0; i < 4; ++i) {
    int bx = i & 1, by = i >> 1;
    int16_t ac[16];
    uint8_t nz = 0u;
    h264_mb_zero(ac, sizeof(ac));
    if (cbp_chroma == 2) {
      rc = h264_decode_residual_block(dec, bs, sh, mbx, mby, 4, i, 1, 15, ac, &nz);
      if (rc != CAPY_VIDEO_OK) return rc;
      mb->nz_cr[i] = nz;
    }
    if (nz > 0u || dc_cr[i] != 0) {
      uint8_t *dst = dec->cur.cr + (mby * 8u + (uint32_t)by * 4u) * dec->uv_w +
                     mbx * 8u + (uint32_t)bx * 4u;
      if (dec->use_scaling_matrix) {
        h264_idct4x4_add_scaled(dst, dec->uv_w, ac, qpc_cr, 1, dc_cr[i],
                                dec->scale4x4[s_cr]);
      } else {
        h264_idct4x4_add(dst, dec->uv_w, ac, qpc_cr, 1, dc_cr[i]);
      }
    }
  }
  return CAPY_VIDEO_OK;
}

static void init_mb_defaults(struct h264_mb_state *mb, uint8_t slice_id,
                             uint8_t qp) {
  int i;
  h264_mb_zero(mb, sizeof(*mb));
  mb->slice_id = slice_id;
  mb->qp = qp;
  for (i = 0; i < 16; ++i) mb->intra4x4_mode[i] = 2u;
  for (i = 0; i < 4; ++i) {
    mb->ref_idx[0][i] = -1;
    mb->ref_idx[1][i] = -1;
  }
}

int h264_decode_slice_mbs(struct h264_dec *dec, struct h264_bs *bs,
                          const struct h264_slice_hdr *sh) {
  uint32_t total_mbs = dec->mb_w * dec->mb_h;
  uint32_t mb_idx = sh->first_mb_in_slice;
  int32_t cur_qp = sh->slice_qp;
  int cabac = (int)dec->active_pps->entropy_coding_mode;
  int rc = CAPY_VIDEO_OK;

  dec->last_mb_qp_delta_nz = 0;
  if (cabac) {
    rc = h264_cabac_init_slice(&dec->cabac, bs, sh->slice_type,
                               sh->cabac_init_idc, sh->slice_qp);
    if (rc != CAPY_VIDEO_OK) return rc;
  }

  while (mb_idx < total_mbs) {
    uint32_t mbx, mby, mb_type;
    if (sh->slice_type != H264_SLICE_I) {
      if (cabac) {
        if (h264_cabac_mb_skip_flag(dec, mb_idx % dec->mb_w, mb_idx / dec->mb_w,
                                    sh->slice_type)) {
          mbx = mb_idx % dec->mb_w;
          mby = mb_idx / dec->mb_w;
          init_mb_defaults(&dec->mbs[mb_idx], dec->cur_slice_id, (uint8_t)cur_qp);
          dec->mbs[mb_idx].is_skip = 1u;
          dec->last_mb_qp_delta_nz = 0;
          if (sh->slice_type == H264_SLICE_P) {
            int16_t sx = 0, sy = 0;
            uint16_t smask = 0u;
            h264_predict_pskip_mv(dec, mbx, mby, &sx, &sy);
            h264_fill_mv_rect(&dec->mbs[mb_idx], &smask, 0, 0, 0, 4, 4, 0, sx, sy, 0u, 0u);
            h264_mc_rect_pred(dec, sh, mbx, mby, 0, 0, 4, 4, 0, sx, sy, -1, 0, 0);
          } else {
            h264_decode_b_direct_mb(dec, sh, mbx, mby, 1);
          }
          mb_idx++;
          if (mb_idx < total_mbs && h264_cabac_decode_terminate(&dec->cabac)) break;
          continue;
        }
      } else {
        uint32_t skip = h264_bs_read_ue(bs);
        if (bs->error) break;
        while (skip > 0u && mb_idx < total_mbs) {
          mbx = mb_idx % dec->mb_w;
          mby = mb_idx / dec->mb_w;
          init_mb_defaults(&dec->mbs[mb_idx], dec->cur_slice_id, (uint8_t)cur_qp);
          dec->mbs[mb_idx].is_skip = 1u;
          if (sh->slice_type == H264_SLICE_P) {
            int16_t sx = 0, sy = 0;
            uint16_t smask = 0u;
            h264_predict_pskip_mv(dec, mbx, mby, &sx, &sy);
            h264_fill_mv_rect(&dec->mbs[mb_idx], &smask, 0, 0, 0, 4, 4, 0, sx, sy, 0u, 0u);
            h264_mc_rect_pred(dec, sh, mbx, mby, 0, 0, 4, 4, 0, sx, sy, -1, 0, 0);
          } else {
            h264_decode_b_direct_mb(dec, sh, mbx, mby, 1);
          }
          mb_idx++;
          skip--;
        }
        if (mb_idx >= total_mbs) break;
        if (bs->byte_pos >= bs->size && bs->bit_cnt <= 8) {
          uint32_t rem = (bs->bit_cnt > 0) ? h264_bs_peek_bits(bs, bs->bit_cnt) : 0u;
          if (rem == 0u || (rem & (rem - 1u)) == 0u) break;
        }
      }
    }

    mbx = mb_idx % dec->mb_w;
    mby = mb_idx / dec->mb_w;
    init_mb_defaults(&dec->mbs[mb_idx], dec->cur_slice_id, (uint8_t)cur_qp);
    mb_type = cabac ? h264_cabac_mb_type(dec, mbx, mby, sh->slice_type)
                    : h264_bs_read_ue(bs);
    if (!cabac && bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

    if (sh->slice_type == H264_SLICE_I) {
      if (mb_type == 0u) rc = h264_decode_mb_i4x4(dec, bs, sh, mbx, mby, &cur_qp);
      else if (mb_type <= 24u) rc = h264_decode_mb_i16x16(dec, bs, sh, mbx, mby, mb_type - 1u, &cur_qp);
      else if (mb_type == 25u) rc = h264_decode_mb_ipcm(dec, bs, mbx, mby, &cur_qp);
      else return CAPY_VIDEO_ERR_CORRUPT_DATA;
    } else if (sh->slice_type == H264_SLICE_P) {
      if (mb_type <= 4u) rc = h264_decode_mb_p(dec, bs, sh, mbx, mby, mb_type, &cur_qp);
      else if (mb_type == 5u) rc = h264_decode_mb_i4x4(dec, bs, sh, mbx, mby, &cur_qp);
      else if (mb_type <= 29u) rc = h264_decode_mb_i16x16(dec, bs, sh, mbx, mby, mb_type - 6u, &cur_qp);
      else if (mb_type == 30u) rc = h264_decode_mb_ipcm(dec, bs, mbx, mby, &cur_qp);
      else return CAPY_VIDEO_ERR_CORRUPT_DATA;
    } else {
      if (mb_type <= 22u) rc = h264_decode_mb_b(dec, bs, sh, mbx, mby, mb_type, &cur_qp);
      else if (mb_type == 23u) rc = h264_decode_mb_i4x4(dec, bs, sh, mbx, mby, &cur_qp);
      else if (mb_type <= 47u) rc = h264_decode_mb_i16x16(dec, bs, sh, mbx, mby, mb_type - 24u, &cur_qp);
      else if (mb_type == 48u) rc = h264_decode_mb_ipcm(dec, bs, mbx, mby, &cur_qp);
      else return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    if (rc != CAPY_VIDEO_OK) return rc;
    mb_idx++;
    if (cabac && mb_idx < total_mbs && h264_cabac_decode_terminate(&dec->cabac))
      break;
  }
  return CAPY_VIDEO_OK;
}

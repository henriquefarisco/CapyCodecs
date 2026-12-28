/* ITU-T H.264 §9.3 CABAC arithmetic decoder (Main Profile). */
#include "internal/h264_cabac.h"
#include "internal/h264_cabac_tables.h"

/* ITU-T H.264 Table 8-13: 4x4 zig-zag scan */
static const uint8_t k_cabac_zz4[16] = {
  0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15
};

static void cabac_refill(struct h264_cabac *cab, int min_bits) {
  while (cab->bits_left < min_bits && cab->bits_left <= 23) {
    uint8_t b = 0u;
    if (!h264_bs_next_rbsp_byte(cab->bs, &b)) {
      cab->eof = 1;
      break;
    }
    cab->offset = (cab->offset << 8) | (uint32_t)b;
    cab->bits_left += 8;
  }
}

int h264_cabac_reinit_engine(struct h264_cabac *cab) {
  uint8_t b0 = 0u, b1 = 0u;
  cab->range = 510u;
  cab->offset = 0u;
  cab->bits_left = 0;
  cab->eof = 0;
  if (!h264_bs_next_rbsp_byte(cab->bs, &b0)) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  if (!h264_bs_next_rbsp_byte(cab->bs, &b1)) b1 = 0u;
  cab->offset = ((uint32_t)b0 << 8) | (uint32_t)b1;
  cab->bits_left = 7; /* 9-bit codIOffset at top; 7 buffered fractional bits */
  return CAPY_VIDEO_OK;
}

int h264_cabac_init_slice(struct h264_cabac *cab, struct h264_bs *bs,
                          uint8_t slice_type, uint8_t cabac_init_idc,
                          int32_t slice_qp) {
  uint32_t i;
  int model = (slice_type == H264_SLICE_I) ? 0 : (int)(cabac_init_idc % 3u) + 1;
  int qp = h264_clip_i32(slice_qp, 0, 51);
  for (i = 0u; i < 460u; ++i) {
    int32_t m = (int32_t)k_cabac_init_mn[i][model][0];
    int32_t n = (int32_t)k_cabac_init_mn[i][model][1];
    int32_t pre = h264_clip_i32(((m * qp) >> 4) + n, 1, 126);
    if (pre <= 63) {
      cab->ctx[i].state = (uint8_t)(63 - pre);
      cab->ctx[i].mps = 0u;
    } else {
      cab->ctx[i].state = (uint8_t)(pre - 64);
      cab->ctx[i].mps = 1u;
    }
  }
  cab->bs = bs;
  h264_bs_align_byte(bs);
  return h264_cabac_reinit_engine(cab);
}

/* Read exact raw bytes during I_PCM (re-syncing bit_buf/byte_pos from cabac). */
int h264_cabac_read_ipcm_bytes(struct h264_cabac *cab, uint8_t *dst, size_t n) {
  size_t i;
  int unused_bytes = cab->bits_left >> 3;
  if (unused_bytes > 0) {
    /* Roll back unused buffered bytes by reading them from offset first. */
    uint8_t tmp[4];
    int j;
    for (j = unused_bytes - 1; j >= 0; --j) {
      tmp[j] = (uint8_t)(cab->offset & 0xFFu);
      cab->offset >>= 8;
    }
    for (i = 0u; i < n && i < (size_t)unused_bytes; ++i) dst[i] = tmp[i];
  } else {
    i = 0u;
  }
  for (; i < n; ++i) {
    if (!h264_bs_next_rbsp_byte(cab->bs, &dst[i])) return 0;
  }
  cab->bits_left = 0;
  cab->offset = 0u;
  return 1;
}

uint32_t h264_cabac_decode_bin(struct h264_cabac *cab, uint32_t ctx_idx) {
  struct h264_cabac_ctx *c = &cab->ctx[ctx_idx < 460u ? ctx_idx : 0u];
  uint32_t state = c->state;
  uint32_t q_idx = (cab->range >> 6) & 3u;
  uint32_t r_lps = (uint32_t)k_cabac_range_lps[state][q_idx];
  uint32_t r_mps = cab->range - r_lps;
  uint32_t bin;
  uint32_t cod_off;

  if (cab->bits_left < 0) cabac_refill(cab, 8);
  if (cab->bits_left < 0) return 0u;
  cod_off = cab->offset >> cab->bits_left;

  if (cod_off >= r_mps) { /* LPS */
    bin = (uint32_t)(c->mps ^ 1u);
    cab->offset -= (r_mps << cab->bits_left);
    cab->range = r_lps;
    if (state == 0u) c->mps ^= 1u;
    c->state = k_cabac_trans_lps[state];
    /* Renormalize r_lps (range in [2..240]) up to >= 256 */
    while (cab->range < 256u) {
      cab->range <<= 1;
      cab->bits_left -= 1;
    }
  } else { /* MPS */
    bin = (uint32_t)c->mps;
    c->state = k_cabac_trans_mps[state];
    cab->range = r_mps;
    if (cab->range < 256u) {
      cab->range <<= 1;
      cab->bits_left -= 1;
    }
  }
  if (cab->bits_left < 0) cabac_refill(cab, 8);
  return bin;
}

uint32_t h264_cabac_decode_bypass(struct h264_cabac *cab) {
  uint32_t cod_off;
  cab->bits_left -= 1;
  if (cab->bits_left < 0) cabac_refill(cab, 8);
  if (cab->bits_left < 0) return 0u;
  cod_off = cab->offset >> cab->bits_left;
  if (cod_off >= cab->range) {
    cab->offset -= (cab->range << cab->bits_left);
    return 1u;
  }
  return 0u;
}

uint32_t h264_cabac_decode_terminate(struct h264_cabac *cab) {
  uint32_t cod_off;
  uint32_t r = cab->range - 2u;
  if (cab->bits_left < 0) cabac_refill(cab, 8);
  if (cab->bits_left < 0) return 0u;
  cod_off = cab->offset >> cab->bits_left;
  if (cod_off >= r) return 1u;
  cab->range = r;
  if (cab->range < 256u) {
    cab->range <<= 1;
    cab->bits_left -= 1;
    if (cab->bits_left < 0) cabac_refill(cab, 8);
  }
  return 0u;
}

static int cabac_mb_avail(const struct h264_dec *dec, int32_t x, int32_t y) {
  if (x < 0 || y < 0 || (uint32_t)x >= dec->mb_w || (uint32_t)y >= dec->mb_h)
    return 0;
  return dec->mbs[(uint32_t)y * dec->mb_w + (uint32_t)x].slice_id ==
         dec->cur_slice_id;
}

static uint32_t cabac_decode_intra_suffix(struct h264_cabac *cab, uint32_t base) {
  if (!h264_cabac_decode_bin(cab, base)) return 0u; /* I_4x4 */
  if (h264_cabac_decode_terminate(cab)) return 25u; /* I_PCM */
  {
    uint32_t cbp_l = h264_cabac_decode_bin(cab, base + 1u) ? 12u : 0u;
    uint32_t cbp_c = 0u;
    uint32_t pred;
    if (h264_cabac_decode_bin(cab, base + 2u)) {
      cbp_c = h264_cabac_decode_bin(cab, base + 2u) ? 8u : 4u;
    }
    pred = h264_cabac_decode_bin(cab, base + 3u) << 1;
    pred |= h264_cabac_decode_bin(cab, base + 3u);
    return 1u + cbp_l + cbp_c + pred;
  }
}

uint32_t h264_cabac_mb_skip_flag(struct h264_dec *dec, uint32_t mbx,
                                 uint32_t mby, uint8_t slice_type) {
  uint32_t base = (slice_type == H264_SLICE_B) ? 24u : 11u;
  uint32_t inc = 0u;
  if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby) &&
      !dec->mbs[mby * dec->mb_w + mbx - 1u].is_skip) {
    inc++;
  }
  if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1) &&
      !dec->mbs[(mby - 1u) * dec->mb_w + mbx].is_skip) {
    inc++;
  }
  return h264_cabac_decode_bin(&dec->cabac, base + inc);
}

uint32_t h264_cabac_mb_type(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                            uint8_t slice_type) {
  struct h264_cabac *cab = &dec->cabac;
  if (slice_type == H264_SLICE_I) {
    uint32_t inc = 0u;
    if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      if (a->is_i16x16 || a->is_ipcm) inc++;
    }
    if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      if (b->is_i16x16 || b->is_ipcm) inc++;
    }
    if (!h264_cabac_decode_bin(cab, 3u + inc)) return 0u; /* I_4x4 */
    if (h264_cabac_decode_terminate(cab)) return 25u;     /* I_PCM */
    {
      uint32_t cbp_l = h264_cabac_decode_bin(cab, 6u) ? 12u : 0u;
      uint32_t cbp_c = 0u, pred;
      if (h264_cabac_decode_bin(cab, 7u)) {
        cbp_c = h264_cabac_decode_bin(cab, 8u) ? 8u : 4u;
      }
      pred = h264_cabac_decode_bin(cab, 9u) << 1;
      pred |= h264_cabac_decode_bin(cab, 10u);
      return 1u + cbp_l + cbp_c + pred;
    }
  }
  if (slice_type == H264_SLICE_P) {
    if (!h264_cabac_decode_bin(cab, 14u)) {
      if (!h264_cabac_decode_bin(cab, 15u)) {
        return h264_cabac_decode_bin(cab, 16u) ? 3u : 0u; /* P_8x8 : P_L0_16x16 */
      }
      return h264_cabac_decode_bin(cab, 17u) ? 1u : 2u; /* 16x8 : 8x16 */
    }
    return 5u + cabac_decode_intra_suffix(cab, 17u);
  }
  /* H264_SLICE_B (ITU-T H.264 Table 9-37 & Table 9-39) */
  {
    uint32_t inc = 0u;
    if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      if (!a->is_direct) inc++;
    }
    if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      if (!b->is_direct) inc++;
    }
    if (!h264_cabac_decode_bin(cab, 27u + inc)) return 0u; /* B_Direct_16x16 */
    if (!h264_cabac_decode_bin(cab, 30u)) {
      return h264_cabac_decode_bin(cab, 32u) ? 2u : 1u; /* B_L1_16x16 : B_L0_16x16 */
    }
    {
      uint32_t b2 = h264_cabac_decode_bin(cab, 31u);
      uint32_t b3 = h264_cabac_decode_bin(cab, 32u);
      uint32_t b4 = h264_cabac_decode_bin(cab, 32u);
      uint32_t b5 = h264_cabac_decode_bin(cab, 32u);
      uint32_t code = (b2 << 3) | (b3 << 2) | (b4 << 1) | b5;
      if (code < 8u) return 3u + code; /* 110000..110111 -> 3..10 */
      if (code == 14u) return 11u;     /* 111110 -> B_L1_L0_8x16 */
      if (code == 15u) return 22u;     /* 111111 -> B_8x8 */
      if (code == 13u) {               /* 111101 -> Intra */
        return 23u + cabac_decode_intra_suffix(cab, 32u);
      }
      /* 111000x..111100x -> 12..21 (7-bit code) */
      {
        uint32_t b6 = h264_cabac_decode_bin(cab, 32u);
        return 12u + ((code - 8u) << 1) + b6;
      }
    }
  }
}

uint32_t h264_cabac_sub_mb_type(struct h264_cabac *cab, uint8_t slice_type) {
  if (slice_type == H264_SLICE_P) {
    if (h264_cabac_decode_bin(cab, 21u)) return 0u; /* P_L0_8x8 */
    if (!h264_cabac_decode_bin(cab, 22u)) return 1u; /* P_L0_8x4 */
    return h264_cabac_decode_bin(cab, 23u) ? 2u : 3u; /* P_L0_4x8 : P_L0_4x4 */
  }
  /* H264_SLICE_B (ITU-T H.264 Table 9-38) */
  if (!h264_cabac_decode_bin(cab, 36u)) return 0u; /* B_Direct_8x8 */
  if (!h264_cabac_decode_bin(cab, 37u)) {
    return h264_cabac_decode_bin(cab, 39u) ? 2u : 1u; /* B_L1_8x8 : B_L0_8x8 */
  }
  if (!h264_cabac_decode_bin(cab, 38u)) {
    if (!h264_cabac_decode_bin(cab, 39u)) {
      return h264_cabac_decode_bin(cab, 39u) ? 4u : 3u; /* 11001 : 11000 */
    }
    return h264_cabac_decode_bin(cab, 39u) ? 6u : 5u;   /* 11011 : 11010 */
  }
  if (!h264_cabac_decode_bin(cab, 39u)) {
    if (!h264_cabac_decode_bin(cab, 39u)) {
      return h264_cabac_decode_bin(cab, 39u) ? 8u : 7u; /* 111001 : 111000 */
    }
    return h264_cabac_decode_bin(cab, 39u) ? 10u : 9u;   /* 111011 : 111010 */
  }
  return h264_cabac_decode_bin(cab, 39u) ? 12u : 11u;    /* 11111 : 11110 */
}

uint32_t h264_cabac_prev_i4x4_flag(struct h264_cabac *cab) {
  return h264_cabac_decode_bin(cab, 68u);
}

uint32_t h264_cabac_rem_i4x4_mode(struct h264_cabac *cab) {
  uint32_t b0 = h264_cabac_decode_bin(cab, 69u);
  uint32_t b1 = h264_cabac_decode_bin(cab, 69u);
  uint32_t b2 = h264_cabac_decode_bin(cab, 69u);
  return b0 | (b1 << 1) | (b2 << 2);
}

uint32_t h264_cabac_intra_chroma_mode(struct h264_dec *dec, uint32_t mbx,
                                      uint32_t mby) {
  uint32_t inc = 0u;
  if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
    const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
    if (a->is_intra && !a->is_ipcm && a->intra_chroma_mode != 0u) inc++;
  }
  if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
    const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
    if (b->is_intra && !b->is_ipcm && b->intra_chroma_mode != 0u) inc++;
  }
  if (!h264_cabac_decode_bin(&dec->cabac, 64u + inc)) return 0u;
  if (!h264_cabac_decode_bin(&dec->cabac, 67u)) return 1u;
  return h264_cabac_decode_bin(&dec->cabac, 67u) ? 3u : 2u;
}

static int cabac_neighbor_ref_nz(const struct h264_dec *dec, uint32_t mbx,
                                 uint32_t mby, uint16_t cur_mask, int nx,
                                 int ny, int list) {
  int32_t tmbx = (int32_t)mbx, tmby = (int32_t)mby;
  int bx = nx, by = ny;
  if (bx < 0) { tmbx--; bx += 4; }
  if (by < 0) { tmby--; by += 4; }
  if (tmbx == (int32_t)mbx && tmby == (int32_t)mby) {
    if ((cur_mask & (uint16_t)(1u << (by * 4 + bx))) == 0u) return 0;
  } else if (!cabac_mb_avail(dec, tmbx, tmby)) {
    return 0;
  }
  {
    const struct h264_mb_state *m =
        &dec->mbs[(uint32_t)tmby * dec->mb_w + (uint32_t)tmbx];
    int p8 = ((by >> 1) << 1) | (bx >> 1);
    if (m->is_intra || m->is_direct || m->is_skip ||
        (m->direct_8x8_mask & (uint8_t)(1u << p8)) != 0u) return 0;
    return m->ref_idx[list][p8] > 0 ? 1 : 0;
  }
}

int32_t h264_cabac_ref_idx(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                           uint16_t cur_mask, int list, int bx, int by) {
  uint32_t inc = (uint32_t)cabac_neighbor_ref_nz(dec, mbx, mby, cur_mask,
                                                 bx - 1, by, list) +
                 2u * (uint32_t)cabac_neighbor_ref_nz(dec, mbx, mby, cur_mask,
                                                      bx, by - 1, list);
  int32_t val = 0;
  if (!h264_cabac_decode_bin(&dec->cabac, 54u + inc)) return 0;
  if (!h264_cabac_decode_bin(&dec->cabac, 58u)) return 1;
  val = 2;
  while (val < 32 && h264_cabac_decode_bin(&dec->cabac, 59u)) val++;
  return val;
}

static uint32_t cabac_neighbor_mvd(const struct h264_dec *dec, uint32_t mbx,
                                   uint32_t mby, uint16_t cur_mask, int nx,
                                   int ny, int list, int comp) {
  int32_t tmbx = (int32_t)mbx, tmby = (int32_t)mby;
  int bx = nx, by = ny;
  if (bx < 0) { tmbx--; bx += 4; }
  if (by < 0) { tmby--; by += 4; }
  if (tmbx == (int32_t)mbx && tmby == (int32_t)mby) {
    if ((cur_mask & (uint16_t)(1u << (by * 4 + bx))) == 0u) return 0u;
  } else if (!cabac_mb_avail(dec, tmbx, tmby)) {
    return 0u;
  }
  {
    const struct h264_mb_state *m =
        &dec->mbs[(uint32_t)tmby * dec->mb_w + (uint32_t)tmbx];
    int p8 = ((by >> 1) << 1) | (bx >> 1);
    if (m->is_intra || m->is_skip || m->is_direct ||
        (m->direct_8x8_mask & (uint8_t)(1u << p8)) != 0u) return 0u;
    if (m->ref_idx[list][p8] < 0) return 0u;
    return comp ? (uint32_t)m->mvd_y[list][by * 4 + bx]
                : (uint32_t)m->mvd_x[list][by * 4 + bx];
  }
}

static uint32_t cabac_ueg3_bypass(struct h264_cabac *cab) {
  int k = 3;
  uint32_t pfx = 0u, sfx = 0u;
  while (k < 24 && h264_cabac_decode_bypass(cab)) {
    pfx += (1u << k);
    k++;
  }
  while (k-- > 0) {
    sfx = (sfx << 1) | h264_cabac_decode_bypass(cab);
  }
  return pfx + sfx;
}

int16_t h264_cabac_mvd(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       uint16_t cur_mask, int list, int bx, int by, int comp,
                       uint16_t *out_abs) {
  static const uint8_t k_mvd_off[8] = {0, 3, 4, 5, 6, 6, 6, 6};
  uint32_t base = comp ? 47u : 40u;
  uint32_t sum = cabac_neighbor_mvd(dec, mbx, mby, cur_mask, bx - 1, by, list, comp) +
                 cabac_neighbor_mvd(dec, mbx, mby, cur_mask, bx, by - 1, list, comp);
  uint32_t inc0 = (sum < 3u) ? 0u : (sum > 32u ? 2u : 1u);
  uint32_t mag = 0u, sgn;

  if (!h264_cabac_decode_bin(&dec->cabac, base + inc0)) {
    if (out_abs) *out_abs = 0u;
    return 0;
  }
  mag = 1u;
  while (mag < 9u) {
    uint32_t b = h264_cabac_decode_bin(&dec->cabac, base + k_mvd_off[mag < 8u ? mag : 7u]);
    if (!b) break;
    mag++;
  }
  if (mag >= 9u) {
    mag = 9u + cabac_ueg3_bypass(&dec->cabac);
  }
  sgn = h264_cabac_decode_bypass(&dec->cabac);
  if (out_abs) *out_abs = (uint16_t)(mag > 65535u ? 65535u : mag);
  return sgn ? -(int16_t)mag : (int16_t)mag;
}

uint8_t h264_cabac_cbp(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       int is_intra) {
  uint8_t luma = 0u, chroma = 0u;
  int i;
  (void)is_intra;
  for (i = 0; i < 4; ++i) {
    int qx = i & 1, qy = i >> 1;
    uint32_t cond_a = 1u, cond_b = 1u;
    if (qx > 0) {
      cond_a = (luma & (1u << (qy * 2))) ? 0u : 1u;
    } else if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      cond_a = a->is_ipcm ? 0u : ((a->cbp_luma & (1u << (qy * 2 + 1))) ? 0u : 1u);
    } else {
      cond_a = 0u;
    }
    if (qy > 0) {
      cond_b = (luma & (1u << qx)) ? 0u : 1u;
    } else if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      cond_b = b->is_ipcm ? 0u : ((b->cbp_luma & (1u << (2 + qx))) ? 0u : 1u);
    } else {
      cond_b = 0u;
    }
    if (h264_cabac_decode_bin(&dec->cabac, 73u + cond_a + 2u * cond_b)) {
      luma |= (uint8_t)(1u << i);
    }
  }
  {
    uint32_t ca = 0u, cb = 0u;
    if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      ca = a->is_ipcm ? 1u : (a->cbp_chroma > 0u ? 1u : 0u);
    }
    if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      cb = b->is_ipcm ? 1u : (b->cbp_chroma > 0u ? 1u : 0u);
    }
    if (h264_cabac_decode_bin(&dec->cabac, 77u + ca + 2u * cb)) {
      uint32_t ca2 = 0u, cb2 = 0u;
      if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
        const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
        ca2 = a->is_ipcm ? 1u : (a->cbp_chroma == 2u ? 1u : 0u);
      }
      if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
        const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
        cb2 = b->is_ipcm ? 1u : (b->cbp_chroma == 2u ? 1u : 0u);
      }
      chroma = h264_cabac_decode_bin(&dec->cabac, 81u + ca2 + 2u * cb2) ? 2u : 1u;
    }
  }
  return (uint8_t)(luma | (chroma << 4));
}

int32_t h264_cabac_mb_qp_delta(struct h264_dec *dec) {
  uint32_t inc = dec->last_mb_qp_delta_nz ? 1u : 0u;
  uint32_t code = 0u;
  if (!h264_cabac_decode_bin(&dec->cabac, 60u + inc)) {
    dec->last_mb_qp_delta_nz = 0;
    return 0;
  }
  code = 1u;
  if (h264_cabac_decode_bin(&dec->cabac, 62u)) {
    code = 2u;
    while (code < 60u && h264_cabac_decode_bin(&dec->cabac, 63u)) code++;
  }
  dec->last_mb_qp_delta_nz = 1;
  return (code & 1u) ? (int32_t)((code + 1u) >> 1) : -(int32_t)(code >> 1);
}

static uint32_t cabac_cbf_ctx_inc(const struct h264_dec *dec, uint32_t mbx,
                                  uint32_t mby, int cat, int blk_idx,
                                  int is_cr) {
  const struct h264_mb_state *cur = &dec->mbs[mby * dec->mb_w + mbx];
  int ca = -1, cb = -1;
  if (cat == 0) { /* Luma DC */
    if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      ca = a->is_ipcm ? 1 : (a->is_i16x16 ? (int)a->cbf_luma_dc : 0);
    } else ca = cur->is_intra ? 1 : 0;
    if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      cb = b->is_ipcm ? 1 : (b->is_i16x16 ? (int)b->cbf_luma_dc : 0);
    } else cb = cur->is_intra ? 1 : 0;
  } else if (cat == 3) { /* Chroma DC */
    if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      ca = a->is_ipcm ? 1 : (int)(is_cr ? a->cbf_cr_dc : a->cbf_cb_dc);
    } else ca = cur->is_intra ? 1 : 0;
    if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      cb = b->is_ipcm ? 1 : (int)(is_cr ? b->cbf_cr_dc : b->cbf_cb_dc);
    } else cb = cur->is_intra ? 1 : 0;
  } else if (cat == 1 || cat == 2) { /* Luma 4x4 / AC */
    int bx = blk_idx & 3, by = blk_idx >> 2;
    if (bx > 0) ca = (int)cur->cbf_y[by * 4 + bx - 1];
    else if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      ca = a->is_ipcm ? 1 : (int)a->cbf_y[by * 4 + 3];
    } else ca = cur->is_intra ? 1 : 0;
    if (by > 0) cb = (int)cur->cbf_y[(by - 1) * 4 + bx];
    else if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      cb = b->is_ipcm ? 1 : (int)b->cbf_y[12 + bx];
    } else cb = cur->is_intra ? 1 : 0;
  } else { /* Chroma AC */
    int bx = blk_idx & 1, by = blk_idx >> 1;
    if (bx > 0) ca = (int)(is_cr ? cur->cbf_cr[by * 2] : cur->cbf_cb[by * 2]);
    else if (cabac_mb_avail(dec, (int32_t)mbx - 1, (int32_t)mby)) {
      const struct h264_mb_state *a = &dec->mbs[mby * dec->mb_w + mbx - 1u];
      ca = a->is_ipcm ? 1 : (int)(is_cr ? a->cbf_cr[by * 2 + 1] : a->cbf_cb[by * 2 + 1]);
    } else ca = cur->is_intra ? 1 : 0;
    if (by > 0) cb = (int)(is_cr ? cur->cbf_cr[bx] : cur->cbf_cb[bx]);
    else if (cabac_mb_avail(dec, (int32_t)mbx, (int32_t)mby - 1)) {
      const struct h264_mb_state *b = &dec->mbs[(mby - 1u) * dec->mb_w + mbx];
      cb = b->is_ipcm ? 1 : (int)(is_cr ? b->cbf_cr[2 + bx] : b->cbf_cb[2 + bx]);
    } else cb = cur->is_intra ? 1 : 0;
  }
  return (uint32_t)ca + 2u * (uint32_t)cb;
}

static uint32_t cabac_ueg0_bypass(struct h264_cabac *cab) {
  int k = 0;
  uint32_t pfx = 0u, sfx = 0u;
  while (k < 24 && h264_cabac_decode_bypass(cab)) {
    pfx += (1u << k);
    k++;
  }
  while (k-- > 0) {
    sfx = (sfx << 1) | h264_cabac_decode_bypass(cab);
  }
  return pfx + sfx;
}

int h264_cabac_decode_block(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                            int cat, int blk_idx, int is_cr, int max_coeff,
                            int16_t *out_level, uint8_t *out_nz,
                            uint8_t *out_cbf) {
  static const uint32_t k_cbf_base[5] = {85u, 89u, 93u, 97u, 101u};
  static const uint32_t k_sig_base[5] = {105u, 120u, 134u, 149u, 152u};
  static const uint32_t k_last_base[5] = {166u, 181u, 195u, 210u, 213u};
  static const uint32_t k_abs_base[5] = {227u, 237u, 247u, 257u, 266u};
  static const uint32_t k_abs_max_b1[5] = {4u, 4u, 4u, 3u, 4u};
  uint32_t cbf_ctx = k_cbf_base[cat] + cabac_cbf_ctx_inc(dec, mbx, mby, cat, blk_idx, is_cr);
  uint32_t cbf = h264_cabac_decode_bin(&dec->cabac, cbf_ctx);
  uint8_t sig_pos[16];
  int i, nz = 0;

  for (i = 0; i < 16; ++i) out_level[i] = 0;
  if (out_cbf) *out_cbf = (uint8_t)cbf;
  if (out_nz) *out_nz = 0u;
  if (!cbf) return CAPY_VIDEO_OK;

  for (i = 0; i < max_coeff - 1; ++i) {
    if (h264_cabac_decode_bin(&dec->cabac, k_sig_base[cat] + (uint32_t)i)) {
      sig_pos[nz++] = (uint8_t)i;
      if (h264_cabac_decode_bin(&dec->cabac, k_last_base[cat] + (uint32_t)i)) {
        break;
      }
    }
  }
  if (i == max_coeff - 1) sig_pos[nz++] = (uint8_t)(max_coeff - 1);

  {
    int num_gt1 = 0, num_eq1 = 0;
    uint32_t ab = k_abs_base[cat];
    uint32_t max_b1 = k_abs_max_b1[cat];
    int start_idx = (cat == 1 || cat == 4) ? 1 : 0;
    for (i = nz - 1; i >= 0; --i) {
      uint32_t inc0 = (num_gt1 != 0) ? 0u : (uint32_t)(num_eq1 < 3 ? (num_eq1 + 1) : 4);
      uint32_t mag = 1u;
      if (h264_cabac_decode_bin(&dec->cabac, ab + inc0)) {
        uint32_t inc1 = 5u + (uint32_t)(num_gt1 < (int)max_b1 ? num_gt1 : (int)max_b1);
        uint32_t cnt = 1u;
        while (cnt < 14u && h264_cabac_decode_bin(&dec->cabac, ab + inc1)) cnt++;
        if (cnt == 14u) mag = 15u + cabac_ueg0_bypass(&dec->cabac);
        else mag = 1u + cnt;
        num_gt1++;
      } else {
        num_eq1++;
      }
      {
        uint32_t sgn = h264_cabac_decode_bypass(&dec->cabac);
        int16_t lv = sgn ? -(int16_t)mag : (int16_t)mag;
        int pos = (int)sig_pos[i] + start_idx;
        if (max_coeff == 4) {
          out_level[pos] = lv;
        } else if (pos < 16) {
          out_level[k_cabac_zz4[pos]] = lv;
        }
      }
    }
  }
  if (out_nz) *out_nz = (uint8_t)nz;
  return CAPY_VIDEO_OK;
}

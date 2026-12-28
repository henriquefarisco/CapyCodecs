#ifndef CAPY_CODECS_H264_MB_INTERNAL_H
#define CAPY_CODECS_H264_MB_INTERNAL_H

#include "h264_cabac.h"
#include "h264_internal.h"

static inline void h264_mb_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static inline int h264_mb_avail(const struct h264_dec *dec, int32_t x,
                                int32_t y) {
  if (x < 0 || y < 0 || (uint32_t)x >= dec->mb_w || (uint32_t)y >= dec->mb_h) {
    return 0;
  }
  return dec->mbs[(uint32_t)y * dec->mb_w + (uint32_t)x].slice_id ==
         dec->cur_slice_id;
}

int h264_get_nc_luma(const struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                     int bx, int by);
int h264_decode_residual_block(struct h264_dec *dec, struct h264_bs *bs,
                               const struct h264_slice_hdr *sh, uint32_t mbx,
                               uint32_t mby, int cat, int blk_idx, int is_cr,
                               int max_coeff, int16_t *coeff, uint8_t *nz);
int h264_decode_chroma_residual(struct h264_dec *dec, struct h264_bs *bs,
                                const struct h264_slice_hdr *sh, uint32_t mbx,
                                uint32_t mby, int cbp_chroma, int32_t qp_y);

int h264_decode_mb_i4x4(struct h264_dec *dec, struct h264_bs *bs,
                        const struct h264_slice_hdr *sh, uint32_t mbx,
                        uint32_t mby, int32_t *cur_qp);
int h264_decode_mb_i16x16(struct h264_dec *dec, struct h264_bs *bs,
                          const struct h264_slice_hdr *sh, uint32_t mbx,
                          uint32_t mby, uint32_t i16_idx, int32_t *cur_qp);
int h264_decode_mb_ipcm(struct h264_dec *dec, struct h264_bs *bs, uint32_t mbx,
                        uint32_t mby, int32_t *cur_qp);

void h264_predict_pskip_mv(const struct h264_dec *dec, uint32_t mbx,
                           uint32_t mby, int16_t *pmx, int16_t *pmy);
void h264_fill_mv_rect(struct h264_mb_state *mb, uint16_t *mask, int list,
                       int bx, int by, int bw4, int bh4, int8_t ref_idx,
                       int16_t mx, int16_t my, uint16_t ax, uint16_t ay);
void h264_mc_rect_pred(struct h264_dec *dec, const struct h264_slice_hdr *sh,
                       uint32_t mbx, uint32_t mby, int bx, int by, int bw4,
                       int bh4, int8_t r0, int16_t m0x, int16_t m0y, int8_t r1,
                       int16_t m1x, int16_t m1y);
void h264_decode_b_direct_mb(struct h264_dec *dec,
                             const struct h264_slice_hdr *sh, uint32_t mbx,
                             uint32_t mby, int is_skip);
int h264_decode_mb_p(struct h264_dec *dec, struct h264_bs *bs,
                     const struct h264_slice_hdr *sh, uint32_t mbx,
                     uint32_t mby, uint32_t ptype, int32_t *cur_qp);
int h264_decode_mb_b(struct h264_dec *dec, struct h264_bs *bs,
                     const struct h264_slice_hdr *sh, uint32_t mbx,
                     uint32_t mby, uint32_t btype, int32_t *cur_qp);

#endif /* CAPY_CODECS_H264_MB_INTERNAL_H */

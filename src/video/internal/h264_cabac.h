#ifndef CAPY_CODECS_H264_CABAC_H
#define CAPY_CODECS_H264_CABAC_H

#include "h264_internal.h"

/* Initialize CABAC context models and arithmetic engine from byte-aligned bs. */
int h264_cabac_init_slice(struct h264_cabac *cab, struct h264_bs *bs,
                          uint8_t slice_type, uint8_t cabac_init_idc,
                          int32_t slice_qp);

/* Core arithmetic engine primitives (ITU-T H.264 §9.3.3.2). */
uint32_t h264_cabac_decode_bin(struct h264_cabac *cab, uint32_t ctx_idx);
uint32_t h264_cabac_decode_bypass(struct h264_cabac *cab);
uint32_t h264_cabac_decode_terminate(struct h264_cabac *cab);

/* High-level syntax element decoders (ITU-T H.264 §9.3.3.1). */
uint32_t h264_cabac_mb_skip_flag(struct h264_dec *dec, uint32_t mbx,
                                 uint32_t mby, uint8_t slice_type);
uint32_t h264_cabac_mb_type(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                            uint8_t slice_type);
uint32_t h264_cabac_sub_mb_type(struct h264_cabac *cab, uint8_t slice_type);
uint32_t h264_cabac_prev_i4x4_flag(struct h264_cabac *cab);
uint32_t h264_cabac_rem_i4x4_mode(struct h264_cabac *cab);
uint32_t h264_cabac_intra_chroma_mode(struct h264_dec *dec, uint32_t mbx,
                                      uint32_t mby);
int32_t h264_cabac_ref_idx(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                           uint16_t cur_mask, int list, int bx, int by);
int16_t h264_cabac_mvd(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       uint16_t cur_mask, int list, int bx, int by, int comp,
                       uint16_t *out_abs);
uint8_t h264_cabac_cbp(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                       int is_intra);
int32_t h264_cabac_mb_qp_delta(struct h264_dec *dec);

/* Residual block decoder (ITU-T H.264 §7.3.5.3.2 & §9.3.3.1.1.9).
 * cat: 0=LumaDC(16), 1=LumaAC(15), 2=Luma4x4(16), 3=ChromaDC(4), 4=ChromaAC(15) */
int h264_cabac_decode_block(struct h264_dec *dec, uint32_t mbx, uint32_t mby,
                            int cat, int blk_idx, int is_cr, int max_coeff,
                            int16_t *out_level, uint8_t *out_nz,
                            uint8_t *out_cbf);

/* Read 256+64+64 raw bytes after terminate=1 for I_PCM, then re-init engine. */
int h264_cabac_read_ipcm_bytes(struct h264_cabac *cab, uint8_t *dst, size_t n);
int h264_cabac_reinit_engine(struct h264_cabac *cab);

#endif /* CAPY_CODECS_H264_CABAC_H */

#ifndef CAPY_CODECS_H264_INTERNAL_H
#define CAPY_CODECS_H264_INTERNAL_H

#include "../capy_video.h"
#include "mp4_demux.h"

#define H264_MAX_SPS 4u
#define H264_MAX_PPS 4u
#define H264_MAX_REFS 16u
#define H264_MAX_GOP_DECODE 300u

/* ITU-T H.264 NAL unit types */
#define H264_NAL_SLICE 1u
#define H264_NAL_IDR_SLICE 5u
#define H264_NAL_SEI 6u
#define H264_NAL_SPS 7u
#define H264_NAL_PPS 8u
#define H264_NAL_AUD 9u

/* Slice types (normalized modulo 5) */
#define H264_SLICE_P 0u
#define H264_SLICE_B 1u
#define H264_SLICE_I 2u

struct h264_bs {
  const uint8_t *data;
  size_t size;
  size_t byte_pos;
  uint32_t zero_cnt;
  uint64_t bit_buf;
  int bit_cnt;
  int error;
};

struct h264_sps {
  int valid;
  uint8_t sps_id;
  uint8_t profile_idc;
  uint8_t level_idc;
  uint8_t chroma_format_idc;
  uint8_t log2_max_frame_num;
  uint8_t poc_type;
  uint8_t log2_max_poc_lsb;
  uint8_t delta_pic_order_always_zero;
  uint8_t max_num_ref_frames;
  uint8_t frame_mbs_only;
  uint8_t direct_8x8_inference;
  uint32_t mb_width;
  uint32_t mb_height;
  uint32_t crop_left;
  uint32_t crop_right;
  uint32_t crop_top;
  uint32_t crop_bottom;
  uint32_t width;
  uint32_t height;
  uint8_t full_range;
  uint8_t matrix_coeffs; /* 1 = BT.709, 5/6 = BT.601 */
  uint32_t fps_num;
  uint32_t fps_den;
  uint8_t has_scaling_matrix;
  uint8_t scaling_list_present;
  uint8_t scaling_list_4x4[6][16];
  uint8_t scaling_list_8x8[2][64];
};

struct h264_pps {
  int valid;
  uint8_t pps_id;
  uint8_t sps_id;
  uint8_t entropy_coding_mode;
  uint8_t bottom_field_pic_order_present;
  uint8_t num_ref_idx_l0_default_active; /* 1-based */
  uint8_t num_ref_idx_l1_default_active; /* 1-based */
  uint8_t weighted_pred;
  uint8_t weighted_bipred_idc;
  int8_t pic_init_qp_minus26;
  int8_t chroma_qp_index_offset;
  int8_t second_chroma_qp_index_offset;
  uint8_t deblocking_control_present;
  uint8_t constrained_intra_pred;
  uint8_t redundant_pic_cnt_present;
  uint8_t transform_8x8_mode_flag;
  uint8_t has_scaling_matrix;
  uint8_t scaling_list_present;
  uint8_t scaling_list_4x4[6][16];
  uint8_t scaling_list_8x8[2][64];
};

struct h264_pwt {
  uint8_t luma_log2_denom;
  uint8_t chroma_log2_denom;
  uint8_t luma_used[2][H264_MAX_REFS];
  int8_t luma_w[2][H264_MAX_REFS];
  int8_t luma_o[2][H264_MAX_REFS];
  uint8_t chroma_used[2][H264_MAX_REFS];
  int8_t chroma_w[2][H264_MAX_REFS][2];
  int8_t chroma_o[2][H264_MAX_REFS][2];
};

struct h264_slice_hdr {
  uint8_t nal_ref_idc;
  uint8_t nal_unit_type;
  uint32_t first_mb_in_slice;
  uint8_t slice_type; /* 0 = P, 1 = B, 2 = I */
  uint8_t pps_id;
  uint32_t frame_num;
  uint32_t idr_pic_id;
  uint32_t poc_lsb;
  int32_t pic_order_cnt;
  uint8_t direct_spatial_mv_pred_flag;
  uint8_t num_ref_idx_l0_active; /* 1-based */
  uint8_t num_ref_idx_l1_active; /* 1-based */
  uint8_t cabac_init_idc;
  int32_t slice_qp;
  uint8_t disable_deblocking_idc;
  int8_t alpha_c0_offset;
  int8_t beta_offset;
  int has_mmco_reset;
  uint32_t mmco_unmark_pic_num[H264_MAX_REFS];
  uint8_t mmco_unmark_count;
  /* Reference list modification (L0 and L1) */
  int has_ref_reorder;
  uint32_t reorder_pic_num[H264_MAX_REFS];
  uint8_t reorder_count;
  int has_ref_reorder_l1;
  uint32_t reorder_l1_pic_num[H264_MAX_REFS];
  uint8_t reorder_l1_count;
  /* Prediction weight table */
  int has_pwt;
  struct h264_pwt pwt;
};

struct h264_mb_state {
  uint8_t is_intra;
  uint8_t is_skip;
  uint8_t is_i16x16;
  uint8_t is_ipcm;
  uint8_t is_direct;
  uint8_t direct_8x8_mask;
  uint8_t tx_size_8x8;
  uint8_t qp;
  uint8_t slice_id;
  uint8_t cbp;
  uint8_t cbp_luma;
  uint8_t cbp_chroma;
  uint8_t intra_chroma_mode;
  uint8_t cbf_luma_dc;
  uint8_t cbf_cb_dc;
  uint8_t cbf_cr_dc;
  uint8_t cbf_y[16];
  uint8_t cbf_cb[4];
  uint8_t cbf_cr[4];
  uint8_t nz_y[16];
  uint8_t nz_cb[4];
  uint8_t nz_cr[4];
  uint8_t intra4x4_mode[16];
  int16_t mv_x[2][16];
  int16_t mv_y[2][16];
  int8_t ref_idx[2][4];
  uint16_t mvd_x[2][16];
  uint16_t mvd_y[2][16];
};

struct h264_frame {
  uint8_t *y;
  uint8_t *cb;
  uint8_t *cr;
  int16_t *col_mv_x;
  int16_t *col_mv_y;
  int32_t *col_ref_poc;
  uint8_t *col_is_intra;
  int valid;
  int is_ref;
  int output_pending;
  uint32_t frame_num;
  uint32_t age;
  int32_t poc;
  uint32_t delay_ms;
  uint32_t pic_seq;
  uint32_t gop_id;
};

struct h264_cabac_ctx {
  uint8_t state;
  uint8_t mps;
};

struct h264_cabac {
  struct h264_bs *bs;
  uint32_t range;
  uint32_t offset;
  int bits_left;
  int eof;
  struct h264_cabac_ctx ctx[460];
};

struct h264_dec {
  struct h264_sps sps[H264_MAX_SPS];
  struct h264_pps pps[H264_MAX_PPS];
  const struct h264_sps *active_sps;
  const struct h264_pps *active_pps;
  uint32_t mb_w;
  uint32_t mb_h;
  uint32_t pic_w;
  uint32_t pic_h;
  uint32_t uv_w;
  uint32_t uv_h;
  struct h264_mb_state *mbs;
  struct h264_frame cur;
  struct h264_frame dpb[H264_MAX_REFS];
  uint32_t dpb_cap;
  uint32_t frame_counter;
  uint32_t pic_seq_counter;
  /* Active reference lists L0 & L1 for current slice */
  const struct h264_frame *ref_l0[H264_MAX_REFS];
  uint32_t ref_l0_count;
  const struct h264_frame *ref_l1[H264_MAX_REFS];
  uint32_t ref_l1_count;
  /* Implicit bipred weights w0/w1 per [i0][i1] (scaled by 1/64) */
  int16_t imp_w0[H264_MAX_REFS][H264_MAX_REFS];
  int16_t imp_w1[H264_MAX_REFS][H264_MAX_REFS];
  /* POC type 0 state */
  int32_t prev_poc_msb;
  uint32_t prev_poc_lsb;
  int prev_has_mmco5;
  uint32_t gop_counter;
  uint8_t use_scaling_matrix;
  uint8_t scale4x4[6][16];
  uint8_t scale8x8[2][64];
  int last_mb_qp_delta_nz;
  uint8_t cur_slice_id;
  int allocated;
  struct h264_cabac cabac;
};

static inline int32_t h264_asr(int32_t x, int shift) {
  if (shift <= 0) return x;
  if (x >= 0) return x >> shift;
  return -(int32_t)(((uint32_t)(-(x + 1))) >> shift) - 1;
}

static inline uint8_t h264_clip_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static inline int32_t h264_clip_i32(int32_t v, int32_t lo, int32_t hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

/* h264_bitstream.c */
void h264_bs_init(struct h264_bs *bs, const uint8_t *data, size_t size);
uint32_t h264_bs_peek_bits(struct h264_bs *bs, int n);
void h264_bs_skip_bits(struct h264_bs *bs, int n);
uint32_t h264_bs_read_bits(struct h264_bs *bs, int n);
uint32_t h264_bs_read_u1(struct h264_bs *bs);
uint32_t h264_bs_read_ue(struct h264_bs *bs);
int32_t h264_bs_read_se(struct h264_bs *bs);
uint32_t h264_bs_read_te(struct h264_bs *bs, uint32_t max_val);
void h264_bs_align_byte(struct h264_bs *bs);
int h264_bs_read_aligned_bytes(struct h264_bs *bs, uint8_t *dst, size_t n);
int h264_bs_next_rbsp_byte(struct h264_bs *bs, uint8_t *out);

int h264_next_annexb_nal(const uint8_t *data, size_t size, size_t *pos,
                         const uint8_t **nal_out, size_t *nal_len_out);
int h264_next_avcc_nal(const uint8_t *data, size_t size, size_t *pos,
                       uint8_t nal_length_size, const uint8_t **nal_out,
                       size_t *nal_len_out);
int h264_parse_sps(const uint8_t *nal, size_t len, struct h264_sps *out);
int h264_parse_pps(const uint8_t *nal, size_t len, struct h264_pps *out);
int h264_parse_slice_header(struct h264_bs *bs, uint8_t nal_hdr,
                            const struct h264_sps *sps_arr,
                            const struct h264_pps *pps_arr,
                            struct h264_slice_hdr *out,
                            const struct h264_sps **out_sps,
                            const struct h264_pps **out_pps);

/* h264_cavlc.c */
int h264_cavlc_decode_block(struct h264_bs *bs, int nC, int max_coeff,
                            int16_t *out_level, uint8_t *out_nz);
uint8_t h264_chroma_qp(int32_t qp_y, int8_t offset);
void h264_inv_hadamard_luma_dc(int16_t coeff[16], int32_t qp);
void h264_inv_hadamard_chroma_dc(int16_t coeff[4], int32_t qpc);
void h264_idct4x4_add(uint8_t *dst, uint32_t stride, const int16_t coeff[16],
                      int32_t qp, int has_dc_override, int16_t dc_val);

/* h264_pred.c */
void h264_intra4x4_pred(uint8_t *dst, uint32_t stride, int mode, int has_top,
                        int has_left, int has_tr, int has_tl,
                        const uint8_t *top, const uint8_t *left, uint8_t tl);
void h264_intra16x16_pred(uint8_t *dst, uint32_t stride, int mode, int has_top,
                          int has_left, const uint8_t *top, const uint8_t *left,
                          uint8_t tl);
void h264_intra_chroma_pred(uint8_t *dst, uint32_t stride, int mode,
                            int has_top, int has_left, const uint8_t *top,
                            const uint8_t *left, uint8_t tl);
void h264_mc_luma(uint8_t *dst, uint32_t dst_stride, const uint8_t *ref,
                  uint32_t ref_w, uint32_t ref_h, int32_t x_qpel,
                  int32_t y_qpel, int bw, int bh);
void h264_mc_chroma(uint8_t *dst, uint32_t dst_stride, const uint8_t *ref,
                    uint32_t ref_w, uint32_t ref_h, int32_t x_ep,
                    int32_t y_ep, int bw, int bh);
void h264_weight_uni(uint8_t *dst, uint32_t stride, int bw, int bh,
                     int log2_denom, int32_t w, int32_t o);
void h264_weight_bi(uint8_t *dst, uint32_t stride, const uint8_t *p0,
                    const uint8_t *p1, uint32_t p_stride, int bw, int bh,
                    int log2_denom, int32_t w0, int32_t o0, int32_t w1,
                    int32_t o1, int implicit_mode);
void h264_avg_bi(uint8_t *dst, uint32_t stride, const uint8_t *p0,
                 const uint8_t *p1, uint32_t p_stride, int bw, int bh);
void h264_deblock_frame(struct h264_dec *dec,
                        const struct h264_slice_hdr *sh);

/* h264_tx8x8.c: High profile 8x8 transform, scaling lists, Intra_8x8 */
void h264_fill_flat_scaling(uint8_t s4[6][16], uint8_t s8[2][64]);
void h264_parse_scaling_list(struct h264_bs *bs, uint8_t *dst, int sz,
                             int is_inter, int *use_default);
void h264_apply_scaling_fallback(uint8_t s4[6][16], uint8_t s8[2][64],
                                 int idx, int has_sps_base,
                                 const uint8_t base4[6][16],
                                 const uint8_t base8[2][64]);
void h264_resolve_scaling_lists(struct h264_dec *dec,
                                const struct h264_sps *sps,
                                const struct h264_pps *pps);
void h264_intra8x8_pred(uint8_t *dst, uint32_t stride, int mode, int has_top,
                        int has_left, int has_tr, int has_tl,
                        const uint8_t *top, const uint8_t *left, uint8_t tl);
void h264_idct4x4_add_scaled(uint8_t *dst, uint32_t stride,
                             const int16_t coeff[16], int32_t qp,
                             int has_dc_override, int16_t dc_val,
                             const uint8_t scale4[16]);
void h264_inv_hadamard_luma_dc_scaled(int16_t coeff[16], int32_t qp, uint8_t s0);
void h264_inv_hadamard_chroma_dc_scaled(int16_t coeff[4], int32_t qpc, uint8_t s0);
void h264_idct8x8_add(uint8_t *dst, uint32_t stride, const int16_t coeff[64],
                      int32_t qp, const uint8_t scale8[64]);
uint32_t h264_cabac_tx_size_8x8(struct h264_dec *dec, uint32_t mbx, uint32_t mby);
int h264_cabac_decode_block_8x8(struct h264_dec *dec, int16_t out_level[64],
                                uint8_t *out_nz);
int h264_cavlc_decode_block_8x8(struct h264_dec *dec, struct h264_bs *bs,
                                uint32_t mbx, uint32_t mby, int q8,
                                int16_t out_level[64], uint8_t *out_nz);
void h264_yuv420_to_argb32(const struct h264_frame *f,
                           const struct h264_sps *sps, uint32_t *argb);

/* h264_mb.c */
int h264_decode_slice_mbs(struct h264_dec *dec, struct h264_bs *bs,
                          const struct h264_slice_hdr *sh);

/* h264_decode.c */
int h264_annexb_detect(const uint8_t *data, size_t size);
int h264_annexb_probe(const uint8_t *data, size_t size,
                      const struct capy_video_limits *lim,
                      struct capy_video_info *out_info);
int h264_annexb_decode_frame(const uint8_t *data, size_t size,
                             uint32_t frame_index,
                             const struct capy_image_allocator *alloc,
                             const struct capy_video_limits *lim,
                             struct capy_video_frame *out_frame);
int h264_mp4_decode_frame(const uint8_t *data, size_t size,
                          const struct mp4_demux *mp4, uint32_t frame_index,
                          const struct capy_image_allocator *alloc,
                          const struct capy_video_limits *lim,
                          struct capy_video_frame *out_frame);

/* Persistent H.264 streaming decoder helpers for capy_video_session */
struct h264_dec *h264_session_create(const uint8_t *data, size_t size,
                                     const struct mp4_demux *mp4,
                                     const struct capy_image_allocator *alloc);
void h264_session_reset(struct h264_dec *dec);
int h264_session_decode_sample(struct h264_dec *dec, const uint8_t *data,
                               size_t size, const struct mp4_demux *mp4,
                               uint32_t sample_idx,
                               const struct capy_image_allocator *alloc,
                               const struct capy_video_limits *lim,
                               int flush_out,
                               struct capy_video_frame *out_frame,
                               int *got_frame);
void h264_session_destroy(struct h264_dec *dec,
                          const struct capy_image_allocator *alloc);

#endif /* CAPY_CODECS_H264_INTERNAL_H */

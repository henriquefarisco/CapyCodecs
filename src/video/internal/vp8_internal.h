#ifndef CAPY_CODECS_VP8_INTERNAL_H
#define CAPY_CODECS_VP8_INTERNAL_H

#include "../capy_video.h"

/* VP8 motion vector stored in 1/8-pel luma units (RFC 6386 §17/§18). */
struct vp8_mv {
  int16_t row;
  int16_t col;
};

/* Reference frame IDs (RFC 6386 §16.1). */
#define VP8_REF_INTRA 0
#define VP8_REF_LAST 1
#define VP8_REF_GOLDEN 2
#define VP8_REF_ALTREF 3

/* Macroblock prediction modes (RFC 6386 §16.1). */
#define VP8_DC_PRED 0
#define VP8_V_PRED 1
#define VP8_H_PRED 2
#define VP8_TM_PRED 3
#define VP8_B_PRED 4
#define VP8_NEARESTMV 5
#define VP8_NEARMV 6
#define VP8_ZEROMV 7
#define VP8_NEWMV 8
#define VP8_SPLITMV 9

/* Sub-block MV modes for SPLITMV (RFC 6386 §16.4). */
#define VP8_LEFT4X4 0
#define VP8_ABOVE4X4 1
#define VP8_ZERO4X4 2
#define VP8_NEW4X4 3

struct vp8_yuv_buf {
  uint8_t *y;
  uint8_t *u;
  uint8_t *v;
  uint32_t y_stride;
  uint32_t uv_stride;
  uint32_t mb_w;
  uint32_t mb_h;
};

struct vp8_mb_info {
  uint8_t ref_frame;
  uint8_t y_mode;
  uint8_t uv_mode;
  uint8_t seg_id;
  uint8_t skip_coeff;
  struct vp8_mv mv;
  struct vp8_mv bmi_mv[16];
  uint8_t bmode[16];
};

struct vp8_nz_ctx {
  uint8_t y[4];
  uint8_t u[2];
  uint8_t v[2];
  uint8_t y2;
  uint8_t bmode[4];
};

struct vp8_quant {
  int y1_dc, y1_ac;
  int y2_dc, y2_ac;
  int uv_dc, uv_ac;
};

struct vp8_probs_state {
  uint8_t coeff[4][8][3][11];
  uint8_t ymode[4];
  uint8_t uv_mode[3];
  uint8_t mv[2][19];
};

struct vp8_video_dec {
  struct capy_image_allocator alloc;
  uint32_t width;
  uint32_t height;
  uint32_t mb_w;
  uint32_t mb_h;
  int initialized;
  int have_ref[4]; /* LAST/GOLDEN/ALTREF valid flags */
  struct vp8_yuv_buf frames[4]; /* 0 = scratch/current, 1 = LAST, 2 = GOLDEN, 3 = ALTREF */
  struct vp8_mb_info *mb_info;
  struct vp8_nz_ctx *top_nz;
  struct vp8_probs_state probs;
  struct vp8_probs_state saved_probs;
  int seg_enabled;
  int seg_abs_delta;
  int seg_q[4];
  int seg_lf[4];
  uint8_t seg_prob[3];
  int lf_delta_enabled;
  int lf_ref_delta[4];
  int lf_mode_delta[4];
  int show_frame;
  int last_is_keyframe;
  uint32_t frames_decoded;
};

/* Public internal API consumed by video_decode.c. */
int vp8_video_dec_create(struct vp8_video_dec **out_dec,
                         const struct capy_image_allocator *alloc);
void vp8_video_dec_reset(struct vp8_video_dec *dec);
void vp8_video_dec_destroy(struct vp8_video_dec *dec);
int vp8_video_dec_decode(struct vp8_video_dec *dec, const uint8_t *data,
                         size_t len, const struct capy_video_limits *lim,
                         struct capy_video_frame *out_frame, int *out_show);
int vp8_frame_is_keyframe(const uint8_t *data, size_t len);

/* Shared prediction and loop-filter helpers (vp8_pred.c). */
void vp8_p_pred_intra_nxn(uint8_t *dst, uint32_t stride, int sz, int mode,
                          uint32_t mbx, uint32_t mby);
void vp8_p_pred_intra_4x4(uint8_t *dst, uint32_t stride, int mode,
                          int has_top, int has_left, const uint8_t tr[4]);
void vp8_p_mc_luma(const uint8_t *ref, uint32_t stride, int ref_w, int ref_h,
                   int base_x, int base_y, int bw, int bh,
                   struct vp8_mv mv, uint8_t *dst, uint32_t dst_stride);
void vp8_p_mc_chroma(const uint8_t *ref, uint32_t stride, int ref_w, int ref_h,
                     int base_x, int base_y, int bw, int bh,
                     int mv_row_8, int mv_col_8,
                     uint8_t *dst, uint32_t dst_stride);
void vp8_p_loop_filter(struct vp8_yuv_buf *fb, const struct vp8_mb_info *mbs,
                       int filter_type, int lf_level, int sharpness,
                       int seg_enabled, int seg_abs, const int seg_lf[4],
                       int delta_enabled, const int ref_delta[4],
                       const int mode_delta[4]);

#endif /* CAPY_CODECS_VP8_INTERNAL_H */

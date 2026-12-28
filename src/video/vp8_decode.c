/* Full RFC 6386 VP8 video decoder (keyframes + inter P-frames + Golden/AltRef). */
#include "internal/vp8_internal.h"
#include "internal/vp8_tables.h"
#include "internal/webp_vp8_tables.h"

static void vp8d_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

static void vp8d_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0u; i < n; ++i) d[i] = s[i];
}

static inline void *vp8d_alloc(const struct capy_image_allocator *a, size_t n) {
  return (a && a->alloc && n > 0u) ? a->alloc(n, a->user_data) : 0;
}

static inline void vp8d_free(const struct capy_image_allocator *a, void *p) {
  if (a && a->free && p) a->free(p, a->user_data);
}

static inline uint32_t vp8d_u24le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static inline uint16_t vp8d_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint8_t vp8d_clip8(int v) {
  return v < 0 ? 0u : (v > 255 ? 255u : (uint8_t)v);
}

static inline int vp8d_clip_q(int q) {
  return q < 0 ? 0 : (q > 127 ? 127 : q);
}

/* ---- Boolean entropy coder ---- */

struct vp8d_br {
  const uint8_t *buf;
  size_t pos;
  size_t end;
  uint32_t range;
  uint32_t value;
  int bit_count;
};

static void br_init(struct vp8d_br *d, const uint8_t *buf, size_t len) {
  d->buf = buf; d->pos = 0u; d->end = len;
  d->range = 255u; d->value = 0u; d->bit_count = 0;
  if (d->pos < d->end) d->value = (uint32_t)d->buf[d->pos++] << 8;
  if (d->pos < d->end) d->value |= (uint32_t)d->buf[d->pos++];
}

static int br_read(struct vp8d_br *d, uint32_t prob) {
  uint32_t split = 1u + (((d->range - 1u) * prob) >> 8);
  uint32_t split_v = split << 8;
  int bit;
  if (d->value >= split_v) {
    d->range -= split; d->value -= split_v; bit = 1;
  } else {
    d->range = split; bit = 0;
  }
  while (d->range < 128u) {
    d->range <<= 1;
    d->value = (d->value << 1) & 0xFFFFu;
    if (++d->bit_count == 8) {
      d->bit_count = 0;
      if (d->pos < d->end) d->value |= (uint32_t)d->buf[d->pos++];
    }
  }
  return bit;
}

static uint32_t br_lit(struct vp8d_br *d, int n) {
  uint32_t v = 0u;
  while (n-- > 0) v = (v << 1) | (uint32_t)br_read(d, 128u);
  return v;
}

static int br_slit(struct vp8d_br *d, int n) {
  int v = (int)br_lit(d, n);
  return br_read(d, 128u) ? -v : v;
}

static int br_tree(struct vp8d_br *d, const int8_t *tree, const uint8_t *probs) {
  int i = 0;
  do { i = tree[i + br_read(d, probs[i >> 1])]; } while (i > 0);
  return -i;
}

static int br_read_extra(struct vp8d_br *br, int cat) {
  const uint8_t *p = k_vp8p_cats[cat];
  int v = 0;
  for (int i = 0; p[i] != 0u; ++i) v = (v << 1) | br_read(br, p[i]);
  return (int)k_vp8p_cat_base[cat] + v;
}

static int vp8d_decode_coeffs(struct vp8d_br *br, uint8_t probs[8][3][11],
                              int start_idx, int ctx, int dq_dc, int dq_ac,
                              int16_t out[16]) {
  int n = start_idx, has_nz = 0;
  for (int k = 0; k < 16; ++k) out[k] = 0;
  while (n < 16) {
    const uint8_t *p = probs[k_vp8_bands[n]][ctx];
    int v = 0;
    if (!br_read(br, p[0])) break;
    while (n < 16 && !br_read(br, p[1])) {
      ctx = 0;
      n++;
      if (n >= 16) return has_nz;
      p = probs[k_vp8_bands[n]][0];
    }
    if (!br_read(br, p[2])) v = 1;
    else if (!br_read(br, p[3])) v = br_read(br, p[4]) ? (3 + br_read(br, p[5])) : 2;
    else if (!br_read(br, p[6])) v = br_read_extra(br, br_read(br, p[7]) ? 1 : 0);
    else if (!br_read(br, p[8])) v = br_read_extra(br, br_read(br, p[9]) ? 3 : 2);
    else v = br_read_extra(br, br_read(br, p[10]) ? 5 : 4);
    if (br_read(br, 128u)) v = -v;
    out[k_vp8p_zigzag[n]] = (int16_t)(v * (n == 0 ? dq_dc : dq_ac));
    ctx = (v == 1 || v == -1) ? 1 : 2;
    has_nz = 1;
    n++;
  }
  return has_nz;
}

static void vp8d_iwht4x4(const int16_t in[16], int16_t out[16]) {
  int tmp[16];
  for (int i = 0; i < 4; ++i) {
    int a1 = in[i * 4 + 0] + in[i * 4 + 3];
    int b1 = in[i * 4 + 1] + in[i * 4 + 2];
    int c1 = in[i * 4 + 1] - in[i * 4 + 2];
    int d1 = in[i * 4 + 0] - in[i * 4 + 3];
    tmp[i * 4 + 0] = a1 + b1; tmp[i * 4 + 1] = c1 + d1;
    tmp[i * 4 + 2] = a1 - b1; tmp[i * 4 + 3] = d1 - c1;
  }
  for (int i = 0; i < 4; ++i) {
    int a1 = tmp[0 + i] + tmp[12 + i];
    int b1 = tmp[4 + i] + tmp[8 + i];
    int c1 = tmp[4 + i] - tmp[8 + i];
    int d1 = tmp[0 + i] - tmp[12 + i];
    out[0 + i] = (int16_t)((a1 + b1 + 3) >> 3);
    out[4 + i] = (int16_t)((c1 + d1 + 3) >> 3);
    out[8 + i] = (int16_t)((a1 - b1 + 3) >> 3);
    out[12 + i] = (int16_t)((d1 - c1 + 3) >> 3);
  }
}

static void vp8d_idct4x4_add(uint8_t *dst, uint32_t stride, const int16_t in[16]) {
  int tmp[16];
  for (int i = 0; i < 4; ++i) {
    int ip0 = in[i], ip1 = in[i + 4], ip2 = in[i + 8], ip3 = in[i + 12];
    int a1 = ip0 + ip2, b1 = ip0 - ip2;
    int c1 = ((ip1 * 35468) >> 16) - (ip3 + ((ip3 * 20091) >> 16));
    int d1 = (ip1 + ((ip1 * 20091) >> 16)) + ((ip3 * 35468) >> 16);
    tmp[i] = a1 + d1; tmp[i + 12] = a1 - d1;
    tmp[i + 4] = b1 + c1; tmp[i + 8] = b1 - c1;
  }
  for (int i = 0; i < 4; ++i) {
    int ip0 = tmp[i * 4], ip1 = tmp[i * 4 + 1], ip2 = tmp[i * 4 + 2], ip3 = tmp[i * 4 + 3];
    int a1 = ip0 + ip2, b1 = ip0 - ip2;
    int c1 = ((ip1 * 35468) >> 16) - (ip3 + ((ip3 * 20091) >> 16));
    int d1 = (ip1 + ((ip1 * 20091) >> 16)) + ((ip3 * 35468) >> 16);
    uint8_t *row = dst + (uint32_t)i * stride;
    row[0] = vp8d_clip8((int)row[0] + ((a1 + d1 + 4) >> 3));
    row[3] = vp8d_clip8((int)row[3] + ((a1 - d1 + 4) >> 3));
    row[1] = vp8d_clip8((int)row[1] + ((b1 + c1 + 4) >> 3));
    row[2] = vp8d_clip8((int)row[2] + ((b1 - c1 + 4) >> 3));
  }
}

/* ---- Motion vector decoding & neighbor census (RFC 6386 §16.2 / §17.1) ---- */

static int16_t vp8d_read_mv_comp(struct vp8d_br *br, const uint8_t mvp[19]) {
  int mag = 0;
  if (br_read(br, mvp[0])) {
    int x = 0;
    for (int i = 0; i < 3; ++i) x |= br_read(br, mvp[9 + i]) << i;
    for (int i = 9; i > 3; --i) x |= br_read(br, mvp[9 + i]) << i;
    if (!(x & 0xFFF0) || br_read(br, mvp[9 + 3])) x |= 8;
    mag = x;
  } else {
    /* Short tree: 0..7 */
    int idx = 0;
    do { idx = k_vp8p_small_mv_tree[idx + br_read(br, mvp[2 + (idx >> 1)])]; } while (idx > 0);
    mag = -idx;
  }
  if (mag && br_read(br, mvp[1])) mag = -mag;
  return (int16_t)(mag * 2);
}

static struct vp8_mv vp8d_clamp_mv(struct vp8_mv mv, uint32_t mbx, uint32_t mby,
                                   uint32_t mb_w, uint32_t mb_h) {
  int min_c = -((int)mbx * 128) - 152;
  int max_c = ((int)(mb_w - 1u - mbx) * 128) + 152;
  int min_r = -((int)mby * 128) - 152;
  int max_r = ((int)(mb_h - 1u - mby) * 128) + 152;
  if (mv.col < min_c) mv.col = (int16_t)min_c;
  else if (mv.col > max_c) mv.col = (int16_t)max_c;
  if (mv.row < min_r) mv.row = (int16_t)min_r;
  else if (mv.row > max_r) mv.row = (int16_t)max_r;
  return mv;
}

static inline int vp8d_mv_eq(struct vp8_mv a, struct vp8_mv b) {
  return a.row == b.row && a.col == b.col;
}

static inline int vp8d_mv_nz(struct vp8_mv a) {
  return a.row != 0 || a.col != 0;
}

static struct vp8_mv vp8d_mv_bias(struct vp8_mv mv, int src_ref, int dst_ref,
                                  const int sign_bias[4]) {
  if (sign_bias[src_ref] != sign_bias[dst_ref]) {
    mv.row = (int16_t)(-mv.row);
    mv.col = (int16_t)(-mv.col);
  }
  return mv;
}

static void vp8d_find_near_mvs(const struct vp8_video_dec *dec,
                               uint32_t mbx, uint32_t mby, int cur_ref,
                               const int sign_bias[4],
                               struct vp8_mv near_mvs[4], int cnt[4],
                               struct vp8_mv *best_mv) {
  struct vp8_mb_info zero_mb;
  const struct vp8_mb_info *above, *left, *aboveleft;
  int ci = 0;
  vp8d_zero(&zero_mb, sizeof(zero_mb));
  above = (mby > 0u) ? &dec->mb_info[(size_t)(mby - 1u) * dec->mb_w + mbx] : &zero_mb;
  left = (mbx > 0u) ? &dec->mb_info[(size_t)mby * dec->mb_w + (mbx - 1u)] : &zero_mb;
  aboveleft = (mby > 0u && mbx > 0u)
                  ? &dec->mb_info[(size_t)(mby - 1u) * dec->mb_w + (mbx - 1u)]
                  : &zero_mb;
  for (int i = 0; i < 4; ++i) { near_mvs[i].row = near_mvs[i].col = 0; cnt[i] = 0; }

  if (above->ref_frame != VP8_REF_INTRA) {
    if (vp8d_mv_nz(above->mv)) {
      ci++;
      near_mvs[ci] = vp8d_mv_bias(above->mv, above->ref_frame, cur_ref, sign_bias);
    }
    cnt[ci] += 2;
  }
  if (left->ref_frame != VP8_REF_INTRA) {
    if (vp8d_mv_nz(left->mv)) {
      struct vp8_mv t = vp8d_mv_bias(left->mv, left->ref_frame, cur_ref, sign_bias);
      if (!vp8d_mv_eq(t, near_mvs[ci])) { ci++; near_mvs[ci] = t; }
      cnt[ci] += 2;
    } else {
      cnt[0] += 2;
    }
  }
  if (aboveleft->ref_frame != VP8_REF_INTRA) {
    if (vp8d_mv_nz(aboveleft->mv)) {
      struct vp8_mv t = vp8d_mv_bias(aboveleft->mv, aboveleft->ref_frame, cur_ref, sign_bias);
      if (!vp8d_mv_eq(t, near_mvs[ci])) { ci++; near_mvs[ci] = t; }
      cnt[ci] += 1;
    } else {
      cnt[0] += 1;
    }
  }
  if (cnt[3] != 0 && vp8d_mv_eq(near_mvs[ci], near_mvs[1])) cnt[1] += 1;
  cnt[3] = ((above->y_mode == VP8_SPLITMV) + (left->y_mode == VP8_SPLITMV)) * 2 +
           (aboveleft->y_mode == VP8_SPLITMV);
  if (cnt[2] > cnt[1]) {
    int tc = cnt[1]; cnt[1] = cnt[2]; cnt[2] = tc;
    struct vp8_mv tm = near_mvs[1]; near_mvs[1] = near_mvs[2]; near_mvs[2] = tm;
  }
  *best_mv = (cnt[1] >= cnt[0]) ? near_mvs[1] : near_mvs[0];
  *best_mv = vp8d_clamp_mv(*best_mv, mbx, mby, dec->mb_w, dec->mb_h);
  near_mvs[1] = vp8d_clamp_mv(near_mvs[1], mbx, mby, dec->mb_w, dec->mb_h);
  near_mvs[2] = vp8d_clamp_mv(near_mvs[2], mbx, mby, dec->mb_w, dec->mb_h);
}

static int vp8d_mv_cont(struct vp8_mv l, struct vp8_mv a) {
  int lez = !vp8d_mv_nz(l), aez = !vp8d_mv_nz(a);
  if (lez && aez) return 4;
  if (vp8d_mv_eq(l, a)) return 3;
  if (aez) return 2;
  if (lez) return 1;
  return 0;
}

static struct vp8_mv vp8d_left_sub_mv(const struct vp8_video_dec *dec,
                                      const struct vp8_mb_info *cur,
                                      uint32_t mbx, uint32_t mby, int bi) {
  int bx = bi & 3, by = bi >> 2;
  struct vp8_mv z = {0, 0};
  if (bx > 0) return cur->bmi_mv[by * 4 + (bx - 1)];
  if (mbx == 0u) return z;
  return dec->mb_info[(size_t)mby * dec->mb_w + (mbx - 1u)].bmi_mv[by * 4 + 3];
}

static struct vp8_mv vp8d_above_sub_mv(const struct vp8_video_dec *dec,
                                       const struct vp8_mb_info *cur,
                                       uint32_t mbx, uint32_t mby, int bi) {
  int bx = bi & 3, by = bi >> 2;
  struct vp8_mv z = {0, 0};
  if (by > 0) return cur->bmi_mv[(by - 1) * 4 + bx];
  if (mby == 0u) return z;
  return dec->mb_info[(size_t)(mby - 1u) * dec->mb_w + mbx].bmi_mv[12 + bx];
}

/* ---- Buffer management ---- */

static void vp8d_free_buffers(struct vp8_video_dec *dec) {
  for (int i = 0; i < 4; ++i) {
    vp8d_free(&dec->alloc, dec->frames[i].y);
    vp8d_free(&dec->alloc, dec->frames[i].u);
    vp8d_free(&dec->alloc, dec->frames[i].v);
    vp8d_zero(&dec->frames[i], sizeof(dec->frames[i]));
    dec->have_ref[i] = 0;
  }
  vp8d_free(&dec->alloc, dec->mb_info);
  vp8d_free(&dec->alloc, dec->top_nz);
  dec->mb_info = 0;
  dec->top_nz = 0;
  dec->initialized = 0;
}

static int vp8d_ensure_buffers(struct vp8_video_dec *dec, uint32_t w, uint32_t h) {
  uint32_t mb_w = (w + 15u) >> 4, mb_h = (h + 15u) >> 4;
  if (dec->initialized && dec->width == w && dec->height == h) return CAPY_VIDEO_OK;
  vp8d_free_buffers(dec);
  size_t ys = (size_t)mb_w * 16u, yh = (size_t)mb_h * 16u;
  size_t uvs = (size_t)mb_w * 8u, uvh = (size_t)mb_h * 8u;
  for (int i = 0; i < 4; ++i) {
    dec->frames[i].y = (uint8_t *)vp8d_alloc(&dec->alloc, ys * yh);
    dec->frames[i].u = (uint8_t *)vp8d_alloc(&dec->alloc, uvs * uvh);
    dec->frames[i].v = (uint8_t *)vp8d_alloc(&dec->alloc, uvs * uvh);
    dec->frames[i].y_stride = (uint32_t)ys;
    dec->frames[i].uv_stride = (uint32_t)uvs;
    dec->frames[i].mb_w = mb_w;
    dec->frames[i].mb_h = mb_h;
    if (!dec->frames[i].y || !dec->frames[i].u || !dec->frames[i].v) {
      vp8d_free_buffers(dec);
      return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    vp8d_zero(dec->frames[i].y, ys * yh);
    vp8d_zero(dec->frames[i].u, uvs * uvh);
    vp8d_zero(dec->frames[i].v, uvs * uvh);
  }
  dec->mb_info = (struct vp8_mb_info *)vp8d_alloc(&dec->alloc,
                                                  (size_t)mb_w * mb_h * sizeof(*dec->mb_info));
  dec->top_nz = (struct vp8_nz_ctx *)vp8d_alloc(&dec->alloc,
                                                (size_t)mb_w * sizeof(*dec->top_nz));
  if (!dec->mb_info || !dec->top_nz) {
    vp8d_free_buffers(dec);
    return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  }
  vp8d_zero(dec->mb_info, (size_t)mb_w * mb_h * sizeof(*dec->mb_info));
  vp8d_zero(dec->top_nz, (size_t)mb_w * sizeof(*dec->top_nz));
  dec->width = w; dec->height = h;
  dec->mb_w = mb_w; dec->mb_h = mb_h;
  dec->initialized = 1;
  return CAPY_VIDEO_OK;
}

static void vp8d_copy_fb(struct vp8_yuv_buf *dst, const struct vp8_yuv_buf *src) {
  vp8d_copy(dst->y, src->y, (size_t)src->y_stride * (src->mb_h * 16u));
  vp8d_copy(dst->u, src->u, (size_t)src->uv_stride * (src->mb_h * 8u));
  vp8d_copy(dst->v, src->v, (size_t)src->uv_stride * (src->mb_h * 8u));
}

static void vp8d_reset_probs(struct vp8_probs_state *p) {
  vp8d_copy(p->coeff, k_vp8_coeff_probs, sizeof(p->coeff));
  vp8d_copy(p->ymode, k_vp8p_def_ymode_prob, sizeof(p->ymode));
  vp8d_copy(p->uv_mode, k_vp8p_def_uv_mode_prob, sizeof(p->uv_mode));
  vp8d_copy(p->mv, k_vp8p_def_mv_probs, sizeof(p->mv));
}

int vp8_video_dec_create(struct vp8_video_dec **out_dec,
                         const struct capy_image_allocator *alloc) {
  struct vp8_video_dec *dec;
  if (!out_dec || !alloc || !alloc->alloc) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out_dec = 0;
  dec = (struct vp8_video_dec *)vp8d_alloc(alloc, sizeof(*dec));
  if (!dec) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  vp8d_zero(dec, sizeof(*dec));
  dec->alloc = *alloc;
  vp8d_reset_probs(&dec->probs);
  *out_dec = dec;
  return CAPY_VIDEO_OK;
}

void vp8_video_dec_reset(struct vp8_video_dec *dec) {
  if (!dec) return;
  for (int i = 0; i < 4; ++i) dec->have_ref[i] = 0;
  dec->seg_enabled = 0;
  dec->lf_delta_enabled = 0;
  dec->frames_decoded = 0u;
  vp8d_reset_probs(&dec->probs);
}

void vp8_video_dec_destroy(struct vp8_video_dec *dec) {
  struct capy_image_allocator al;
  if (!dec) return;
  al = dec->alloc;
  vp8d_free_buffers(dec);
  vp8d_free(&al, dec);
}

int vp8_frame_is_keyframe(const uint8_t *data, size_t len) {
  if (!data || len < 3u) return 0;
  return (data[0] & 1u) == 0u;
}

int vp8_video_dec_decode(struct vp8_video_dec *dec, const uint8_t *data,
                         size_t len, const struct capy_video_limits *lim,
                         struct capy_video_frame *out_frame, int *out_show) {
  uint32_t tag, first_part, n_part, p, mbx, mby;
  int is_kf, show_frame, seg_upd_map = 0;
  int filter_type, lf_level, sharpness;
  int q_idx, ydcd = 0, y2dcd = 0, y2acd = 0, uvdcd = 0, uvacd = 0;
  int refresh_entropy = 1, refresh_last = 1, refresh_gf = 0, refresh_arf = 0;
  int copy_gf = 0, copy_arf = 0, sign_bias[4] = {0, 0, 0, 0};
  int use_skip = 0;
  uint8_t skip_prob = 0u, prob_intra = 0u, prob_last = 0u, prob_gf = 0u;
  struct vp8d_br b0, dpart[8];
  struct vp8_quant dq[4];
  size_t hdr_size, off;

  if (out_show) *out_show = 0;
  if (!dec || !data || !lim || len < 3u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  tag = vp8d_u24le(data);
  is_kf = (tag & 1u) == 0u;
  show_frame = (tag >> 4) & 1u;
  first_part = (tag >> 5) & 0x7FFFFu;

  if (is_kf) {
    uint32_t w, h;
    if (len < 10u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (data[3] != 0x9Du || data[4] != 0x01u || data[5] != 0x2Au)
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    w = (uint32_t)(vp8d_u16le(data + 6u) & 0x3FFFu);
    h = (uint32_t)(vp8d_u16le(data + 8u) & 0x3FFFu);
    if (w == 0u || h == 0u || w > lim->max_width || h > lim->max_height)
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    if ((size_t)w * h * 4u > lim->max_output_bytes)
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    int rc = vp8d_ensure_buffers(dec, w, h);
    if (rc != CAPY_VIDEO_OK) return rc;
    hdr_size = 10u;
    vp8d_reset_probs(&dec->probs);
    dec->seg_enabled = 0;
    dec->seg_abs_delta = 0;
    for (int i = 0; i < 4; ++i) { dec->seg_q[i] = 0; dec->seg_lf[i] = 0; }
    for (int i = 0; i < 3; ++i) dec->seg_prob[i] = 255u;
    dec->lf_delta_enabled = 0;
    for (int i = 0; i < 4; ++i) { dec->lf_ref_delta[i] = 0; dec->lf_mode_delta[i] = 0; }
  } else {
    if (!dec->initialized || !dec->have_ref[VP8_REF_LAST])
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    hdr_size = 3u;
  }
  if (hdr_size + first_part > len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  dec->show_frame = show_frame;
  dec->last_is_keyframe = is_kf;

  br_init(&b0, data + hdr_size, first_part);
  if (is_kf) { (void)br_read(&b0, 128u); (void)br_read(&b0, 128u); }
  dec->seg_enabled = br_read(&b0, 128u);
  if (dec->seg_enabled) {
    int upd_data;
    seg_upd_map = br_read(&b0, 128u);
    upd_data = br_read(&b0, 128u);
    if (upd_data) {
      dec->seg_abs_delta = br_read(&b0, 128u);
      for (int i = 0; i < 4; ++i)
        dec->seg_q[i] = br_read(&b0, 128u) ? br_slit(&b0, 7) : 0;
      for (int i = 0; i < 4; ++i)
        dec->seg_lf[i] = br_read(&b0, 128u) ? br_slit(&b0, 6) : 0;
    }
    if (seg_upd_map) {
      for (int i = 0; i < 3; ++i)
        dec->seg_prob[i] = br_read(&b0, 128u) ? (uint8_t)br_lit(&b0, 8) : 255u;
    }
  }
  filter_type = br_read(&b0, 128u);
  lf_level = (int)br_lit(&b0, 6);
  sharpness = (int)br_lit(&b0, 3);
  dec->lf_delta_enabled = br_read(&b0, 128u);
  if (dec->lf_delta_enabled && br_read(&b0, 128u)) {
    for (int i = 0; i < 4; ++i)
      if (br_read(&b0, 128u)) dec->lf_ref_delta[i] = br_slit(&b0, 6);
    for (int i = 0; i < 4; ++i)
      if (br_read(&b0, 128u)) dec->lf_mode_delta[i] = br_slit(&b0, 6);
  }
  n_part = 1u << br_lit(&b0, 2);
  q_idx = (int)br_lit(&b0, 7);
  if (br_read(&b0, 128u)) ydcd = br_slit(&b0, 4);
  if (br_read(&b0, 128u)) y2dcd = br_slit(&b0, 4);
  if (br_read(&b0, 128u)) y2acd = br_slit(&b0, 4);
  if (br_read(&b0, 128u)) uvdcd = br_slit(&b0, 4);
  if (br_read(&b0, 128u)) uvacd = br_slit(&b0, 4);

  if (is_kf) {
    refresh_entropy = br_read(&b0, 128u);
    refresh_gf = refresh_arf = refresh_last = 1;
  } else {
    refresh_gf = br_read(&b0, 128u);
    refresh_arf = br_read(&b0, 128u);
    if (!refresh_gf) copy_gf = (int)br_lit(&b0, 2);
    if (!refresh_arf) copy_arf = (int)br_lit(&b0, 2);
    sign_bias[VP8_REF_GOLDEN] = br_read(&b0, 128u);
    sign_bias[VP8_REF_ALTREF] = br_read(&b0, 128u);
    refresh_entropy = br_read(&b0, 128u);
    refresh_last = br_read(&b0, 128u);
  }
  if (!refresh_entropy) dec->saved_probs = dec->probs;

  for (int t = 0; t < 4; ++t)
    for (int b = 0; b < 8; ++b)
      for (int pr = 0; pr < 3; ++pr)
        for (int i = 0; i < 11; ++i)
          if (br_read(&b0, k_vp8_coeff_update_probs[t][b][pr][i]))
            dec->probs.coeff[t][b][pr][i] = (uint8_t)br_lit(&b0, 8);

  use_skip = br_read(&b0, 128u);
  if (use_skip) skip_prob = (uint8_t)br_lit(&b0, 8);
  if (!is_kf) {
    prob_intra = (uint8_t)br_lit(&b0, 8);
    prob_last = (uint8_t)br_lit(&b0, 8);
    prob_gf = (uint8_t)br_lit(&b0, 8);
    if (br_read(&b0, 128u))
      for (int i = 0; i < 4; ++i) dec->probs.ymode[i] = (uint8_t)br_lit(&b0, 8);
    if (br_read(&b0, 128u))
      for (int i = 0; i < 3; ++i) dec->probs.uv_mode[i] = (uint8_t)br_lit(&b0, 8);
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < 19; ++i)
        if (br_read(&b0, k_vp8p_mv_update_probs[c][i])) {
          uint8_t pval = (uint8_t)(br_lit(&b0, 7) << 1);
          dec->probs.mv[c][i] = pval ? pval : 1u;
        }
  }

  for (int i = 0; i < 4; ++i) {
    int base = dec->seg_enabled
                   ? (dec->seg_abs_delta ? dec->seg_q[i] : q_idx + dec->seg_q[i])
                   : q_idx;
    int y2a = ((int)k_vp8p_ac_qlookup[vp8d_clip_q(base + y2acd)] * 155) / 100;
    int uvdc = (int)k_vp8p_dc_qlookup[vp8d_clip_q(base + uvdcd)];
    dq[i].y1_dc = (int)k_vp8p_dc_qlookup[vp8d_clip_q(base + ydcd)];
    dq[i].y1_ac = (int)k_vp8p_ac_qlookup[vp8d_clip_q(base)];
    dq[i].y2_dc = (int)k_vp8p_dc_qlookup[vp8d_clip_q(base + y2dcd)] * 2;
    dq[i].y2_ac = y2a < 8 ? 8 : y2a;
    dq[i].uv_dc = uvdc > 132 ? 132 : uvdc;
    dq[i].uv_ac = (int)k_vp8p_ac_qlookup[vp8d_clip_q(base + uvacd)];
  }

  off = hdr_size + first_part;
  size_t sz_tbl = (size_t)(n_part - 1u) * 3u;
  size_t p_off = off + sz_tbl;
  if (p_off > len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  for (p = 0u; p < n_part - 1u; ++p) {
    size_t plen = vp8d_u24le(data + off + p * 3u);
    if (plen > len - p_off) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    br_init(&dpart[p], data + p_off, plen);
    p_off += plen;
  }
  br_init(&dpart[n_part - 1u], data + p_off, len - p_off);

  vp8d_zero(dec->top_nz, (size_t)dec->mb_w * sizeof(*dec->top_nz));
  struct vp8_yuv_buf *cur = &dec->frames[0];
  int rw = (int)dec->width, rh = (int)dec->height;
  int rwc = (rw + 1) >> 1, rhc = (rh + 1) >> 1;

  for (mby = 0u; mby < dec->mb_h; ++mby) {
    struct vp8d_br *tb = &dpart[mby % n_part];
    struct vp8_nz_ctx left_nz;
    vp8d_zero(&left_nz, sizeof(left_nz));
    for (mbx = 0u; mbx < dec->mb_w; ++mbx) {
      struct vp8_nz_ctx *tn = &dec->top_nz[mbx];
      struct vp8_mb_info *mi = &dec->mb_info[(size_t)mby * dec->mb_w + mbx];
      uint8_t prev_seg = mi->seg_id;
      int seg_id = dec->seg_enabled ? prev_seg : 0;
      int skip = 0, ref_frame = VP8_REF_INTRA, y_mode = VP8_DC_PRED, uv_mode = VP8_DC_PRED;
      vp8d_zero(mi, sizeof(*mi));

      if (dec->seg_enabled && seg_upd_map)
        seg_id = !br_read(&b0, dec->seg_prob[0]) ? br_read(&b0, dec->seg_prob[1])
                                                : (br_read(&b0, dec->seg_prob[2]) + 2);
      mi->seg_id = (uint8_t)(seg_id & 3);
      if (use_skip) skip = br_read(&b0, skip_prob);
      mi->skip_coeff = (uint8_t)skip;

      if (is_kf) {
        int is_i4x4 = !br_read(&b0, k_vp8p_kf_ymode_prob[0]);
        if (!is_i4x4) {
          y_mode = br_read(&b0, k_vp8p_kf_ymode_prob[1])
                       ? (br_read(&b0, k_vp8p_kf_ymode_prob[3]) ? VP8_TM_PRED : VP8_H_PRED)
                       : (br_read(&b0, k_vp8p_kf_ymode_prob[2]) ? VP8_V_PRED : VP8_DC_PRED);
          {
            uint8_t bm = (y_mode == VP8_TM_PRED) ? 1u
                       : (y_mode == VP8_V_PRED) ? 2u
                       : (y_mode == VP8_H_PRED) ? 3u : 0u;
            for (int i = 0; i < 4; ++i) tn->bmode[i] = left_nz.bmode[i] = bm;
          }
        } else {
          y_mode = VP8_B_PRED;
          for (int by = 0; by < 4; ++by) {
            int lm = (int)left_nz.bmode[by];
            for (int bx = 0; bx < 4; ++bx) {
              lm = br_tree(&b0, k_vp8p_bmode_tree, k_vp8_kf_bmode_prob[tn->bmode[bx]][lm]);
              mi->bmode[by * 4 + bx] = (uint8_t)lm;
              tn->bmode[bx] = (uint8_t)lm;
            }
            left_nz.bmode[by] = (uint8_t)lm;
          }
        }
        uv_mode = !br_read(&b0, k_vp8p_kf_uv_mode_prob[0]) ? 0
                  : !br_read(&b0, k_vp8p_kf_uv_mode_prob[1]) ? 1
                  : br_read(&b0, k_vp8p_kf_uv_mode_prob[2]) ? 3 : 2;
      } else {
        int is_inter = br_read(&b0, prob_intra);
        if (!is_inter) {
          int m = !br_read(&b0, dec->probs.ymode[0])
                      ? VP8_DC_PRED
                      : (!br_read(&b0, dec->probs.ymode[1])
                             ? (br_read(&b0, dec->probs.ymode[2]) ? VP8_H_PRED : VP8_V_PRED)
                             : (br_read(&b0, dec->probs.ymode[3]) ? VP8_B_PRED : VP8_TM_PRED));
          y_mode = m;
          if (y_mode == VP8_B_PRED) {
            for (int bi = 0; bi < 16; ++bi)
              mi->bmode[bi] = (uint8_t)br_tree(&b0, k_vp8p_bmode_tree, k_vp8p_inter_bmode_prob);
          }
          uv_mode = !br_read(&b0, dec->probs.uv_mode[0]) ? 0
                    : !br_read(&b0, dec->probs.uv_mode[1]) ? 1
                    : br_read(&b0, dec->probs.uv_mode[2]) ? 3 : 2;
          for (int i = 0; i < 4; ++i) tn->bmode[i] = left_nz.bmode[i] = 0u;
        } else {
          struct vp8_mv near_mvs[4], best_mv;
          int cnt[4];
          uint8_t mv_ref_p[4];
          ref_frame = !br_read(&b0, prob_last) ? VP8_REF_LAST
                      : (!br_read(&b0, prob_gf) ? VP8_REF_GOLDEN : VP8_REF_ALTREF);
          if (!dec->have_ref[ref_frame]) ref_frame = VP8_REF_LAST;
          vp8d_find_near_mvs(dec, mbx, mby, ref_frame, sign_bias, near_mvs, cnt, &best_mv);
          for (int i = 0; i < 4; ++i) mv_ref_p[i] = k_vp8p_mode_contexts[cnt[i] > 5 ? 5 : cnt[i]][i];
          y_mode = br_tree(&b0, k_vp8p_mv_ref_tree, mv_ref_p);
          if (y_mode == VP8_ZEROMV) {
            mi->mv.row = mi->mv.col = 0;
          } else if (y_mode == VP8_NEARESTMV) {
            mi->mv = near_mvs[1];
          } else if (y_mode == VP8_NEARMV) {
            mi->mv = near_mvs[2];
          } else if (y_mode == VP8_NEWMV) {
            mi->mv.row = (int16_t)(best_mv.row + vp8d_read_mv_comp(&b0, dec->probs.mv[0]));
            mi->mv.col = (int16_t)(best_mv.col + vp8d_read_mv_comp(&b0, dec->probs.mv[1]));
          } else { /* VP8_SPLITMV */
            int split_mode = br_tree(&b0, k_vp8p_split_mv_tree, k_vp8p_split_mv_probs);
            int n_parts = k_vp8p_mbsplit_count[split_mode];
            const uint8_t *layout = k_vp8p_mbsplits[split_mode];
            struct vp8_mv pmv[16];
            for (int pi = 0; pi < n_parts; ++pi) {
              int bi = k_vp8p_mbsplit_first[split_mode][pi];
              struct vp8_mv lmv = vp8d_left_sub_mv(dec, mi, mbx, mby, bi);
              struct vp8_mv amv = vp8d_above_sub_mv(dec, mi, mbx, mby, bi);
              int sctx = vp8d_mv_cont(lmv, amv);
              int smode = br_tree(&b0, k_vp8p_sub_mv_ref_tree, k_vp8p_sub_mv_ref_prob[sctx]);
              if (smode == VP8_LEFT4X4) pmv[pi] = lmv;
              else if (smode == VP8_ABOVE4X4) pmv[pi] = amv;
              else if (smode == VP8_ZERO4X4) { pmv[pi].row = pmv[pi].col = 0; }
              else {
                pmv[pi].row = (int16_t)(best_mv.row + vp8d_read_mv_comp(&b0, dec->probs.mv[0]));
                pmv[pi].col = (int16_t)(best_mv.col + vp8d_read_mv_comp(&b0, dec->probs.mv[1]));
              }
              for (int k = 0; k < 16; ++k)
                if (layout[k] == pi) mi->bmi_mv[k] = pmv[pi];
            }
            mi->mv = mi->bmi_mv[15];
          }
          if (y_mode != VP8_SPLITMV)
            for (int k = 0; k < 16; ++k) mi->bmi_mv[k] = mi->mv;
        }
      }
      mi->ref_frame = (uint8_t)ref_frame;
      mi->y_mode = (uint8_t)y_mode;
      mi->uv_mode = (uint8_t)uv_mode;

      uint32_t ys = cur->y_stride, uvs = cur->uv_stride;
      uint8_t *yp = cur->y + (size_t)(mby * 16u) * ys + mbx * 16u;
      uint8_t *up = cur->u + (size_t)(mby * 8u) * uvs + mbx * 8u;
      uint8_t *vp = cur->v + (size_t)(mby * 8u) * uvs + mbx * 8u;
      const struct vp8_quant *q = &dq[mi->seg_id & 3];
      int16_t y2_dc[16];
      vp8d_zero(y2_dc, sizeof(y2_dc));

      /* Prediction */
      if (ref_frame == VP8_REF_INTRA) {
        if (y_mode != VP8_B_PRED) {
          vp8_p_pred_intra_nxn(yp, ys, 16, y_mode, mbx, mby);
        }
        vp8_p_pred_intra_nxn(up, uvs, 8, uv_mode, mbx, mby);
        vp8_p_pred_intra_nxn(vp, uvs, 8, uv_mode, mbx, mby);
      } else {
        const struct vp8_yuv_buf *rf = &dec->frames[ref_frame];
        if (y_mode != VP8_SPLITMV) {
          vp8_p_mc_luma(rf->y, rf->y_stride, rw, rh, (int)(mbx * 16u), (int)(mby * 16u),
                        16, 16, mi->mv, yp, ys);
          int cr = mi->mv.row >= 0 ? (mi->mv.row >> 1) : -((-mi->mv.row) >> 1);
          int cc = mi->mv.col >= 0 ? (mi->mv.col >> 1) : -((-mi->mv.col) >> 1);
          vp8_p_mc_chroma(rf->u, rf->uv_stride, rwc, rhc, (int)(mbx * 8u), (int)(mby * 8u),
                          8, 8, cr, cc, up, uvs);
          vp8_p_mc_chroma(rf->v, rf->uv_stride, rwc, rhc, (int)(mbx * 8u), (int)(mby * 8u),
                          8, 8, cr, cc, vp, uvs);
        } else {
          for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
              vp8_p_mc_luma(rf->y, rf->y_stride, rw, rh,
                            (int)(mbx * 16u + (uint32_t)(bx * 4)),
                            (int)(mby * 16u + (uint32_t)(by * 4)),
                            4, 4, mi->bmi_mv[by * 4 + bx],
                            yp + (uint32_t)(by * 4) * ys + (uint32_t)(bx * 4), ys);
            }
          }
          for (int by = 0; by < 2; ++by) {
            for (int bx = 0; bx < 2; ++bx) {
              int b00 = (by * 2) * 4 + bx * 2;
              int sr = (int)mi->bmi_mv[b00].row + mi->bmi_mv[b00 + 1].row +
                       mi->bmi_mv[b00 + 4].row + mi->bmi_mv[b00 + 5].row;
              int sc = (int)mi->bmi_mv[b00].col + mi->bmi_mv[b00 + 1].col +
                       mi->bmi_mv[b00 + 4].col + mi->bmi_mv[b00 + 5].col;
              int cr = sr >= 0 ? ((sr + 4) >> 3) : -((-sr + 4) >> 3);
              int cc = sc >= 0 ? ((sc + 4) >> 3) : -((-sc + 4) >> 3);
              vp8_p_mc_chroma(rf->u, rf->uv_stride, rwc, rhc,
                              (int)(mbx * 8u + (uint32_t)(bx * 4)),
                              (int)(mby * 8u + (uint32_t)(by * 4)),
                              4, 4, cr, cc,
                              up + (uint32_t)(by * 4) * uvs + (uint32_t)(bx * 4), uvs);
              vp8_p_mc_chroma(rf->v, rf->uv_stride, rwc, rhc,
                              (int)(mbx * 8u + (uint32_t)(bx * 4)),
                              (int)(mby * 8u + (uint32_t)(by * 4)),
                              4, 4, cr, cc,
                              vp + (uint32_t)(by * 4) * uvs + (uint32_t)(bx * 4), uvs);
            }
          }
        }
      }

      /* Residual decode */
      int has_y2 = (y_mode != VP8_B_PRED && y_mode != VP8_SPLITMV);
      if (has_y2) {
        if (!skip) {
          int16_t raw[16];
          int nz = vp8d_decode_coeffs(tb, dec->probs.coeff[1], 0,
                                      (int)tn->y2 + (int)left_nz.y2,
                                      q->y2_dc, q->y2_ac, raw);
          tn->y2 = left_nz.y2 = (uint8_t)nz;
          if (nz) vp8d_iwht4x4(raw, y2_dc);
          for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
              int16_t ac[16];
              int bnz = vp8d_decode_coeffs(tb, dec->probs.coeff[0], 1,
                                           (int)tn->y[bx] + (int)left_nz.y[by],
                                           q->y1_dc, q->y1_ac, ac);
              tn->y[bx] = left_nz.y[by] = (uint8_t)bnz;
              ac[0] = y2_dc[by * 4 + bx];
              if (bnz || ac[0] != 0)
                vp8d_idct4x4_add(yp + (uint32_t)(by * 4) * ys + (uint32_t)(bx * 4), ys, ac);
            }
          }
        } else {
          tn->y2 = left_nz.y2 = 0u;
          for (int i = 0; i < 4; ++i) tn->y[i] = left_nz.y[i] = 0u;
        }
      } else {
        for (int by = 0; by < 4; ++by) {
          for (int bx = 0; bx < 4; ++bx) {
            uint8_t *dst = yp + (uint32_t)(by * 4) * ys + (uint32_t)(bx * 4);
            if (ref_frame == VP8_REF_INTRA) {
              int ht = (by > 0 || mby > 0u), hl = (bx > 0 || mbx > 0u);
              uint8_t tr[4];
              if (bx < 3) {
                for (int ti = 0; ti < 4; ++ti)
                  tr[ti] = ht ? dst[-(int)ys + 4 + ti] : 127u;
              } else if (mby > 0u && mbx + 1u < dec->mb_w) {
                const uint8_t *trp = cur->y + (size_t)(mby * 16u - 1u) * ys + (mbx + 1u) * 16u;
                for (int ti = 0; ti < 4; ++ti) tr[ti] = trp[ti];
              } else if (mby > 0u) {
                uint8_t edge = cur->y[(size_t)(mby * 16u - 1u) * ys + mbx * 16u + 15u];
                for (int ti = 0; ti < 4; ++ti) tr[ti] = edge;
              } else {
                for (int ti = 0; ti < 4; ++ti) tr[ti] = 127u;
              }
              vp8_p_pred_intra_4x4(dst, ys, (int)mi->bmode[by * 4 + bx], ht, hl, tr);
            }
            if (!skip) {
              int16_t c[16];
              int bnz = vp8d_decode_coeffs(tb, dec->probs.coeff[3], 0,
                                           (int)tn->y[bx] + (int)left_nz.y[by],
                                           q->y1_dc, q->y1_ac, c);
              tn->y[bx] = left_nz.y[by] = (uint8_t)bnz;
              if (bnz) vp8d_idct4x4_add(dst, ys, c);
            } else {
              tn->y[bx] = left_nz.y[by] = 0u;
            }
          }
        }
      }
      /* All 4 U blocks before all 4 V blocks (RFC 6386 §13.3). */
      for (int by = 0; by < 2; ++by) {
        for (int bx = 0; bx < 2; ++bx) {
          if (!skip) {
            int16_t cu[16];
            int nzu = vp8d_decode_coeffs(tb, dec->probs.coeff[2], 0,
                                         (int)tn->u[bx] + (int)left_nz.u[by],
                                         q->uv_dc, q->uv_ac, cu);
            tn->u[bx] = left_nz.u[by] = (uint8_t)nzu;
            if (nzu) vp8d_idct4x4_add(up + (uint32_t)(by * 4) * uvs + (uint32_t)(bx * 4), uvs, cu);
          } else {
            tn->u[bx] = left_nz.u[by] = 0u;
          }
        }
      }
      for (int by = 0; by < 2; ++by) {
        for (int bx = 0; bx < 2; ++bx) {
          if (!skip) {
            int16_t cv[16];
            int nzv = vp8d_decode_coeffs(tb, dec->probs.coeff[2], 0,
                                         (int)tn->v[bx] + (int)left_nz.v[by],
                                         q->uv_dc, q->uv_ac, cv);
            tn->v[bx] = left_nz.v[by] = (uint8_t)nzv;
            if (nzv) vp8d_idct4x4_add(vp + (uint32_t)(by * 4) * uvs + (uint32_t)(bx * 4), uvs, cv);
          } else {
            tn->v[bx] = left_nz.v[by] = 0u;
          }
        }
      }
    }
  }

  /* Loop filter MUST run before saving reference buffers (RFC 6386 §15). */
  vp8_p_loop_filter(cur, dec->mb_info, filter_type, lf_level, sharpness,
                    dec->seg_enabled, dec->seg_abs_delta, dec->seg_lf,
                    dec->lf_delta_enabled, dec->lf_ref_delta, dec->lf_mode_delta);

  /* Reference buffer updates (RFC 6386 §9.7): ARF copy/refresh, GF copy/refresh, LAST. */
  if (refresh_arf) {
    vp8d_copy_fb(&dec->frames[VP8_REF_ALTREF], cur);
    dec->have_ref[VP8_REF_ALTREF] = 1;
  } else if (copy_arf == 1 && dec->have_ref[VP8_REF_LAST]) {
    vp8d_copy_fb(&dec->frames[VP8_REF_ALTREF], &dec->frames[VP8_REF_LAST]);
    dec->have_ref[VP8_REF_ALTREF] = 1;
  } else if (copy_arf == 2 && dec->have_ref[VP8_REF_GOLDEN]) {
    vp8d_copy_fb(&dec->frames[VP8_REF_ALTREF], &dec->frames[VP8_REF_GOLDEN]);
    dec->have_ref[VP8_REF_ALTREF] = 1;
  }
  if (refresh_gf) {
    vp8d_copy_fb(&dec->frames[VP8_REF_GOLDEN], cur);
    dec->have_ref[VP8_REF_GOLDEN] = 1;
  } else if (copy_gf == 1 && dec->have_ref[VP8_REF_LAST]) {
    vp8d_copy_fb(&dec->frames[VP8_REF_GOLDEN], &dec->frames[VP8_REF_LAST]);
    dec->have_ref[VP8_REF_GOLDEN] = 1;
  } else if (copy_gf == 2 && dec->have_ref[VP8_REF_ALTREF]) {
    vp8d_copy_fb(&dec->frames[VP8_REF_GOLDEN], &dec->frames[VP8_REF_ALTREF]);
    dec->have_ref[VP8_REF_GOLDEN] = 1;
  }
  if (refresh_last) {
    vp8d_copy_fb(&dec->frames[VP8_REF_LAST], cur);
    dec->have_ref[VP8_REF_LAST] = 1;
  }
  if (!refresh_entropy) dec->probs = dec->saved_probs;
  dec->frames_decoded++;

  if (out_show) *out_show = show_frame;
  if (out_frame && show_frame) {
    size_t out_bytes = (size_t)dec->width * (size_t)dec->height * sizeof(uint32_t);
    uint32_t *px = (uint32_t *)vp8d_alloc(&dec->alloc, out_bytes);
    if (!px) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    for (uint32_t y = 0u; y < dec->height; ++y) {
      for (uint32_t x = 0u; x < dec->width; ++x) {
        int yy = (int)cur->y[(size_t)y * cur->y_stride + x] - 16;
        int uu = (int)cur->u[(size_t)(y >> 1) * cur->uv_stride + (x >> 1)] - 128;
        int vv = (int)cur->v[(size_t)(y >> 1) * cur->uv_stride + (x >> 1)] - 128;
        int r = (298 * yy + 409 * vv + 128) >> 8;
        int g = (298 * yy - 100 * uu - 208 * vv + 128) >> 8;
        int b = (298 * yy + 516 * uu + 128) >> 8;
        px[(size_t)y * dec->width + x] =
            0xFF000000u | ((uint32_t)vp8d_clip8(r) << 16) |
            ((uint32_t)vp8d_clip8(g) << 8) | (uint32_t)vp8d_clip8(b);
      }
    }
    out_frame->width = dec->width;
    out_frame->height = dec->height;
    out_frame->pixels = px;
    out_frame->allocator = dec->alloc;
  }
  return CAPY_VIDEO_OK;
}

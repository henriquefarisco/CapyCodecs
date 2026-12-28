/*
 * CapyCodecs freestanding WebP VP8 lossy keyframe decoder (RFC 6386).
 */
#include "internal/webp_internal.h"
#include "internal/webp_vp8_tables.h"

/* ---- Full VP8 Lossy Keyframe Decoder (RFC 6386) ------------------------- */

struct vp8_bool {
  const uint8_t *buf;
  size_t pos;
  size_t end;
  uint32_t range;
  uint32_t value;
  int bit_count;
};

static void vb_init(struct vp8_bool *d, const uint8_t *buf, size_t len) {
  d->buf = buf;
  d->pos = 0u;
  d->end = len;
  d->range = 255u;
  d->value = 0u;
  d->bit_count = 0;
  if (d->pos < d->end) d->value = (uint32_t)d->buf[d->pos++] << 8;
  if (d->pos < d->end) d->value |= (uint32_t)d->buf[d->pos++];
}

static int vb_read(struct vp8_bool *d, uint32_t prob) {
  uint32_t split = 1u + (((d->range - 1u) * prob) >> 8);
  uint32_t split_v = split << 8;
  int bit;
  if (d->value >= split_v) {
    d->range -= split;
    d->value -= split_v;
    bit = 1;
  } else {
    d->range = split;
    bit = 0;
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

static uint32_t vb_lit(struct vp8_bool *d, int n) {
  uint32_t v = 0u;
  while (n-- > 0) v = (v << 1) | (uint32_t)vb_read(d, 128u);
  return v;
}

static int vb_slit(struct vp8_bool *d, int n) {
  int v = (int)vb_lit(d, n);
  return vb_read(d, 128u) ? -v : v;
}

static const uint16_t k_vp8_dc_qlookup[128] = {
    4,5,6,7,8,9,10,10,11,12,13,14,15,16,17,17,18,19,20,20,21,21,22,22,23,23,24,
    25,25,26,27,28,29,30,31,32,33,34,35,36,37,37,38,39,40,41,42,43,44,45,46,46,
    47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,
    72,73,74,75,76,76,77,78,79,80,81,82,83,84,85,86,87,88,89,91,93,95,96,98,100,
    101,102,104,106,108,110,112,114,116,118,122,124,126,128,130,132,134,136,138,
    140,143,145,148,151,154,157};

static const uint16_t k_vp8_ac_qlookup[128] = {
    4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,
    31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,
    56,57,58,60,62,64,66,68,70,72,74,76,78,80,82,84,86,88,90,92,94,96,98,100,
    102,104,106,108,110,112,114,116,119,122,125,128,131,134,137,140,143,146,149,
    152,155,158,161,164,167,170,173,177,181,185,189,193,197,201,205,209,213,217,
    221,225,229,234,239,245,249,254,259,264,269,274,279,284};

static const uint8_t k_vp8_zigzag[16] = {
    0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};

static const uint8_t k_vp8_cat1[2] = {159, 0};
static const uint8_t k_vp8_cat2[3] = {165, 145, 0};
static const uint8_t k_vp8_cat3[4] = {173, 148, 140, 0};
static const uint8_t k_vp8_cat4[5] = {176, 155, 140, 135, 0};
static const uint8_t k_vp8_cat5[6] = {180, 157, 141, 134, 130, 0};
static const uint8_t k_vp8_cat6[12] = {
    254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0};
static const uint8_t *const k_vp8_cats[6] = {
    k_vp8_cat1, k_vp8_cat2, k_vp8_cat3, k_vp8_cat4, k_vp8_cat5, k_vp8_cat6};
static const uint8_t k_vp8_cat_base[6] = {5, 7, 11, 19, 35, 67};

static const int8_t k_vp8_bmode_tree[18] = {
    0, 1, -1, 2, -2, 3, 4, 6, -3, 5, -4, -5, -6, 7, -7, 8, -8, -9};

static int vp8_clip_q(int q) { return q < 0 ? 0 : (q > 127 ? 127 : q); }

static uint8_t vp8_avg2(int a, int b) {
  return (uint8_t)((a + b + 1) >> 1);
}

static uint8_t vp8_avg3(int a, int b, int c) {
  return (uint8_t)((a + 2 * b + c + 2) >> 2);
}

static int vp8_read_extra(struct vp8_bool *br, int cat) {
  const uint8_t *p = k_vp8_cats[cat];
  int v = 0, i;
  for (i = 0; p[i] != 0u; ++i) v = (v << 1) | vb_read(br, p[i]);
  return (int)k_vp8_cat_base[cat] + v;
}

static int vp8_decode_coeffs(struct vp8_bool *br,
                             uint8_t probs[8][3][11], int start_idx,
                             int ctx, int dq_dc, int dq_ac, int16_t out[16]) {
  int n = start_idx, has_nz = 0, k;
  for (k = 0; k < 16; ++k) out[k] = 0;
  while (n < 16) {
    const uint8_t *p = probs[k_vp8_bands[n]][ctx];
    int v = 0;
    if (!vb_read(br, p[0])) break; /* EOB */
    while (n < 16 && !vb_read(br, p[1])) {
      ctx = 0;
      n++;
      if (n >= 16) return has_nz;
      p = probs[k_vp8_bands[n]][0];
    }
    if (!vb_read(br, p[2])) {
      v = 1;
    } else if (!vb_read(br, p[3])) {
      if (!vb_read(br, p[4])) {
        v = 2;
      } else {
        v = 3 + vb_read(br, p[5]);
      }
    } else if (!vb_read(br, p[6])) {
      if (!vb_read(br, p[7])) {
        v = vp8_read_extra(br, 0);
      } else {
        v = vp8_read_extra(br, 1);
      }
    } else {
      if (!vb_read(br, p[8])) {
        v = vp8_read_extra(br, vb_read(br, p[9]) ? 3 : 2);
      } else {
        v = vp8_read_extra(br, vb_read(br, p[10]) ? 5 : 4);
      }
    }
    if (vb_read(br, 128u)) v = -v;
    out[k_vp8_zigzag[n]] = (int16_t)(v * (n == 0 ? dq_dc : dq_ac));
    ctx = (v == 1 || v == -1) ? 1 : 2;
    has_nz = 1;
    n++;
  }
  return has_nz;
}

static void vp8_iwht4x4(const int16_t in[16], int16_t out[16]) {
  int tmp[16], i;
  for (i = 0; i < 4; ++i) {
    int a1 = in[i * 4 + 0] + in[i * 4 + 3];
    int b1 = in[i * 4 + 1] + in[i * 4 + 2];
    int c1 = in[i * 4 + 1] - in[i * 4 + 2];
    int d1 = in[i * 4 + 0] - in[i * 4 + 3];
    tmp[i * 4 + 0] = a1 + b1;
    tmp[i * 4 + 1] = c1 + d1;
    tmp[i * 4 + 2] = a1 - b1;
    tmp[i * 4 + 3] = d1 - c1;
  }
  for (i = 0; i < 4; ++i) {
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

static void vp8_idct4x4_add(uint8_t *dst, uint32_t stride, const int16_t in[16]) {
  int tmp[16], i;
  for (i = 0; i < 4; ++i) {
    int ip0 = in[i + 0], ip1 = in[i + 4], ip2 = in[i + 8], ip3 = in[i + 12];
    int a1 = ip0 + ip2;
    int b1 = ip0 - ip2;
    int t1 = (ip1 * 35468) >> 16;
    int t2 = ip3 + ((ip3 * 20091) >> 16);
    int c1 = t1 - t2;
    t1 = ip1 + ((ip1 * 20091) >> 16);
    t2 = (ip3 * 35468) >> 16;
    int d1 = t1 + t2;
    tmp[i + 0] = a1 + d1;
    tmp[i + 12] = a1 - d1;
    tmp[i + 4] = b1 + c1;
    tmp[i + 8] = b1 - c1;
  }
  for (i = 0; i < 4; ++i) {
    int ip0 = tmp[i * 4 + 0], ip1 = tmp[i * 4 + 1];
    int ip2 = tmp[i * 4 + 2], ip3 = tmp[i * 4 + 3];
    int a1 = ip0 + ip2;
    int b1 = ip0 - ip2;
    int t1 = (ip1 * 35468) >> 16;
    int t2 = ip3 + ((ip3 * 20091) >> 16);
    int c1 = t1 - t2;
    t1 = ip1 + ((ip1 * 20091) >> 16);
    t2 = (ip3 * 35468) >> 16;
    int d1 = t1 + t2;
    uint8_t *row = dst + (uint32_t)i * stride;
    row[0] = wp_clip8((int)row[0] + ((a1 + d1 + 4) >> 3));
    row[3] = wp_clip8((int)row[3] + ((a1 - d1 + 4) >> 3));
    row[1] = wp_clip8((int)row[1] + ((b1 + c1 + 4) >> 3));
    row[2] = wp_clip8((int)row[2] + ((b1 - c1 + 4) >> 3));
  }
}

static void vp8_pred_nxn(uint8_t *dst, uint32_t stride, int sz, int mode,
                         uint32_t mbx, uint32_t mby) {
  int x, y;
  int has_top = (mby > 0u), has_left = (mbx > 0u);
  if (mode == 0) { /* DC_PRED */
    int dc = 128;
    if (has_top || has_left) {
      int sum = 0, shift = (sz == 16 ? 4 : 3);
      if (has_top) for (x = 0; x < sz; ++x) sum += dst[-(int)stride + x];
      if (has_left) for (y = 0; y < sz; ++y) sum += dst[y * (int)stride - 1];
      if (has_top && has_left) dc = (sum + sz) >> (shift + 1);
      else dc = (sum + (sz >> 1)) >> shift;
    }
    for (y = 0; y < sz; ++y)
      for (x = 0; x < sz; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = (uint8_t)dc;
  } else if (mode == 2) { /* V_PRED */
    for (y = 0; y < sz; ++y)
      for (x = 0; x < sz; ++x)
        dst[(uint32_t)y * stride + (uint32_t)x] = has_top ? dst[-(int)stride + x] : 127u;
  } else if (mode == 3) { /* H_PRED */
    for (y = 0; y < sz; ++y) {
      uint8_t lv = has_left ? dst[y * (int)stride - 1] : 129u;
      for (x = 0; x < sz; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = lv;
    }
  } else { /* TM_PRED (1) */
    int tl = (has_top && has_left) ? (int)dst[-(int)stride - 1]
             : (has_top ? 129 : 127);
    for (y = 0; y < sz; ++y) {
      int lv = has_left ? (int)dst[y * (int)stride - 1] : 129;
      for (x = 0; x < sz; ++x) {
        int tv = has_top ? (int)dst[-(int)stride + x] : 127;
        dst[(uint32_t)y * stride + (uint32_t)x] = wp_clip8(lv + tv - tl);
      }
    }
  }
}

static void vp8_pred_4x4(uint8_t *dst, uint32_t stride, int mode,
                         int has_top, int has_left, int has_tr) {
  uint8_t a[8], l[4], tl;
  int i, x, y;
  for (i = 0; i < 4; ++i) a[i] = has_top ? dst[-(int)stride + i] : 127u;
  for (i = 4; i < 8; ++i)
    a[i] = has_top ? (has_tr ? dst[-(int)stride + i] : a[3]) : 127u;
  for (i = 0; i < 4; ++i) l[i] = has_left ? dst[i * (int)stride - 1] : 129u;
  tl = (has_top && has_left) ? dst[-(int)stride - 1] : (has_top ? 129u : 127u);
  if (mode == 0) { /* B_DC */
    int s = 4 + a[0] + a[1] + a[2] + a[3] + l[0] + l[1] + l[2] + l[3];
    uint8_t dc = (uint8_t)(s >> 3);
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = dc;
  } else if (mode == 1) { /* B_TM */
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x)
        dst[(uint32_t)y * stride + (uint32_t)x] = wp_clip8((int)l[y] + (int)a[x] - (int)tl);
  } else if (mode == 2) { /* B_VE */
    uint8_t p[4];
    p[0] = vp8_avg3(tl, a[0], a[1]);
    p[1] = vp8_avg3(a[0], a[1], a[2]);
    p[2] = vp8_avg3(a[1], a[2], a[3]);
    p[3] = vp8_avg3(a[2], a[3], a[4]);
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = p[x];
  } else if (mode == 3) { /* B_HE */
    uint8_t p[4];
    p[0] = vp8_avg3(tl, l[0], l[1]);
    p[1] = vp8_avg3(l[0], l[1], l[2]);
    p[2] = vp8_avg3(l[1], l[2], l[3]);
    p[3] = vp8_avg3(l[2], l[3], l[3]);
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) dst[(uint32_t)y * stride + (uint32_t)x] = p[y];
  } else if (mode == 6) { /* B_LD */
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int k = x + y;
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (k == 6) ? vp8_avg3(a[6], a[7], a[7]) : vp8_avg3(a[k], a[k + 1], a[k + 2]);
      }
  } else if (mode == 4) { /* B_RD */
    uint8_t e[9];
    e[0] = l[3]; e[1] = l[2]; e[2] = l[1]; e[3] = l[0]; e[4] = tl;
    e[5] = a[0]; e[6] = a[1]; e[7] = a[2]; e[8] = a[3];
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int k = 4 + x - y;
        dst[(uint32_t)y * stride + (uint32_t)x] = vp8_avg3(e[k - 1], e[k], e[k + 1]);
      }
  } else if (mode == 5) { /* B_VR */
    uint8_t e[9];
    e[0] = l[3]; e[1] = l[2]; e[2] = l[1]; e[3] = l[0]; e[4] = tl;
    e[5] = a[0]; e[6] = a[1]; e[7] = a[2]; e[8] = a[3];
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int z = 2 * x - y;
        uint8_t v;
        if (z == 0 || z == 2 || z == 4 || z == 6) v = vp8_avg2(e[4 + (z >> 1)], e[5 + (z >> 1)]);
        else if (z == 1 || z == 3 || z == 5) v = vp8_avg3(e[4 + (z >> 1)], e[5 + (z >> 1)], e[6 + (z >> 1)]);
        else if (z == -1) v = vp8_avg3(l[0], tl, a[0]);
        else if (z == -2) v = vp8_avg3(l[1], l[0], tl);
        else v = vp8_avg3(l[2], l[1], l[0]);
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  } else if (mode == 7) { /* B_VL */
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int k = x + (y >> 1);
        uint8_t v = (y == 2 && x == 3) ? vp8_avg3(a[4], a[5], a[6])
                  : (y == 3 && x == 3) ? vp8_avg3(a[5], a[6], a[7])
                  : (y & 1) ? vp8_avg3(a[k], a[k + 1], a[k + 2])
                  : vp8_avg2(a[k], a[k + 1]);
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  } else if (mode == 8) { /* B_HD */
    uint8_t e[9];
    e[0] = l[3]; e[1] = l[2]; e[2] = l[1]; e[3] = l[0]; e[4] = tl;
    e[5] = a[0]; e[6] = a[1]; e[7] = a[2]; e[8] = a[3];
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int z = 2 * y - x;
        uint8_t v;
        if (z == 0 || z == 2 || z == 4 || z == 6) v = vp8_avg2(e[4 - (z >> 1)], e[3 - (z >> 1)]);
        else if (z == 1 || z == 3 || z == 5) v = vp8_avg3(e[4 - ((z + 1) >> 1) - 1], e[4 - ((z + 1) >> 1)], e[5 - ((z + 1) >> 1)]);
        else if (z == -1) v = vp8_avg3(l[0], tl, a[0]);
        else if (z == -2) v = vp8_avg3(tl, a[0], a[1]);
        else v = vp8_avg3(a[0], a[1], a[2]);
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  } else { /* B_HU (9) */
    for (y = 0; y < 4; ++y)
      for (x = 0; x < 4; ++x) {
        int z = x + 2 * y;
        uint8_t v;
        if (z == 0 || z == 2 || z == 4) v = vp8_avg2(l[z >> 1], l[(z >> 1) + 1]);
        else if (z == 1 || z == 3) v = vp8_avg3(l[z >> 1], l[(z >> 1) + 1], l[(z >> 1) + 2]);
        else if (z == 5) v = vp8_avg3(l[2], l[3], l[3]);
        else v = l[3];
        dst[(uint32_t)y * stride + (uint32_t)x] = v;
      }
  }
}

struct vp8_quant {
  int y1_dc, y1_ac;
  int y2_dc, y2_ac;
  int uv_dc, uv_ac;
};

struct vp8_nz_row {
  uint8_t y[4];
  uint8_t u[2];
  uint8_t v[2];
  uint8_t y2;
  uint8_t bmode[4];
};

int wp_decode_vp8_chunk(const uint8_t *data, size_t len,
                               const struct capy_image_allocator *al,
                               const struct capy_image_limits *lim,
                               struct capy_image_rgba32 *out) {
  uint32_t tag, first_part, w, h, mb_w, mb_h, mbx, mby, n_part, p;
  struct vp8_bool b0, dpart[8];
  int seg_en = 0, seg_upd_map = 0, seg_abs = 0;
  int seg_q[4] = {0, 0, 0, 0};
  uint8_t seg_prob[3] = {255, 255, 255};
  int q_idx, ydcd = 0, y2dcd = 0, y2acd = 0, uvdcd = 0, uvacd = 0;
  int use_skip = 0;
  uint8_t skip_prob = 0u;
  struct vp8_quant dq[4];
  uint8_t probs[4][8][3][11];
  uint8_t *y_plane = 0, *u_plane = 0, *v_plane = 0;
  struct vp8_nz_row *top_nz = 0;
  uint32_t *px = 0;
  size_t out_bytes, off;
  int t, b, pr, i;

  if (len < 10u) return CAPY_IMAGE_ERR_CORRUPT_DATA;
  tag = wp_u32le(data) & 0xFFFFFFu;
  if (tag & 1u) return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  first_part = (tag >> 5) & 0x7FFFFu;
  if (data[3] != 0x9Du || data[4] != 0x01u || data[5] != 0x2Au)
    return CAPY_IMAGE_ERR_CORRUPT_DATA;
  w = (uint32_t)(wp_u16le(data + 6u) & 0x3FFFu);
  h = (uint32_t)(wp_u16le(data + 8u) & 0x3FFFu);
  if (w == 0u || h == 0u || w > lim->max_width || h > lim->max_height)
    return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  out_bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
  if (out_bytes > lim->max_output_bytes) return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  if (10u + first_part > len) return CAPY_IMAGE_ERR_TRUNCATED_DATA;

  mb_w = (w + 15u) >> 4;
  mb_h = (h + 15u) >> 4;
  y_plane = (uint8_t *)wp_alloc(al, (size_t)(mb_w * 16u) * (mb_h * 16u));
  u_plane = (uint8_t *)wp_alloc(al, (size_t)(mb_w * 8u) * (mb_h * 8u));
  v_plane = (uint8_t *)wp_alloc(al, (size_t)(mb_w * 8u) * (mb_h * 8u));
  top_nz = (struct vp8_nz_row *)wp_alloc(al, (size_t)mb_w * sizeof(*top_nz));
  px = (uint32_t *)wp_alloc(al, out_bytes);
  if (!y_plane || !u_plane || !v_plane || !top_nz || !px) {
    wp_free(al, y_plane); wp_free(al, u_plane); wp_free(al, v_plane);
    wp_free(al, top_nz); wp_free(al, px);
    return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
  }
  wp_zero(top_nz, (size_t)mb_w * sizeof(*top_nz));

  vb_init(&b0, data + 10u, first_part);
  (void)vb_read(&b0, 128u); /* color_space */
  (void)vb_read(&b0, 128u); /* clamp_type */
  seg_en = vb_read(&b0, 128u);
  if (seg_en) {
    int upd_data;
    seg_upd_map = vb_read(&b0, 128u);
    upd_data = vb_read(&b0, 128u);
    if (upd_data) {
      seg_abs = vb_read(&b0, 128u);
      for (i = 0; i < 4; ++i)
        if (vb_read(&b0, 128u)) seg_q[i] = vb_slit(&b0, 7);
      for (i = 0; i < 4; ++i)
        if (vb_read(&b0, 128u)) (void)vb_slit(&b0, 6);
    }
    if (seg_upd_map) {
      for (i = 0; i < 3; ++i)
        if (vb_read(&b0, 128u)) seg_prob[i] = (uint8_t)vb_lit(&b0, 8);
    }
  }
  (void)vb_read(&b0, 128u); /* filter_type */
  (void)vb_lit(&b0, 6);     /* loop_filter_level */
  (void)vb_lit(&b0, 3);     /* sharpness_level */
  if (vb_read(&b0, 128u)) { /* mode_ref_lf_delta_enabled */
    if (vb_read(&b0, 128u)) {
      for (i = 0; i < 4; ++i) if (vb_read(&b0, 128u)) (void)vb_slit(&b0, 6);
      for (i = 0; i < 4; ++i) if (vb_read(&b0, 128u)) (void)vb_slit(&b0, 6);
    }
  }
  n_part = 1u << vb_lit(&b0, 2);
  q_idx = (int)vb_lit(&b0, 7);
  if (vb_read(&b0, 128u)) ydcd = vb_slit(&b0, 4);
  if (vb_read(&b0, 128u)) y2dcd = vb_slit(&b0, 4);
  if (vb_read(&b0, 128u)) y2acd = vb_slit(&b0, 4);
  if (vb_read(&b0, 128u)) uvdcd = vb_slit(&b0, 4);
  if (vb_read(&b0, 128u)) uvacd = vb_slit(&b0, 4);
  (void)vb_read(&b0, 128u); /* refresh_entropy_probs */

  for (t = 0; t < 4; ++t) {
    for (b = 0; b < 8; ++b) {
      for (pr = 0; pr < 3; ++pr) {
        for (i = 0; i < 11; ++i) {
          uint8_t val = k_vp8_coeff_probs[t][b][pr][i];
          if (vb_read(&b0, k_vp8_coeff_update_probs[t][b][pr][i])) {
            val = (uint8_t)vb_lit(&b0, 8);
          }
          probs[t][b][pr][i] = val;
        }
      }
    }
  }
  use_skip = vb_read(&b0, 128u);
  if (use_skip) skip_prob = (uint8_t)vb_lit(&b0, 8);

  for (i = 0; i < 4; ++i) {
    int base = seg_en ? (seg_abs ? seg_q[i] : q_idx + seg_q[i]) : q_idx;
    int y2a = ((int)k_vp8_ac_qlookup[vp8_clip_q(base + y2acd)] * 155) / 100;
    int uvdc = (int)k_vp8_dc_qlookup[vp8_clip_q(base + uvdcd)];
    dq[i].y1_dc = (int)k_vp8_dc_qlookup[vp8_clip_q(base + ydcd)];
    dq[i].y1_ac = (int)k_vp8_ac_qlookup[vp8_clip_q(base)];
    dq[i].y2_dc = (int)k_vp8_dc_qlookup[vp8_clip_q(base + y2dcd)] * 2;
    dq[i].y2_ac = y2a < 8 ? 8 : y2a;
    dq[i].uv_dc = uvdc > 132 ? 132 : uvdc;
    dq[i].uv_ac = (int)k_vp8_ac_qlookup[vp8_clip_q(base + uvacd)];
  }

  off = 10u + first_part;
  {
    size_t sz_tbl = (size_t)(n_part - 1u) * 3u;
    size_t p_off = off + sz_tbl;
    if (p_off > len) {
      wp_free(al, y_plane); wp_free(al, u_plane); wp_free(al, v_plane);
      wp_free(al, top_nz); wp_free(al, px);
      return CAPY_IMAGE_ERR_TRUNCATED_DATA;
    }
    for (p = 0u; p < n_part - 1u; ++p) {
      size_t plen = (size_t)data[off + p * 3u] |
                    ((size_t)data[off + p * 3u + 1u] << 8) |
                    ((size_t)data[off + p * 3u + 2u] << 16);
      if (plen > len - p_off) plen = len - p_off;
      vb_init(&dpart[p], data + p_off, plen);
      p_off += plen;
    }
    vb_init(&dpart[n_part - 1u], data + p_off, len - p_off);
  }

  for (mby = 0u; mby < mb_h; ++mby) {
    struct vp8_bool *tb = &dpart[mby % n_part];
    struct vp8_nz_row left_nz;
    wp_zero(&left_nz, sizeof(left_nz));
    for (mbx = 0u; mbx < mb_w; ++mbx) {
      struct vp8_nz_row *tn = &top_nz[mbx];
      int seg_id = 0, skip = 0, is_i4x4, y_mode = 0, uv_mode = 0;
      uint8_t bmodes[16];
      uint32_t y_stride = mb_w * 16u, uv_stride = mb_w * 8u;
      uint8_t *yp = y_plane + (size_t)(mby * 16u) * y_stride + mbx * 16u;
      uint8_t *up = u_plane + (size_t)(mby * 8u) * uv_stride + mbx * 8u;
      uint8_t *vp = v_plane + (size_t)(mby * 8u) * uv_stride + mbx * 8u;
      int16_t y2_dc[16];
      int by, bx;
      const struct vp8_quant *q;

      if (seg_en && seg_upd_map) {
        seg_id = !vb_read(&b0, seg_prob[0]) ? vb_read(&b0, seg_prob[1])
                                            : (vb_read(&b0, seg_prob[2]) + 2);
      }
      if (use_skip) skip = vb_read(&b0, skip_prob);
      is_i4x4 = !vb_read(&b0, 145u);
      if (!is_i4x4) {
        y_mode = vb_read(&b0, 156u) ? (vb_read(&b0, 128u) ? 1 : 3)
                                    : (vb_read(&b0, 163u) ? 2 : 0);
        for (i = 0; i < 4; ++i) { tn->bmode[i] = (uint8_t)y_mode; left_nz.bmode[i] = (uint8_t)y_mode; }
      } else {
        for (by = 0; by < 4; ++by) {
          int lm = (int)left_nz.bmode[by];
          for (bx = 0; bx < 4; ++bx) {
            const uint8_t *bp = k_vp8_kf_bmode_prob[tn->bmode[bx]][lm];
            int idx = k_vp8_bmode_tree[vb_read(&b0, bp[0])];
            while (idx > 0) idx = k_vp8_bmode_tree[2 * idx + vb_read(&b0, bp[idx])];
            lm = -idx;
            bmodes[by * 4 + bx] = (uint8_t)lm;
            tn->bmode[bx] = (uint8_t)lm;
          }
          left_nz.bmode[by] = (uint8_t)lm;
        }
      }
      uv_mode = !vb_read(&b0, 142u) ? 0
                : !vb_read(&b0, 114u) ? 2
                : vb_read(&b0, 183u) ? 1 : 3;
      q = &dq[seg_id & 3];
      for (i = 0; i < 16; ++i) y2_dc[i] = 0;

      if (!is_i4x4) {
        vp8_pred_nxn(yp, y_stride, 16, y_mode, mbx, mby);
        if (!skip) {
          int16_t raw[16];
          int nz = vp8_decode_coeffs(tb, probs[1], 0, (int)tn->y2 + (int)left_nz.y2,
                                     q->y2_dc, q->y2_ac, raw);
          tn->y2 = left_nz.y2 = (uint8_t)nz;
          if (nz) vp8_iwht4x4(raw, y2_dc);
          for (by = 0; by < 4; ++by) {
            for (bx = 0; bx < 4; ++bx) {
              int16_t ac[16];
              int bnz = vp8_decode_coeffs(tb, probs[0], 1,
                                          (int)tn->y[bx] + (int)left_nz.y[by],
                                          q->y1_dc, q->y1_ac, ac);
              tn->y[bx] = left_nz.y[by] = (uint8_t)bnz;
              ac[0] = y2_dc[by * 4 + bx];
              if (bnz || ac[0] != 0) {
                vp8_idct4x4_add(yp + (uint32_t)(by * 4) * y_stride + (uint32_t)(bx * 4),
                                y_stride, ac);
              }
            }
          }
        } else {
          tn->y2 = left_nz.y2 = 0u;
          for (i = 0; i < 4; ++i) tn->y[i] = left_nz.y[i] = 0u;
        }
      } else {
        for (by = 0; by < 4; ++by) {
          for (bx = 0; bx < 4; ++bx) {
            int ht = (by > 0 || mby > 0u), hl = (bx > 0 || mbx > 0u);
            int htr = (bx < 3) ? 1 : ((by == 0 && mby > 0u && mbx + 1u < mb_w) ? 1 : 0);
            uint8_t *dst = yp + (uint32_t)(by * 4) * y_stride + (uint32_t)(bx * 4);
            vp8_pred_4x4(dst, y_stride, (int)bmodes[by * 4 + bx], ht, hl, htr);
            if (!skip) {
              int16_t c[16];
              int bnz = vp8_decode_coeffs(tb, probs[3], 0,
                                          (int)tn->y[bx] + (int)left_nz.y[by],
                                          q->y1_dc, q->y1_ac, c);
              tn->y[bx] = left_nz.y[by] = (uint8_t)bnz;
              if (bnz) vp8_idct4x4_add(dst, y_stride, c);
            } else {
              tn->y[bx] = left_nz.y[by] = 0u;
            }
          }
        }
      }

      vp8_pred_nxn(up, uv_stride, 8, uv_mode, mbx, mby);
      vp8_pred_nxn(vp, uv_stride, 8, uv_mode, mbx, mby);
      for (by = 0; by < 2; ++by) {
        for (bx = 0; bx < 2; ++bx) {
          if (!skip) {
            int16_t c[16];
            int nz = vp8_decode_coeffs(tb, probs[2], 0,
                                       (int)tn->u[bx] + (int)left_nz.u[by],
                                       q->uv_dc, q->uv_ac, c);
            tn->u[bx] = left_nz.u[by] = (uint8_t)nz;
            if (nz) {
              vp8_idct4x4_add(up + (uint32_t)(by * 4) * uv_stride + (uint32_t)(bx * 4),
                              uv_stride, c);
            }
          } else {
            tn->u[bx] = left_nz.u[by] = 0u;
          }
        }
      }
      for (by = 0; by < 2; ++by) {
        for (bx = 0; bx < 2; ++bx) {
          if (!skip) {
            int16_t c[16];
            int nz = vp8_decode_coeffs(tb, probs[2], 0,
                                       (int)tn->v[bx] + (int)left_nz.v[by],
                                       q->uv_dc, q->uv_ac, c);
            tn->v[bx] = left_nz.v[by] = (uint8_t)nz;
            if (nz) {
              vp8_idct4x4_add(vp + (uint32_t)(by * 4) * uv_stride + (uint32_t)(bx * 4),
                              uv_stride, c);
            }
          } else {
            tn->v[bx] = left_nz.v[by] = 0u;
          }
        }
      }
    }
  }

  {
    uint32_t x, y;
    for (y = 0u; y < h; ++y) {
      for (x = 0u; x < w; ++x) {
        int yy = (int)y_plane[y * (mb_w * 16u) + x] - 16;
        int uu = (int)u_plane[(y >> 1) * (mb_w * 8u) + (x >> 1)] - 128;
        int vv = (int)v_plane[(y >> 1) * (mb_w * 8u) + (x >> 1)] - 128;
        int r = (298 * yy + 409 * vv + 128) >> 8;
        int g = (298 * yy - 100 * uu - 208 * vv + 128) >> 8;
        int bl = (298 * yy + 516 * uu + 128) >> 8;
        px[y * w + x] = 0xFF000000u | ((uint32_t)wp_clip8(r) << 16) |
                        ((uint32_t)wp_clip8(g) << 8) | (uint32_t)wp_clip8(bl);
      }
    }
  }
  wp_free(al, y_plane); wp_free(al, u_plane); wp_free(al, v_plane);
  wp_free(al, top_nz);
  out->width = w;
  out->height = h;
  out->pixels = px;
  out->allocator = *al;
  return CAPY_IMAGE_OK;
}

/*
 * CapyCodecs freestanding WebP VP8L lossless decoder.
 */
#include "internal/webp_internal.h"

void vp8l_br_init(struct vp8l_br *b, const uint8_t *data, size_t size) {
  b->data = data;
  b->size = size;
  b->pos = 0u;
  b->buf = 0u;
  b->bits = 0;
  b->err = 0;
}

static void br_fill(struct vp8l_br *b) {
  while (b->bits <= 56 && b->pos < b->size) {
    b->buf |= (uint64_t)b->data[b->pos++] << b->bits;
    b->bits += 8;
  }
}

static uint32_t br_read(struct vp8l_br *b, int n) {
  uint32_t v;
  if (n == 0) return 0u;
  br_fill(b);
  if (b->bits < n) { b->err = 1; return 0u; }
  v = (uint32_t)(b->buf & (((uint64_t)1u << n) - 1u));
  b->buf >>= n;
  b->bits -= n;
  return v;
}

/* ---- VP8L Canonical Huffman Table (LSB-first lookup) -------------------- */

#define VP8L_MAX_BITS 15
#define VP8L_FAST_BITS 8
#define VP8L_FAST_SZ (1u << VP8L_FAST_BITS)

struct vp8l_huff {
  int max_sym;
  int single;
  int single_sym;
  uint8_t *lens;
  uint32_t *codes; /* bit-reversed canonical codes? Stored MSB-first + match rev */
  uint16_t fast_sym[VP8L_FAST_SZ];
  uint8_t fast_len[VP8L_FAST_SZ];
};

static uint32_t wp_rev_bits(uint32_t v, int n) {
  uint32_t r = 0u;
  int i;
  for (i = 0; i < n; ++i) {
    r = (r << 1) | (v & 1u);
    v >>= 1;
  }
  return r;
}

static int huff_build(struct vp8l_huff *h, const uint8_t *lens, int nsyms,
                      const struct capy_image_allocator *al) {
  int count[VP8L_MAX_BITS + 1];
  uint32_t next_code[VP8L_MAX_BITS + 1];
  int i, nz = 0, last_nz = 0, code = 0;
  wp_zero(h, sizeof(*h));
  h->max_sym = nsyms;
  for (i = 0; i <= VP8L_MAX_BITS; ++i) count[i] = 0;
  for (i = 0; i < nsyms; ++i) {
    if (lens[i] > VP8L_MAX_BITS) return 0;
    if (lens[i] > 0u) {
      count[lens[i]]++;
      nz++;
      last_nz = i;
    }
  }
  if (nz == 0) { h->single = 1; h->single_sym = 0; return 1; }
  if (nz == 1) { h->single = 1; h->single_sym = last_nz; return 1; }
  h->lens = (uint8_t *)wp_alloc(al, (size_t)nsyms);
  h->codes = (uint32_t *)wp_alloc(al, (size_t)nsyms * sizeof(uint32_t));
  if (!h->lens || !h->codes) {
    wp_free(al, h->lens);
    wp_free(al, h->codes);
    h->lens = 0; h->codes = 0;
    return 0;
  }
  next_code[0] = 0u;
  for (i = 1; i <= VP8L_MAX_BITS; ++i) {
    code = (code + count[i - 1]) << 1;
    next_code[i] = (uint32_t)code;
  }
  for (i = 0; i < nsyms; ++i) {
    uint8_t l = lens[i];
    h->lens[i] = l;
    if (l > 0u) {
      uint32_t rc = wp_rev_bits(next_code[l]++, (int)l);
      h->codes[i] = rc;
      if (l <= VP8L_FAST_BITS) {
        uint32_t step = 1u << l;
        uint32_t idx;
        for (idx = rc; idx < VP8L_FAST_SZ; idx += step) {
          h->fast_sym[idx] = (uint16_t)i;
          h->fast_len[idx] = l;
        }
      }
    }
  }
  return 1;
}

static void huff_free(struct vp8l_huff *h, const struct capy_image_allocator *al) {
  wp_free(al, h->lens);
  wp_free(al, h->codes);
  h->lens = 0; h->codes = 0;
}

static int huff_read(struct vp8l_br *b, const struct vp8l_huff *h) {
  uint32_t peek;
  int i;
  if (h->single) return h->single_sym;
  br_fill(b);
  peek = (uint32_t)(b->buf & (VP8L_FAST_SZ - 1u));
  if (h->fast_len[peek] > 0u && h->fast_len[peek] <= b->bits) {
    int l = (int)h->fast_len[peek];
    b->buf >>= l;
    b->bits -= l;
    return (int)h->fast_sym[peek];
  }
  for (i = 0; i < h->max_sym; ++i) {
    uint8_t l = h->lens[i];
    if (l > VP8L_FAST_BITS && l <= b->bits) {
      uint32_t mask = ((uint32_t)1u << l) - 1u;
      if (((uint32_t)b->buf & mask) == h->codes[i]) {
        b->buf >>= l;
        b->bits -= l;
        return i;
      }
    }
  }
  b->err = 1;
  return 0;
}

static const uint8_t k_cl_order[19] = {
    17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static int vp8l_read_huff(struct vp8l_br *b, int alpha_sz,
                          struct vp8l_huff *out,
                          const struct capy_image_allocator *al) {
  int simple = (int)br_read(b, 1);
  if (simple) {
    int nsyms = (int)br_read(b, 1) + 1;
    int first_8 = (int)br_read(b, 1);
    uint8_t *lens = (uint8_t *)wp_alloc(al, (size_t)alpha_sz);
    int s0, s1 = 0, ok;
    if (!lens) return 0;
    wp_zero(lens, (size_t)alpha_sz);
    s0 = (int)br_read(b, first_8 ? 8 : 1);
    if (s0 >= alpha_sz) { wp_free(al, lens); return 0; }
    lens[s0] = 1u;
    if (nsyms == 2) {
      s1 = (int)br_read(b, 8);
      if (s1 >= alpha_sz) { wp_free(al, lens); return 0; }
      lens[s1] = 1u;
    }
    ok = huff_build(out, lens, alpha_sz, al);
    wp_free(al, lens);
    return ok;
  } else {
    int ncl = (int)br_read(b, 4) + 4;
    uint8_t cl_lens[19];
    struct vp8l_huff cl_h;
    uint8_t *lens;
    int max_sym = alpha_sz, i, sym = 0, prev = 8, ok;
    wp_zero(cl_lens, sizeof(cl_lens));
    for (i = 0; i < ncl; ++i) cl_lens[k_cl_order[i]] = (uint8_t)br_read(b, 3);
    if (!huff_build(&cl_h, cl_lens, 19, al)) return 0;
    if (br_read(b, 1)) {
      int lbits = 2 + 2 * (int)br_read(b, 3);
      max_sym = 2 + (int)br_read(b, lbits);
      if (max_sym > alpha_sz) { huff_free(&cl_h, al); return 0; }
    }
    lens = (uint8_t *)wp_alloc(al, (size_t)alpha_sz);
    if (!lens) { huff_free(&cl_h, al); return 0; }
    wp_zero(lens, (size_t)alpha_sz);
    while (sym < alpha_sz && max_sym-- > 0 && !b->err) {
      int c = huff_read(b, &cl_h);
      if (c < 16) {
        lens[sym++] = (uint8_t)c;
        if (c != 0) prev = c;
      } else if (c == 16) {
        int rep = (int)br_read(b, 2) + 3;
        while (rep-- > 0 && sym < alpha_sz) lens[sym++] = (uint8_t)prev;
      } else if (c == 17) {
        int rep = (int)br_read(b, 3) + 3;
        sym += rep;
      } else {
        int rep = (int)br_read(b, 7) + 11;
        sym += rep;
      }
    }
    huff_free(&cl_h, al);
    ok = (!b->err) && huff_build(out, lens, alpha_sz, al);
    wp_free(al, lens);
    return ok;
  }
}

/* ---- VP8L Transforms & Core Decoder ------------------------------------- */

static const int8_t k_dist_map[120][2] = {
    {0,1},{1,0},{1,1},{-1,1},{0,2},{2,0},{1,2},{-1,2},{2,1},{-2,1},{2,2},{-2,2},
    {0,3},{3,0},{1,3},{-1,3},{3,1},{-3,1},{2,3},{-2,3},{3,2},{-3,2},{0,4},{4,0},
    {1,4},{-1,4},{4,1},{-4,1},{3,3},{-3,3},{2,4},{-2,4},{4,2},{-4,2},{0,5},{3,4},
    {-3,4},{4,3},{-4,3},{5,0},{1,5},{-1,5},{5,1},{-5,1},{2,5},{-2,5},{5,2},{-5,2},
    {4,4},{-4,4},{3,5},{-3,5},{5,3},{-5,3},{0,6},{6,0},{1,6},{-1,6},{6,1},{-6,1},
    {2,6},{-2,6},{6,2},{-6,2},{4,5},{-4,5},{5,4},{-5,4},{3,6},{-3,6},{6,3},{-6,3},
    {0,7},{7,0},{1,7},{-1,7},{5,5},{-5,5},{7,1},{-7,1},{4,6},{-4,6},{6,4},{-6,4},
    {2,7},{-2,7},{7,2},{-7,2},{3,7},{-3,7},{7,3},{-7,3},{5,6},{-5,6},{6,5},{-6,5},
    {8,0},{4,7},{-4,7},{7,4},{-7,4},{8,1},{8,2},{6,6},{-6,6},{8,3},{5,7},{-5,7},
    {7,5},{-7,5},{8,4},{6,7},{-6,7},{7,6},{-7,6},{8,5},{7,7},{-7,7},{8,6},{8,7}};

static uint32_t vp8l_add_px(uint32_t a, uint32_t b) {
  uint32_t r = ((a & 0xFF0000u) + (b & 0xFF0000u)) & 0xFF0000u;
  uint32_t g = ((a & 0x00FF00u) + (b & 0x00FF00u)) & 0x00FF00u;
  uint32_t bl = ((a & 0x0000FFu) + (b & 0x0000FFu)) & 0x0000FFu;
  uint32_t al = ((a >> 24) + (b >> 24)) & 0xFFu;
  return (al << 24) | r | g | bl;
}

static uint32_t vp8l_avg2(uint32_t a, uint32_t b) {
  return (((a ^ b) & 0xFEFEFEFEu) >> 1) + (a & b);
}

static uint32_t vp8l_clamped_add_sub(uint32_t a, uint32_t b, uint32_t c) {
  int i;
  uint32_t out = 0u;
  for (i = 0; i < 4; ++i) {
    int s = i * 8;
    int v = (int)((a >> s) & 0xFFu) + (int)((b >> s) & 0xFFu) -
            (int)((c >> s) & 0xFFu);
    out |= (uint32_t)wp_clip8(v) << s;
  }
  return out;
}

static uint32_t vp8l_select_px(uint32_t l, uint32_t t, uint32_t tl) {
  int pa = 0, pb = 0, i;
  for (i = 0; i < 4; ++i) {
    int s = i * 8;
    int li = (int)((l >> s) & 0xFFu);
    int ti = (int)((t >> s) & 0xFFu);
    int tli = (int)((tl >> s) & 0xFFu);
    int p = li + ti - tli;
    int dl = p - li, dt = p - ti;
    pa += (dl < 0 ? -dl : dl);
    pb += (dt < 0 ? -dt : dt);
  }
  return (pa <= pb) ? l : t;
}

static uint32_t vp8l_clamped_half(uint32_t a, uint32_t b) {
  uint32_t avg = vp8l_avg2(a, b);
  return vp8l_clamped_add_sub(avg, avg, 0u);
}

int vp8l_decode_image_data(struct vp8l_br *b, uint32_t w, uint32_t h,
                                  int is_top, uint32_t *out_px,
                                  const struct capy_image_allocator *al);

struct vp8l_xform {
  int type;
  uint32_t bits;
  uint32_t orig_w;
  uint32_t *data;
};

static int vp8l_decode_len_code(struct vp8l_br *b, int code) {
  if (code < 4) return code + 1;
  {
    int extra = (code - 2) >> 1;
    int off = (2 + (code & 1)) << extra;
    return off + (int)br_read(b, extra) + 1;
  }
}

static void vp8l_apply_xform(const struct vp8l_xform *xf, uint32_t *px,
                             uint32_t w, uint32_t h) {
  uint32_t x, y;
  if (xf->type == 2) { /* SubtractGreen */
    for (y = 0u; y < w * h; ++y) {
      uint32_t p = px[y];
      uint32_t g = (p >> 8) & 0xFFu;
      uint32_t r = (((p >> 16) & 0xFFu) + g) & 0xFFu;
      uint32_t bl = ((p & 0xFFu) + g) & 0xFFu;
      px[y] = (p & 0xFF00FF00u) | (r << 16) | bl;
    }
  } else if (xf->type == 0) { /* Predictor */
    uint32_t bw = (w + ((1u << xf->bits) - 1u)) >> xf->bits;
    px[0] = vp8l_add_px(px[0], 0xFF000000u);
    for (x = 1u; x < w; ++x) px[x] = vp8l_add_px(px[x], px[x - 1u]);
    for (y = 1u; y < h; ++y) {
      px[y * w] = vp8l_add_px(px[y * w], px[(y - 1u) * w]);
      for (x = 1u; x < w; ++x) {
        uint32_t mode = (xf->data[(y >> xf->bits) * bw + (x >> xf->bits)] >> 8) & 0x0Fu;
        uint32_t l = px[y * w + x - 1u];
        uint32_t t = px[(y - 1u) * w + x];
        uint32_t tl = px[(y - 1u) * w + x - 1u];
        uint32_t tr = (x + 1u < w) ? px[(y - 1u) * w + x + 1u] : px[y * w];
        uint32_t pred = 0xFF000000u;
        switch (mode) {
          case 0: pred = 0xFF000000u; break;
          case 1: pred = l; break;
          case 2: pred = t; break;
          case 3: pred = tr; break;
          case 4: pred = tl; break;
          case 5: pred = vp8l_avg2(vp8l_avg2(l, tr), t); break;
          case 6: pred = vp8l_avg2(l, tl); break;
          case 7: pred = vp8l_avg2(l, t); break;
          case 8: pred = vp8l_avg2(tl, t); break;
          case 9: pred = vp8l_avg2(t, tr); break;
          case 10: pred = vp8l_avg2(vp8l_avg2(l, tl), vp8l_avg2(t, tr)); break;
          case 11: pred = vp8l_select_px(l, t, tl); break;
          case 12: pred = vp8l_clamped_add_sub(l, t, tl); break;
          case 13:
            pred = vp8l_clamped_half(vp8l_avg2(l, t), tl);
            break;
          default: break;
        }
        px[y * w + x] = vp8l_add_px(px[y * w + x], pred);
      }
    }
  } else if (xf->type == 1) { /* Color */
    uint32_t bw = (w + ((1u << xf->bits) - 1u)) >> xf->bits;
    for (y = 0u; y < h; ++y) {
      for (x = 0u; x < w; ++x) {
        uint32_t c = xf->data[(y >> xf->bits) * bw + (x >> xf->bits)];
        int8_t g2r = (int8_t)(c & 0xFFu);
        int8_t g2b = (int8_t)((c >> 8) & 0xFFu);
        int8_t r2b = (int8_t)((c >> 16) & 0xFFu);
        uint32_t p = px[y * w + x];
        int8_t g = (int8_t)((p >> 8) & 0xFFu);
        int r = (int)((p >> 16) & 0xFFu) + (((int)g2r * (int)g) >> 5);
        int bl = (int)(p & 0xFFu) + (((int)g2b * (int)g) >> 5) +
                 (((int)r2b * (int)(int8_t)(r & 0xFF)) >> 5);
        px[y * w + x] = (p & 0xFF00FF00u) |
                        (((uint32_t)r & 0xFFu) << 16) |
                        ((uint32_t)bl & 0xFFu);
      }
    }
  } else if (xf->type == 3) { /* ColorIndexing (palette) */
    uint32_t pal_sz = xf->bits;
    uint32_t width_bits = (pal_sz <= 2u) ? 3u : (pal_sz <= 4u) ? 2u :
                          (pal_sz <= 16u) ? 1u : 0u;
    uint32_t mask = (1u << (8u >> width_bits)) - 1u;
    uint32_t packed_w = (xf->orig_w + ((1u << width_bits) - 1u)) >> width_bits;
    for (y = h; y > 0u; --y) {
      uint32_t ry = y - 1u;
      for (x = xf->orig_w; x > 0u; --x) {
        uint32_t rx = x - 1u;
        uint32_t src_p = px[ry * packed_w + (rx >> width_bits)];
        uint32_t shift = (rx & ((1u << width_bits) - 1u)) * (8u >> width_bits);
        uint32_t idx = ((src_p >> 8) >> shift) & mask;
        px[ry * xf->orig_w + rx] = (idx < pal_sz) ? xf->data[idx] : 0u;
      }
    }
  }
}

int vp8l_decode_image_data(struct vp8l_br *b, uint32_t w, uint32_t h,
                                  int is_top, uint32_t *out_px,
                                  const struct capy_image_allocator *al) {
  struct vp8l_xform xfs[4];
  int nxf = 0, i;
  uint32_t cur_w = w;
  int use_cache = 0, cache_bits = 0;
  uint32_t *ccache = 0, ccache_mask = 0u;
  uint32_t *hmeta = 0, hmeta_bits = 0u, hmeta_w = 0u;
  int ngroups = 1, g;
  struct vp8l_huff *groups = 0;
  uint32_t pos = 0u, total;

  if (is_top) {
    while (br_read(b, 1) && nxf < 4 && !b->err) {
      struct vp8l_xform *xf = &xfs[nxf++];
      wp_zero(xf, sizeof(*xf));
      xf->type = (int)br_read(b, 2);
      xf->orig_w = cur_w;
      if (xf->type == 0 || xf->type == 1) {
        uint32_t bits = br_read(b, 3) + 2u;
        uint32_t bw = (cur_w + ((1u << bits) - 1u)) >> bits;
        uint32_t bh = (h + ((1u << bits) - 1u)) >> bits;
        xf->bits = bits;
        xf->data = (uint32_t *)wp_alloc(al, (size_t)bw * bh * 4u);
        if (!xf->data || !vp8l_decode_image_data(b, bw, bh, 0, xf->data, al))
          goto fail;
      } else if (xf->type == 3) {
        uint32_t pal_sz = br_read(b, 8) + 1u;
        uint32_t width_bits = (pal_sz <= 2u) ? 3u : (pal_sz <= 4u) ? 2u :
                              (pal_sz <= 16u) ? 1u : 0u;
        uint32_t *pal = (uint32_t *)wp_alloc(al, (size_t)pal_sz * 4u);
        if (!pal || !vp8l_decode_image_data(b, pal_sz, 1u, 0, pal, al)) {
          wp_free(al, pal);
          goto fail;
        }
        for (i = 1; i < (int)pal_sz; ++i) pal[i] = vp8l_add_px(pal[i], pal[i - 1]);
        xf->bits = pal_sz;
        xf->data = pal;
        cur_w = (cur_w + ((1u << width_bits) - 1u)) >> width_bits;
      }
    }
  }

  use_cache = (int)br_read(b, 1);
  if (use_cache) {
    cache_bits = (int)br_read(b, 4);
    if (cache_bits < 1 || cache_bits > 11) goto fail;
    ccache = (uint32_t *)wp_alloc(al, ((size_t)1u << cache_bits) * 4u);
    if (!ccache) goto fail;
    wp_zero(ccache, ((size_t)1u << cache_bits) * 4u);
    ccache_mask = (1u << cache_bits) - 1u;
  }

  if (is_top && br_read(b, 1)) {
    uint32_t mb = br_read(b, 3) + 2u;
    uint32_t mw = (cur_w + ((1u << mb) - 1u)) >> mb;
    uint32_t mh = (h + ((1u << mb) - 1u)) >> mb;
    hmeta_bits = mb;
    hmeta_w = mw;
    hmeta = (uint32_t *)wp_alloc(al, (size_t)mw * mh * 4u);
    if (!hmeta || !vp8l_decode_image_data(b, mw, mh, 0, hmeta, al)) goto fail;
    ngroups = 0;
    for (pos = 0u; pos < mw * mh; ++pos) {
      int id = (int)((hmeta[pos] >> 8) & 0xFFFFu);
      if (id + 1 > ngroups) ngroups = id + 1;
    }
    if (ngroups <= 0 || ngroups > 4096) goto fail;
  }

  groups = (struct vp8l_huff *)wp_alloc(
      al, (size_t)ngroups * 5u * sizeof(struct vp8l_huff));
  if (!groups) goto fail;
  wp_zero(groups, (size_t)ngroups * 5u * sizeof(struct vp8l_huff));
  for (g = 0; g < ngroups; ++g) {
    int a_sz = 256 + 24 + (use_cache ? (1 << cache_bits) : 0);
    if (!vp8l_read_huff(b, a_sz, &groups[g * 5 + 0], al) ||
        !vp8l_read_huff(b, 256, &groups[g * 5 + 1], al) ||
        !vp8l_read_huff(b, 256, &groups[g * 5 + 2], al) ||
        !vp8l_read_huff(b, 256, &groups[g * 5 + 3], al) ||
        !vp8l_read_huff(b, 40, &groups[g * 5 + 4], al)) {
      goto fail;
    }
  }

  total = cur_w * h;
  pos = 0u;
  while (pos < total && !b->err) {
    int gid = 0;
    const struct vp8l_huff *ht;
    int sym;
    if (hmeta) {
      uint32_t x = pos % cur_w, y = pos / cur_w;
      gid = (int)((hmeta[(y >> hmeta_bits) * hmeta_w + (x >> hmeta_bits)] >> 8) & 0xFFFFu);
      if (gid >= ngroups) goto fail;
    }
    ht = &groups[gid * 5];
    sym = huff_read(b, &ht[0]);
    if (sym < 256) {
      uint32_t r = (uint32_t)huff_read(b, &ht[1]);
      uint32_t bl = (uint32_t)huff_read(b, &ht[2]);
      uint32_t a = (uint32_t)huff_read(b, &ht[3]);
      uint32_t px = (a << 24) | (r << 16) | ((uint32_t)sym << 8) | bl;
      out_px[pos++] = px;
      if (ccache) ccache[((0x1E35A7BDu * px) >> (32 - cache_bits)) & ccache_mask] = px;
    } else if (sym < 280) {
      int len = vp8l_decode_len_code(b, sym - 256);
      int dcode = huff_read(b, &ht[4]);
      int raw_dist = vp8l_decode_len_code(b, dcode);
      uint32_t dist;
      int k;
      if (raw_dist <= 120) {
        int dx = (int)k_dist_map[raw_dist - 1][0];
        int dy = (int)k_dist_map[raw_dist - 1][1];
        int d = dx + dy * (int)cur_w;
        dist = (d >= 1) ? (uint32_t)d : 1u;
      } else {
        dist = (uint32_t)(raw_dist - 120);
      }
      if (dist == 0u || dist > pos || (uint32_t)len > total - pos) goto fail;
      for (k = 0; k < len; ++k) {
        uint32_t px = out_px[pos - dist];
        out_px[pos++] = px;
        if (ccache) ccache[((0x1E35A7BDu * px) >> (32 - cache_bits)) & ccache_mask] = px;
      }
    } else {
      int idx = sym - 280;
      if (!ccache || idx < 0 || idx >= (1 << cache_bits)) goto fail;
      out_px[pos++] = ccache[idx];
    }
  }
  if (b->err || pos != total) goto fail;

  for (i = nxf - 1; i >= 0; --i) {
    vp8l_apply_xform(&xfs[i], out_px, cur_w, h);
    if (xfs[i].type == 3) cur_w = xfs[i].orig_w;
  }

  for (g = 0; g < ngroups * 5; ++g) huff_free(&groups[g], al);
  wp_free(al, groups);
  wp_free(al, hmeta);
  wp_free(al, ccache);
  for (i = 0; i < nxf; ++i) wp_free(al, xfs[i].data);
  return 1;

fail:
  if (groups) {
    for (g = 0; g < ngroups * 5; ++g) huff_free(&groups[g], al);
    wp_free(al, groups);
  }
  wp_free(al, hmeta);
  wp_free(al, ccache);
  for (i = 0; i < nxf; ++i) wp_free(al, xfs[i].data);
  return 0;
}

int wp_decode_vp8l_chunk(const uint8_t *data, size_t len,
                                const struct capy_image_allocator *al,
                                const struct capy_image_limits *lim,
                                struct capy_image_rgba32 *out) {
  struct vp8l_br br;
  uint32_t hdr, w, h;
  size_t out_bytes;
  uint32_t *px;
  if (len < 5u || data[0] != 0x2Fu) return CAPY_IMAGE_ERR_CORRUPT_DATA;
  hdr = wp_u32le(data + 1u);
  w = (hdr & 0x3FFFu) + 1u;
  h = ((hdr >> 14) & 0x3FFFu) + 1u;
  if (((hdr >> 29) & 0x07u) != 0u) return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  if (w == 0u || h == 0u || w > lim->max_width || h > lim->max_height)
    return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  out_bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
  if (out_bytes > lim->max_output_bytes) return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  px = (uint32_t *)wp_alloc(al, out_bytes);
  if (!px) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
  wp_zero(px, out_bytes);
  vp8l_br_init(&br, data + 5u, len - 5u);
  if (!vp8l_decode_image_data(&br, w, h, 1, px, al)) {
    wp_free(al, px);
    return CAPY_IMAGE_ERR_CORRUPT_DATA;
  }
  out->width = w;
  out->height = h;
  out->pixels = px;
  out->allocator = *al;
  return CAPY_IMAGE_OK;
}

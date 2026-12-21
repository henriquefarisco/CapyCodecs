/*
 * CapyCodecs freestanding WebP decoder: RIFF/WEBP, VP8X, ALPH (raw + VP8L),
 * VP8L (lossless Huffman + LZ77 + color cache + transforms), and VP8 (lossy
 * keyframe boolean arithmetic decoder + intra pred + WHT/IDCT + YUV->ARGB32).
 * Zero libc dependencies; uses caller-provided capy_image_allocator.
 */
#include "capy_image.h"
#include "webp_vp8_tables.h"

/* ---- Helpers ------------------------------------------------------------ */

static uint16_t wp_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t wp_u32le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wp_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static uint8_t wp_clip8(int v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static void *wp_alloc(const struct capy_image_allocator *a, size_t n) {
  if (!a || !a->alloc || n == 0u) return 0;
  return a->alloc(n, a->user_data);
}

static void wp_free(const struct capy_image_allocator *a, void *p) {
  if (a && a->free && p) a->free(p, a->user_data);
}

static int wp_eq4(const uint8_t *p, const char *s) {
  return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
         p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

/* ---- VP8L Bitstream (LSB-first) ----------------------------------------- */

struct vp8l_br {
  const uint8_t *data;
  size_t size;
  size_t pos;
  uint64_t buf;
  int bits;
  int err;
};

static void br_init(struct vp8l_br *b, const uint8_t *data, size_t size) {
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

static int vp8l_decode_image_data(struct vp8l_br *b, uint32_t w, uint32_t h,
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

static int vp8l_decode_image_data(struct vp8l_br *b, uint32_t w, uint32_t h,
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

static int wp_decode_vp8l_chunk(const uint8_t *data, size_t len,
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
  br_init(&br, data + 5u, len - 5u);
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
        dst[(uint32_t)y * stride + (uint32_t)x] =
            (y & 1) ? vp8_avg3(a[k], a[k + 1], a[k + 2]) : vp8_avg2(a[k], a[k + 1]);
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

static int wp_decode_vp8_chunk(const uint8_t *data, size_t len,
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

/* ---- ALPH Chunk Applier (Raw + VP8L Alpha + Unfilter) ------------------- */

static void wp_apply_alph(const uint8_t *alph, size_t alen,
                          struct capy_image_rgba32 *img,
                          const struct capy_image_allocator *al) {
  uint8_t flags, comp, filt;
  size_t total, i;
  uint8_t *plane = 0;
  uint32_t *tmp = 0;
  if (!alph || alen < 2u || !img || !img->pixels) return;
  flags = alph[0];
  comp = flags & 0x03u;
  filt = (flags >> 2) & 0x03u;
  total = (size_t)img->width * (size_t)img->height;
  plane = (uint8_t *)wp_alloc(al, total);
  if (!plane) return;
  if (comp == 0u) {
    if (alen - 1u < total) { wp_free(al, plane); return; }
    for (i = 0u; i < total; ++i) plane[i] = alph[1u + i];
  } else if (comp == 1u) {
    struct vp8l_br br;
    tmp = (uint32_t *)wp_alloc(al, total * 4u);
    if (!tmp) { wp_free(al, plane); return; }
    wp_zero(tmp, total * 4u);
    br_init(&br, alph + 1u, alen - 1u);
    if (!vp8l_decode_image_data(&br, img->width, img->height, 1, tmp, al)) {
      wp_free(al, tmp); wp_free(al, plane); return;
    }
    for (i = 0u; i < total; ++i) plane[i] = (uint8_t)((tmp[i] >> 8) & 0xFFu);
    wp_free(al, tmp);
  } else {
    wp_free(al, plane);
    return;
  }
  if (filt != 0u) {
    uint32_t x, y, w = img->width, h = img->height;
    for (y = 0u; y < h; ++y) {
      for (x = 0u; x < w; ++x) {
        int a = (x > 0u) ? (int)plane[y * w + x - 1u] : (y > 0u ? (int)plane[(y - 1u) * w] : 0);
        int b = (y > 0u) ? (int)plane[(y - 1u) * w + x] : 0;
        int c = (x > 0u && y > 0u) ? (int)plane[(y - 1u) * w + x - 1u] : 0;
        int p = 0;
        if (filt == 1u) p = a;
        else if (filt == 2u) p = b;
        else if (filt == 3u) p = a + b - c;
        if (p < 0) p = 0; else if (p > 255) p = 255;
        plane[y * w + x] = (uint8_t)((plane[y * w + x] + p) & 0xFF);
      }
    }
  }
  for (i = 0u; i < total; ++i) {
    img->pixels[i] = (img->pixels[i] & 0x00FFFFFFu) | ((uint32_t)plane[i] << 24);
  }
  wp_free(al, plane);
}

/* ---- Public Entry Points ------------------------------------------------ */

int capy_webp_decode_memory_limited(const uint8_t *data, size_t size,
                                    const struct capy_image_allocator *allocator,
                                    const struct capy_image_limits *limits,
                                    struct capy_image_rgba32 *out) {
  struct capy_image_limits def_lim;
  const struct capy_image_limits *lim = limits ? limits : &def_lim;
  size_t pos = 12u;
  const uint8_t *vp8l = 0, *vp8 = 0, *alph = 0;
  size_t vp8l_len = 0u, vp8_len = 0u, alph_len = 0u;
  int rc;
  if (!out) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  wp_zero(out, sizeof(*out));
  if (!data || !allocator || !allocator->alloc || size < 12u)
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  if (!wp_eq4(data, "RIFF") || !wp_eq4(data + 8u, "WEBP"))
    return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  if (!limits) capy_image_default_limits(&def_lim);
  while (pos + 8u <= size) {
    uint32_t csz = wp_u32le(data + pos + 4u);
    size_t pay = pos + 8u;
    size_t step = 8u + (size_t)csz + ((csz & 1u) ? 1u : 0u);
    if (csz > size - pay) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
    if (wp_eq4(data + pos, "VP8L")) { vp8l = data + pay; vp8l_len = csz; }
    else if (wp_eq4(data + pos, "VP8 ")) { vp8 = data + pay; vp8_len = csz; }
    else if (wp_eq4(data + pos, "ALPH")) { alph = data + pay; alph_len = csz; }
    if (step == 0u || step > size - pos) break;
    pos += step;
  }
  if (vp8l) rc = wp_decode_vp8l_chunk(vp8l, vp8l_len, allocator, lim, out);
  else if (vp8) rc = wp_decode_vp8_chunk(vp8, vp8_len, allocator, lim, out);
  else return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  if (rc == CAPY_IMAGE_OK && alph && !vp8l) wp_apply_alph(alph, alph_len, out, allocator);
  return rc;
}

int capy_webp_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_image_allocator *allocator,
                            struct capy_image_rgba32 *out) {
  return capy_webp_decode_memory_limited(data, size, allocator, 0, out);
}

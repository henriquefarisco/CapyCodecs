#include "internal/jpeg_internal.h"

static const uint8_t capy_jpeg_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

static void capy_jpeg_zero(void *ptr, size_t len) {
  uint8_t *p = (uint8_t *)ptr;
  while (len--) *p++ = 0;
}

static void capy_jpeg_rgba32_reset(struct capy_image_rgba32 *image) {
  if (!image) return;
  image->width = 0; image->height = 0; image->pixels = 0;
  image->allocator.alloc = 0; image->allocator.free = 0; image->allocator.user_data = 0;
}

static void capy_jpeg_free_temp(const struct capy_image_allocator *a, void *p) {
  if (a && a->free && p) a->free(p, a->user_data);
}

static int capy_jpeg_read_byte(struct capy_jpeg_ctx *ctx) {
  if (ctx->pos >= ctx->len) { ctx->eof = 1; return 0; }
  return ctx->data[ctx->pos++];
}

static uint16_t capy_jpeg_read_u16(struct capy_jpeg_ctx *ctx) {
  uint8_t hi = (uint8_t)capy_jpeg_read_byte(ctx);
  uint8_t lo = (uint8_t)capy_jpeg_read_byte(ctx);
  return (uint16_t)(((uint16_t)hi << 8) | lo);
}

static int capy_jpeg_segment_available(const struct capy_jpeg_ctx *ctx, int seg_len) {
  return (ctx && seg_len >= 2) ? ((size_t)(seg_len - 2) <= ctx->len - ctx->pos) : 0;
}

static void capy_jpeg_build_huff(struct capy_jpeg_huff *h) {
  int code = 0, val_idx = 0;
  for (int l = 1; l <= 16; ++l) {
    if (h->bits[l] == 0) {
      h->maxcode[l] = -1;
      h->delta[l] = 0;
    } else {
      h->delta[l] = val_idx - code;
      h->maxcode[l] = code + h->bits[l] - 1;
      val_idx += h->bits[l];
      code += h->bits[l];
    }
    code <<= 1;
  }
  h->maxcode[17] = 0xFFFFFF;
  h->built = 1;
}

static void capy_jpeg_refill_bits(struct capy_jpeg_ctx *ctx) {
  while (ctx->bits_left <= 24) {
    if (ctx->pos >= ctx->len) {
      ctx->eof = 1;
      break;
    }
    uint8_t b = ctx->data[ctx->pos++];
    if (b == 0xFFu) {
      uint8_t b2;
      if (ctx->pos >= ctx->len) {
        ctx->eof = 1;
        break;
      }
      b2 = ctx->data[ctx->pos];
      if (b2 == 0x00u) {
        ++ctx->pos;
      } else if (b2 >= CAPY_JPEG_RST0 && b2 <= CAPY_JPEG_RST7) {
        ++ctx->pos;
        continue;
      } else {
        --ctx->pos;
        ctx->eof = 1;
        break;
      }
    }
    ctx->bits = (ctx->bits << 8) | b;
    ctx->bits_left += 8;
  }
}

static int capy_jpeg_get_bits(struct capy_jpeg_ctx *ctx, int n) {
  if (n == 0) return 0;
  capy_jpeg_refill_bits(ctx);
  if (ctx->bits_left < n) return 0;
  ctx->bits_left -= n;
  return (int)((ctx->bits >> ctx->bits_left) & ((1u << n) - 1u));
}

static int capy_jpeg_huff_decode(struct capy_jpeg_ctx *ctx, struct capy_jpeg_huff *h) {
  int code = 0;
  if (!h->built) return -1;
  for (int l = 1; l <= 16; ++l) {
    code = (code << 1) | capy_jpeg_get_bits(ctx, 1);
    if (code <= h->maxcode[l]) return h->vals[code + h->delta[l]];
  }
  return -1;
}

static int capy_jpeg_receive_extend(struct capy_jpeg_ctx *ctx, int n) {
  int v;
  if (n == 0) return 0;
  v = capy_jpeg_get_bits(ctx, n);
  if (v < (1 << (n - 1))) v -= (1 << n) - 1;
  return v;
}


/* Fast separable 1D-rows + 1D-cols integer 8x8 IDCT (exact fixed-point). */
static void capy_jpeg_idct_1d(const int32_t *in, int32_t *out, int in_stride,
                              int out_stride, int shift) {
  static const int16_t k_cos[8][8] = {
      {128, 128, 128, 128, 128, 128, 128, 128},
      {126, 106, 71, 25, -25, -71, -106, -126},
      {119, 49, -49, -119, -119, -49, 49, 119},
      {106, -25, -126, -71, 71, 126, 25, -106},
      {91, -91, -91, 91, 91, -91, -91, 91},
      {71, -126, 25, 106, -106, -25, 126, -71},
      {49, -119, 119, -49, -49, 119, -119, 49},
      {25, -71, 106, -126, 126, -106, 71, -25},
  };
  int32_t round = 1 << (shift - 1);
  for (int x = 0; x < 8; ++x) {
    int64_t sum = 0;
    for (int u = 0; u < 8; ++u) {
      int64_t v = in[u * in_stride];
      if (v != 0) {
        int64_t cu = (u == 0) ? 91 : 128;
        sum += cu * v * k_cos[u][x];
      }
    }
    out[x * out_stride] = (int32_t)((sum + round) >> shift);
  }
}

static void capy_jpeg_idct(int16_t *block, uint8_t *out, int stride) {
  int32_t col_in[64];
  int32_t inter[64];
  int32_t row_out[8];
  for (int i = 0; i < 64; ++i) col_in[i] = (int32_t)block[i];
  for (int x = 0; x < 8; ++x) capy_jpeg_idct_1d(col_in + x, inter + x, 8, 8, 12);
  for (int y = 0; y < 8; ++y) {
    capy_jpeg_idct_1d(inter + y * 8, row_out, 1, 1, 18);
    for (int x = 0; x < 8; ++x) {
      int32_t val = row_out[x] + 128;
      out[y * stride + x] = (uint8_t)(val < 0 ? 0 : (val > 255 ? 255 : val));
    }
  }
}

static void jpeg_prog_skip_rst(struct capy_jpeg_ctx *ctx, int ncomp_in_scan,
                               const int *scan_comps) {
  ctx->bits = 0;
  ctx->bits_left = 0;
  while (ctx->pos + 1u < ctx->len) {
    if (ctx->data[ctx->pos] == 0xFFu &&
        ctx->data[ctx->pos + 1u] >= CAPY_JPEG_RST0 &&
        ctx->data[ctx->pos + 1u] <= CAPY_JPEG_RST7) {
      ctx->pos += 2u;
      break;
    }
    ++ctx->pos;
  }
  for (int i = 0; i < ncomp_in_scan; ++i) {
    ctx->comp[scan_comps[i]].dc_pred = 0;
  }
  ctx->eobrun = 0;
}

static int jpeg_prog_decode_dc_first(struct capy_jpeg_ctx *ctx, int ci,
                                     int16_t *blk, int al) {
  struct capy_jpeg_comp *c = &ctx->comp[ci];
  int sym = capy_jpeg_huff_decode(ctx, &ctx->dc_huff[c->dc_huff_idx]);
  if (sym < 0 || sym > 11) return -1;
  c->dc_pred += capy_jpeg_receive_extend(ctx, sym);
  blk[0] = (int16_t)(c->dc_pred * (1 << al));
  return 0;
}

static int jpeg_prog_decode_dc_refine(struct capy_jpeg_ctx *ctx, int16_t *blk,
                                      int al) {
  if (capy_jpeg_get_bits(ctx, 1)) {
    blk[0] = (int16_t)(blk[0] + (1 << al));
  }
  return 0;
}

static int jpeg_prog_decode_ac_first(struct capy_jpeg_ctx *ctx, int ci,
                                     int16_t *blk, int ss, int se, int al) {
  struct capy_jpeg_huff *ac_h = &ctx->ac_huff[ctx->comp[ci].ac_huff_idx];
  if (ctx->eobrun > 0) {
    ctx->eobrun--;
    return 0;
  }
  for (int k = ss; k <= se; ++k) {
    int sym = capy_jpeg_huff_decode(ctx, ac_h);
    int r, s;
    if (sym < 0) return -1;
    r = (sym >> 4) & 0x0F;
    s = sym & 0x0F;
    if (s == 0) {
      if (r == 15) {
        k += 15;
      } else {
        ctx->eobrun = (1 << r) + capy_jpeg_get_bits(ctx, r) - 1;
        break;
      }
    } else {
      k += r;
      if (k > se) break;
      {
        int val = capy_jpeg_receive_extend(ctx, s);
        blk[capy_jpeg_zigzag[k]] = (int16_t)(val * (1 << al));
      }
    }
  }
  return 0;
}

static int jpeg_prog_decode_ac_refine(struct capy_jpeg_ctx *ctx, int ci,
                                      int16_t *blk, int ss, int se, int al) {
  struct capy_jpeg_huff *ac_h = &ctx->ac_huff[ctx->comp[ci].ac_huff_idx];
  int p1 = 1 << al;
  int m1 = -p1;
  int k = ss;
  if (ctx->eobrun == 0) {
    for (; k <= se; ++k) {
      int sym = capy_jpeg_huff_decode(ctx, ac_h);
      int r, s, new_val = 0;
      if (sym < 0) return -1;
      r = (sym >> 4) & 0x0F;
      s = sym & 0x0F;
      if (s == 0) {
        if (r < 15) {
          ctx->eobrun = (1 << r) + capy_jpeg_get_bits(ctx, r);
          break;
        }
      } else if (s == 1) {
        new_val = capy_jpeg_get_bits(ctx, 1) ? p1 : m1;
      } else {
        return -1;
      }
      do {
        int z = capy_jpeg_zigzag[k];
        if (blk[z] != 0) {
          if (capy_jpeg_get_bits(ctx, 1)) {
            blk[z] = (int16_t)(blk[z] + (blk[z] > 0 ? p1 : m1));
          }
        } else {
          if (--r < 0) break;
        }
        ++k;
      } while (k <= se);
      if (s != 0 && k <= se) {
        blk[capy_jpeg_zigzag[k]] = (int16_t)new_val;
      }
    }
  }
  if (ctx->eobrun > 0) {
    for (; k <= se; ++k) {
      int z = capy_jpeg_zigzag[k];
      if (blk[z] != 0 && capy_jpeg_get_bits(ctx, 1)) {
        blk[z] = (int16_t)(blk[z] + (blk[z] > 0 ? p1 : m1));
      }
    }
    ctx->eobrun--;
  }
  return 0;
}

static int jpeg_prog_step_block(struct capy_jpeg_ctx *ctx, int ci,
                                int16_t *blk, int ss, int se, int ah, int al) {
  if (ss == 0) {
    if (se != 0) return -1;
    if (ah == 0) return jpeg_prog_decode_dc_first(ctx, ci, blk, al);
    return jpeg_prog_decode_dc_refine(ctx, blk, al);
  }
  if (ah == 0) return jpeg_prog_decode_ac_first(ctx, ci, blk, ss, se, al);
  return jpeg_prog_decode_ac_refine(ctx, ci, blk, ss, se, al);
}

static int capy_jpeg_parse_progressive_sos(struct capy_jpeg_ctx *ctx,
                                    int16_t **coeff_bufs,
                                    const int *block_ws,
                                    const int *block_hs) {
  int seg_len = (int)capy_jpeg_read_u16(ctx);
  int ns, ss, se, ah_al, ah, al;
  int scan_comps[CAPY_JPEG_MAX_COMPS] = {0, 0, 0, 0};
  int restart_count = 0;

  if (seg_len < 6) return -1;
  ns = capy_jpeg_read_byte(ctx);
  if (ns < 1 || ns > (int)ctx->ncomp || seg_len != 6 + ns * 2) return -1;
  for (int i = 0; i < ns; ++i) {
    int id = capy_jpeg_read_byte(ctx);
    int tbl = capy_jpeg_read_byte(ctx);
    int found = 0;
    for (int c = 0; c < (int)ctx->ncomp; ++c) {
      if (ctx->comp[c].id == id) {
        ctx->comp[c].dc_huff_idx = (uint8_t)((tbl >> 4) & 0x0F);
        ctx->comp[c].ac_huff_idx = (uint8_t)(tbl & 0x0F);
        if (ctx->comp[c].dc_huff_idx >= 4 || ctx->comp[c].ac_huff_idx >= 4)
          return -1;
        scan_comps[i] = c;
        found = 1;
        break;
      }
    }
    if (!found) return -1;
  }
  ss = capy_jpeg_read_byte(ctx);
  se = capy_jpeg_read_byte(ctx);
  ah_al = capy_jpeg_read_byte(ctx);
  ah = (ah_al >> 4) & 0x0F;
  al = ah_al & 0x0F;
  if (ss > se || se >= 64 || (ss == 0 && se != 0 && ns > 1)) {
    return -1;
  }
  if (ss > 0 && ns != 1) return -1;
  for (int i = 0; i < ns; ++i) ctx->comp[scan_comps[i]].dc_pred = 0;
  ctx->bits = 0;
  ctx->bits_left = 0;
  ctx->eof = 0;
  ctx->eobrun = 0;

  if (ns == 1) {
    int ci = scan_comps[0];
    int bw = block_ws[ci];
    int bh = block_hs[ci];
    int active_bw = (((int)ctx->width * ctx->comp[ci].h_samp + ctx->max_h - 1) /
                     ctx->max_h + 7) / 8;
    int active_bh = (((int)ctx->height * ctx->comp[ci].v_samp + ctx->max_v - 1) /
                     ctx->max_v + 7) / 8;
    for (int by = 0; by < active_bh; ++by) {
      for (int bx = 0; bx < active_bw; ++bx) {
        if (ctx->restart_interval > 0 &&
            restart_count == (int)ctx->restart_interval) {
          jpeg_prog_skip_rst(ctx, ns, scan_comps);
          restart_count = 0;
        }
        if (by < bh && bx < bw) {
          int16_t *blk = coeff_bufs[ci] + ((size_t)by * (size_t)bw + (size_t)bx) * 64u;
          if (jpeg_prog_step_block(ctx, ci, blk, ss, se, ah, al) != 0) return -1;
        }
        ++restart_count;
        if (ctx->eof) return 0;
      }
    }
  } else {
    int mcu_w = ctx->max_h * 8;
    int mcu_h = ctx->max_v * 8;
    int mcus_x = ((int)ctx->width + mcu_w - 1) / mcu_w;
    int mcus_y = ((int)ctx->height + mcu_h - 1) / mcu_h;
    for (int my = 0; my < mcus_y; ++my) {
      for (int mx = 0; mx < mcus_x; ++mx) {
        if (ctx->restart_interval > 0 &&
            restart_count == (int)ctx->restart_interval) {
          jpeg_prog_skip_rst(ctx, ns, scan_comps);
          restart_count = 0;
        }
        for (int i = 0; i < ns; ++i) {
          int ci = scan_comps[i];
          int hs = ctx->comp[ci].h_samp;
          int vs = ctx->comp[ci].v_samp;
          int bw = block_ws[ci];
          for (int dv = 0; dv < vs; ++dv) {
            for (int dh = 0; dh < hs; ++dh) {
              int bx = mx * hs + dh;
              int by = my * vs + dv;
              int16_t *blk = coeff_bufs[ci] + ((size_t)by * (size_t)bw + (size_t)bx) * 64u;
              if (jpeg_prog_step_block(ctx, ci, blk, ss, se, ah, al) != 0)
                return -1;
            }
          }
        }
        ++restart_count;
        if (ctx->eof) return 0;
      }
    }
  }
  return 0;
}

static void capy_jpeg_finish_progressive(struct capy_jpeg_ctx *ctx,
                                  int16_t **coeff_bufs, const int *block_ws,
                                  uint8_t **planes, const int *plane_ws) {
  for (int ci = 0; ci < (int)ctx->ncomp; ++ci) {
    int bw = block_ws[ci];
    int pw = plane_ws[ci];
    int16_t *qt = ctx->qtable[ctx->comp[ci].qtable_idx];
    int active_bw = (((int)ctx->width * ctx->comp[ci].h_samp + ctx->max_h - 1) /
                     ctx->max_h + 7) / 8;
    int active_bh = (((int)ctx->height * ctx->comp[ci].v_samp + ctx->max_v - 1) /
                     ctx->max_v + 7) / 8;
    for (int by = 0; by < active_bh; ++by) {
      for (int bx = 0; bx < active_bw; ++bx) {
        int16_t *blk = coeff_bufs[ci] + ((size_t)by * (size_t)bw + (size_t)bx) * 64u;
        int16_t dq[64];
        uint8_t tmp[64];
        int px = bx * 8, py = by * 8;
        for (int k = 0; k < 64; ++k) dq[k] = (int16_t)(blk[k] * qt[k]);
        capy_jpeg_idct(dq, tmp, 8);
        for (int r = 0; r < 8 && py + r < (int)ctx->height; ++r) {
          for (int c = 0; c < 8 && px + c < pw; ++c) {
            planes[ci][(py + r) * pw + px + c] = tmp[r * 8 + c];
          }
        }
      }
    }
  }
}

static int capy_jpeg_decode_block(struct capy_jpeg_ctx *ctx, int comp_idx,
                                  uint8_t *plane, int plane_w, int bx,
                                  int by) {
  struct capy_jpeg_comp *c = &ctx->comp[comp_idx];
  struct capy_jpeg_huff *dc_h = &ctx->dc_huff[c->dc_huff_idx];
  struct capy_jpeg_huff *ac_h = &ctx->ac_huff[c->ac_huff_idx];
  int16_t *qt = ctx->qtable[c->qtable_idx];
  int16_t block[64];
  int dc_sym, k = 1, px = bx * 8, py = by * 8;
  uint8_t tmp[64];

  capy_jpeg_zero(block, sizeof(block));
  dc_sym = capy_jpeg_huff_decode(ctx, dc_h);
  if (dc_sym < 0 || dc_sym > 11) return -1;
  c->dc_pred += capy_jpeg_receive_extend(ctx, dc_sym);
  block[0] = (int16_t)(c->dc_pred * qt[0]);

  while (k < 64) {
    int ac_sym = capy_jpeg_huff_decode(ctx, ac_h);
    int run, mag;
    if (ac_sym < 0) return -1;
    if (ac_sym == 0x00) break;
    run = (ac_sym >> 4) & 0x0F;
    mag = ac_sym & 0x0F;
    if (mag == 0) {
      if (run == 15) { k += 16; continue; }
      break;
    }
    k += run;
    if (k >= 64) break;
    {
      int val = capy_jpeg_receive_extend(ctx, mag);
      block[capy_jpeg_zigzag[k]] = (int16_t)(val * qt[capy_jpeg_zigzag[k]]);
    }
    ++k;
  }
  if (px >= (int)ctx->width || py >= (int)ctx->height) return 0;
  capy_jpeg_idct(block, tmp, 8);
  for (int row = 0; row < 8 && py + row < (int)ctx->height; ++row) {
    for (int col = 0; col < 8 && px + col < plane_w; ++col) {
      plane[(py + row) * plane_w + px + col] = tmp[row * 8 + col];
    }
  }
  return 0;
}

static int capy_jpeg_parse_dqt(struct capy_jpeg_ctx *ctx, int seg_len) {
  int remaining = seg_len - 2;
  while (remaining >= 65) {
    int info = capy_jpeg_read_byte(ctx);
    int prec = (info >> 4) & 0x0F, tbl = info & 0x0F;
    --remaining;
    if (tbl >= 4) return -1;
    if (prec == 0) {
      if (remaining < 64) return -1;
      for (int i = 0; i < 64; ++i)
        ctx->qtable[tbl][i] = (int16_t)capy_jpeg_read_byte(ctx);
      remaining -= 64;
    } else if (prec == 1) {
      if (remaining < 128) return -1;
      for (int i = 0; i < 64; ++i) {
        uint16_t v = capy_jpeg_read_u16(ctx);
        ctx->qtable[tbl][i] = (int16_t)(v > 32767u ? 32767u : v);
      }
      remaining -= 128;
    } else {
      return -1;
    }
  }
  return remaining == 0 ? 0 : -1;
}

static int capy_jpeg_parse_dht(struct capy_jpeg_ctx *ctx, int seg_len) {
  int remaining = seg_len - 2;
  while (remaining > 0) {
    int info, cls, tbl, total = 0;
    struct capy_jpeg_huff *h;
    if (remaining < 17) return -1;
    info = capy_jpeg_read_byte(ctx);
    cls = (info >> 4) & 0x01;
    tbl = info & 0x0F;
    --remaining;
    if (tbl >= 4) return -1;
    h = cls ? &ctx->ac_huff[tbl] : &ctx->dc_huff[tbl];
    capy_jpeg_zero(h, sizeof(*h));
    for (int i = 1; i <= 16; ++i) {
      h->bits[i] = (uint8_t)capy_jpeg_read_byte(ctx);
      total += h->bits[i];
      --remaining;
    }
    if (total > 256 || remaining < total) return -1;
    for (int i = 0; i < total; ++i) {
      h->vals[i] = (uint8_t)capy_jpeg_read_byte(ctx);
      --remaining;
    }
    capy_jpeg_build_huff(h);
  }
  return remaining == 0 ? 0 : -1;
}

static int capy_jpeg_parse_sof(struct capy_jpeg_ctx *ctx, int seg_len,
                               int is_prog) {
  ctx->precision = (uint8_t)capy_jpeg_read_byte(ctx);
  ctx->height = capy_jpeg_read_u16(ctx);
  ctx->width = capy_jpeg_read_u16(ctx);
  ctx->ncomp = (uint8_t)capy_jpeg_read_byte(ctx);
  ctx->progressive = (uint8_t)is_prog;
  if (ctx->width > ctx->limits->max_width ||
      ctx->height > ctx->limits->max_height) {
    return -2;
  }
  if (ctx->precision != 8 || ctx->width == 0 || ctx->height == 0 ||
      (ctx->ncomp != 1 && ctx->ncomp != 3 && ctx->ncomp != 4) ||
      seg_len != 8 + (int)ctx->ncomp * 3) {
    return -1;
  }
  ctx->max_h = 0;
  ctx->max_v = 0;
  for (int i = 0; i < (int)ctx->ncomp; ++i) {
    uint8_t samp;
    ctx->comp[i].id = (uint8_t)capy_jpeg_read_byte(ctx);
    samp = (uint8_t)capy_jpeg_read_byte(ctx);
    ctx->comp[i].h_samp = (samp >> 4) & 0x0F;
    ctx->comp[i].v_samp = samp & 0x0F;
    ctx->comp[i].qtable_idx = (uint8_t)capy_jpeg_read_byte(ctx);
    ctx->comp[i].dc_pred = 0;
    if (ctx->comp[i].h_samp == 0 || ctx->comp[i].h_samp > 4 ||
        ctx->comp[i].v_samp == 0 || ctx->comp[i].v_samp > 4 ||
        ctx->comp[i].qtable_idx >= 4) {
      return -1;
    }
    if (ctx->comp[i].h_samp > ctx->max_h) ctx->max_h = ctx->comp[i].h_samp;
    if (ctx->comp[i].v_samp > ctx->max_v) ctx->max_v = ctx->comp[i].v_samp;
  }
  return 0;
}

static int capy_jpeg_parse_sos(struct capy_jpeg_ctx *ctx, uint8_t **planes,
                               int *plane_ws) {
  int seg_len = capy_jpeg_read_u16(ctx);
  int ns, mcu_w, mcu_h, mcus_x, mcus_y, restart_count = 0;
  if (seg_len < 6) return -1;
  ns = capy_jpeg_read_byte(ctx);
  if (seg_len != 6 + ns * 2 || ns != (int)ctx->ncomp) return -1;
  for (int i = 0; i < ns; ++i) {
    int id = capy_jpeg_read_byte(ctx);
    int tbl = capy_jpeg_read_byte(ctx);
    int found = 0;
    for (int c = 0; c < (int)ctx->ncomp; ++c) {
      if (ctx->comp[c].id == id) {
        ctx->comp[c].dc_huff_idx = (uint8_t)((tbl >> 4) & 0x0F);
        ctx->comp[c].ac_huff_idx = (uint8_t)(tbl & 0x0F);
        if (ctx->comp[c].dc_huff_idx >= 4 || ctx->comp[c].ac_huff_idx >= 4)
          return -1;
        found = 1;
        break;
      }
    }
    if (!found) return -1;
  }
  (void)capy_jpeg_read_byte(ctx);
  (void)capy_jpeg_read_byte(ctx);
  (void)capy_jpeg_read_byte(ctx);
  for (int c = 0; c < (int)ctx->ncomp; ++c) ctx->comp[c].dc_pred = 0;
  ctx->bits = 0;
  ctx->bits_left = 0;
  mcu_w = ctx->max_h * 8;
  mcu_h = ctx->max_v * 8;
  mcus_x = ((int)ctx->width + mcu_w - 1) / mcu_w;
  mcus_y = ((int)ctx->height + mcu_h - 1) / mcu_h;
  for (int my = 0; my < mcus_y; ++my) {
    for (int mx = 0; mx < mcus_x; ++mx) {
      if (ctx->restart_interval > 0 &&
          restart_count == (int)ctx->restart_interval) {
        ctx->bits = 0;
        ctx->bits_left = 0;
        while (ctx->pos + 1 < ctx->len) {
          if (ctx->data[ctx->pos] == 0xFFu &&
              ctx->data[ctx->pos + 1u] >= CAPY_JPEG_RST0 &&
              ctx->data[ctx->pos + 1u] <= CAPY_JPEG_RST7) {
            ctx->pos += 2u;
            break;
          }
          ++ctx->pos;
        }
        for (int c = 0; c < (int)ctx->ncomp; ++c) ctx->comp[c].dc_pred = 0;
        restart_count = 0;
      }
      for (int ci = 0; ci < (int)ctx->ncomp; ++ci) {
        int hs = ctx->comp[ci].h_samp, vs = ctx->comp[ci].v_samp;
        int pw = plane_ws[ci];
        for (int dv = 0; dv < vs; ++dv) {
          for (int dh = 0; dh < hs; ++dh) {
            if (capy_jpeg_decode_block(ctx, ci, planes[ci], pw,
                                       mx * hs + dh, my * vs + dv) != 0) {
              return -1;
            }
          }
        }
      }
      ++restart_count;
      if (ctx->eof) return 0;
    }
  }
  return 0;
}

static uint8_t capy_jpeg_clamp(int v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static uint32_t capy_jpeg_ycbcr_to_argb(uint8_t y_in, uint8_t cb_in,
                                        uint8_t cr_in) {
  int y = (int)y_in, cb = (int)cb_in - 128, cr = (int)cr_in - 128;
  uint8_t r = capy_jpeg_clamp(y + ((1436 * cr) >> 10));
  uint8_t g = capy_jpeg_clamp(y - ((352 * cb + 731 * cr) >> 10));
  uint8_t b = capy_jpeg_clamp(y + ((1815 * cb) >> 10));
  return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static int capy_jpeg_alloc_planes(struct capy_jpeg_ctx *ctx,
                                  const struct capy_image_allocator *allocator,
                                  uint8_t **planes, int *plane_ws,
                                  int16_t **coeff_bufs, int *block_ws,
                                  int *block_hs) {
  size_t temp_total = 0u;
  if (ctx->max_h == 0 || ctx->max_v == 0) return CAPY_IMAGE_ERR_CORRUPT_DATA;
  for (int c = 0; c < (int)ctx->ncomp; ++c) {
    int mcu_w = ctx->comp[c].h_samp * 8, mcu_h = ctx->comp[c].v_samp * 8;
    int sw = ((int)ctx->width * ctx->comp[c].h_samp + ctx->max_h - 1) / ctx->max_h;
    int sh = ((int)ctx->height * ctx->comp[c].v_samp + ctx->max_v - 1) / ctx->max_v;
    int pw = (sw + mcu_w - 1) / mcu_w * mcu_w;
    int ph = (sh + mcu_h - 1) / mcu_h * mcu_h;
    size_t bytes = (size_t)pw * (size_t)ph;
    if (pw <= 0 || ph <= 0 || bytes / (size_t)pw != (size_t)ph)
      return CAPY_IMAGE_ERR_CORRUPT_DATA;
    temp_total += bytes;
    if (temp_total > ctx->limits->max_temporary_bytes)
      return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
    plane_ws[c] = pw;
    block_ws[c] = pw / 8;
    block_hs[c] = ph / 8;
    planes[c] = (uint8_t *)allocator->alloc(bytes, allocator->user_data);
    if (!planes[c]) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
    capy_jpeg_zero(planes[c], bytes);
    if (ctx->progressive) {
      size_t cbytes = (size_t)block_ws[c] * (size_t)block_hs[c] * 64u * sizeof(int16_t);
      if (cbytes > ctx->limits->max_temporary_bytes - temp_total)
        return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
      temp_total += cbytes;
      coeff_bufs[c] = (int16_t *)allocator->alloc(cbytes, allocator->user_data);
      if (!coeff_bufs[c]) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
      capy_jpeg_zero(coeff_bufs[c], cbytes);
    }
  }
  return CAPY_IMAGE_OK;
}

static void capy_jpeg_assemble(struct capy_jpeg_ctx *ctx, uint8_t **planes,
                               const int *plane_ws, uint32_t *pixels) {
  for (uint32_t py = 0; py < ctx->height; ++py) {
    for (uint32_t px = 0; px < ctx->width; ++px) {
      if (ctx->ncomp == 1u) {
        uint8_t y = planes[0][py * (uint32_t)plane_ws[0] + px];
        pixels[py * ctx->width + px] =
            0xFF000000u | ((uint32_t)y << 16) | ((uint32_t)y << 8) | y;
      } else {
        uint8_t s[4] = {0u, 0u, 0u, 255u};
        for (int c = 0; c < (int)ctx->ncomp; ++c) {
          uint32_t cx = px * (uint32_t)ctx->comp[c].h_samp / (uint32_t)ctx->max_h;
          uint32_t cy = py * (uint32_t)ctx->comp[c].v_samp / (uint32_t)ctx->max_v;
          s[c] = planes[c][cy * (uint32_t)plane_ws[c] + cx];
        }
        if (ctx->ncomp == 3u) {
          pixels[py * ctx->width + px] = capy_jpeg_ycbcr_to_argb(s[0], s[1], s[2]);
        } else {
          uint8_t c_val = s[0], m_val = s[1], y_val = s[2], k_val = s[3];
          if (ctx->has_adobe && ctx->adobe_transform == 2u) {
            uint32_t rgb = capy_jpeg_ycbcr_to_argb(s[0], s[1], s[2]);
            c_val = (uint8_t)(255u - ((rgb >> 16) & 0xFFu));
            m_val = (uint8_t)(255u - ((rgb >> 8) & 0xFFu));
            y_val = (uint8_t)(255u - (rgb & 0xFFu));
          }
          uint32_t r = ((uint32_t)c_val * (uint32_t)k_val + 127u) / 255u;
          uint32_t g = ((uint32_t)m_val * (uint32_t)k_val + 127u) / 255u;
          uint32_t b = ((uint32_t)y_val * (uint32_t)k_val + 127u) / 255u;
          pixels[py * ctx->width + px] =
              0xFF000000u | (r << 16) | (g << 8) | b;
        }
      }
    }
  }
}

int capy_jpeg_decode_memory_limited(const uint8_t *data, size_t size,
                                    const struct capy_image_allocator *allocator,
                                    const struct capy_image_limits *limits,
                                    struct capy_image_rgba32 *out) {
  struct capy_jpeg_ctx ctx;
  struct capy_image_limits eff;
  uint8_t *planes[CAPY_JPEG_MAX_COMPS] = {0, 0, 0, 0};
  int16_t *coeff_bufs[CAPY_JPEG_MAX_COMPS] = {0, 0, 0, 0};
  int plane_ws[CAPY_JPEG_MAX_COMPS] = {0, 0, 0, 0};
  int block_ws[CAPY_JPEG_MAX_COMPS] = {0, 0, 0, 0};
  int block_hs[CAPY_JPEG_MAX_COMPS] = {0, 0, 0, 0};
  uint32_t *pixels = 0;
  int got_sof = 0, got_sos = 0, ok = 0, result = CAPY_IMAGE_ERR_CORRUPT_DATA;

  if (!out) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  capy_jpeg_rgba32_reset(out);
  if (!data || !allocator || !allocator->alloc || !allocator->free)
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  eff = limits ? *limits : (capy_image_default_limits(&eff), eff);
  if (size < 2u) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
  capy_jpeg_zero(&ctx, sizeof(ctx));
  ctx.data = data;
  ctx.len = size;
  ctx.limits = &eff;
  if (data[0] != 0xFFu || data[1] != CAPY_JPEG_SOI)
    return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  ctx.pos = 2u;

  while (ctx.pos + 1u < ctx.len && !ctx.eof) {
    uint8_t marker;
    if (ctx.data[ctx.pos] != 0xFFu) { ++ctx.pos; continue; }
    while (ctx.pos < ctx.len && ctx.data[ctx.pos] == 0xFFu) ++ctx.pos;
    if (ctx.pos >= ctx.len) break;
    marker = ctx.data[ctx.pos++];
    if (marker == 0x00u || (marker >= CAPY_JPEG_RST0 && marker <= CAPY_JPEG_RST7))
      continue;
    if (marker == CAPY_JPEG_EOI) break;
    if (marker == CAPY_JPEG_SOI) continue;
    if (marker == CAPY_JPEG_SOF0 || marker == CAPY_JPEG_SOF1 ||
        marker == CAPY_JPEG_SOF2) {
      int seg_len = (int)capy_jpeg_read_u16(&ctx);
      if (got_sof) { result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done; }
      if (!capy_jpeg_segment_available(&ctx, seg_len)) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      int sr = capy_jpeg_parse_sof(&ctx, seg_len, marker == CAPY_JPEG_SOF2);
      if (sr == -2) { result = CAPY_IMAGE_ERR_RESOURCE_LIMIT; goto done; }
      if (sr != 0) { result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done; }
      got_sof = 1;
      result = capy_jpeg_alloc_planes(&ctx, allocator, planes, plane_ws,
                                      coeff_bufs, block_ws, block_hs);
      if (result != CAPY_IMAGE_OK) goto done;
    } else if (marker == CAPY_JPEG_DQT) {
      int seg_len = (int)capy_jpeg_read_u16(&ctx);
      if (!capy_jpeg_segment_available(&ctx, seg_len)) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      if (capy_jpeg_parse_dqt(&ctx, seg_len) != 0) {
        result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done;
      }
    } else if (marker == CAPY_JPEG_DHT) {
      int seg_len = (int)capy_jpeg_read_u16(&ctx);
      if (!capy_jpeg_segment_available(&ctx, seg_len)) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      if (capy_jpeg_parse_dht(&ctx, seg_len) != 0) {
        result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done;
      }
    } else if (marker == CAPY_JPEG_DRI) {
      int seg_len = (int)capy_jpeg_read_u16(&ctx);
      if (!capy_jpeg_segment_available(&ctx, seg_len)) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      if (seg_len != 4) { result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done; }
      ctx.restart_interval = capy_jpeg_read_u16(&ctx);
    } else if (marker == CAPY_JPEG_SOS) {
      int seg_len;
      if (ctx.pos + 2u > ctx.len) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      seg_len = ((int)ctx.data[ctx.pos] << 8) | (int)ctx.data[ctx.pos + 1u];
      if (!got_sof || seg_len < 2) {
        result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done;
      }
      if ((size_t)seg_len > ctx.len - ctx.pos) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      if (ctx.progressive) {
        if (capy_jpeg_parse_progressive_sos(&ctx, coeff_bufs, block_ws,
                                            block_hs) != 0) {
          result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done;
        }
        got_sos = 1;
        ctx.eof = 0;
      } else {
        if (capy_jpeg_parse_sos(&ctx, planes, plane_ws) != 0) {
          result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done;
        }
        got_sos = 1;
        break;
      }
    } else if (marker >= 0xC0u && marker <= 0xCFu) {
      result = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
      goto done;
    } else if ((marker >= CAPY_JPEG_APP0 && marker <= CAPY_JPEG_APP15) ||
               marker == CAPY_JPEG_COM) {
      int seg_len = (int)capy_jpeg_read_u16(&ctx);
      if (!capy_jpeg_segment_available(&ctx, seg_len)) {
        result = CAPY_IMAGE_ERR_TRUNCATED_DATA; goto done;
      }
      if (marker == CAPY_JPEG_APP14 && seg_len >= 14 &&
          ctx.data[ctx.pos] == 'A' && ctx.data[ctx.pos + 1u] == 'd' &&
          ctx.data[ctx.pos + 2u] == 'o' && ctx.data[ctx.pos + 3u] == 'b' &&
          ctx.data[ctx.pos + 4u] == 'e') {
        ctx.has_adobe = 1u;
        ctx.adobe_transform = ctx.data[ctx.pos + 11u];
      }
      ctx.pos += (size_t)(seg_len - 2);
    } else {
      result = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
      goto done;
    }
  }

  if (!got_sof || !got_sos || !planes[0]) {
    result = CAPY_IMAGE_ERR_CORRUPT_DATA;
    goto done;
  }
  if (ctx.progressive) {
    capy_jpeg_finish_progressive(&ctx, coeff_bufs, block_ws, planes, plane_ws);
  }
  {
    size_t out_bytes = (size_t)ctx.width * (size_t)ctx.height * sizeof(uint32_t);
    if (out_bytes / sizeof(uint32_t) / (size_t)ctx.width != (size_t)ctx.height ||
        out_bytes > eff.max_output_bytes) {
      result = CAPY_IMAGE_ERR_RESOURCE_LIMIT;
      goto done;
    }
    pixels = (uint32_t *)allocator->alloc(out_bytes, allocator->user_data);
  }
  if (!pixels) { result = CAPY_IMAGE_ERR_OUT_OF_MEMORY; goto done; }
  capy_jpeg_assemble(&ctx, planes, plane_ws, pixels);
  out->width = ctx.width;
  out->height = ctx.height;
  out->pixels = pixels;
  out->allocator = *allocator;
  pixels = 0;
  ok = 1;

done:
  for (int c = 0; c < CAPY_JPEG_MAX_COMPS; ++c) {
    capy_jpeg_free_temp(allocator, planes[c]);
    capy_jpeg_free_temp(allocator, coeff_bufs[c]);
  }
  capy_jpeg_free_temp(allocator, pixels);
  if (!ok) capy_jpeg_rgba32_reset(out);
  return ok ? CAPY_IMAGE_OK : result;
}

int capy_jpeg_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_image_allocator *allocator,
                            struct capy_image_rgba32 *out) {
  struct capy_image_limits limits;
  capy_image_default_limits(&limits);
  return capy_jpeg_decode_memory_limited(data, size, allocator, &limits, out);
}

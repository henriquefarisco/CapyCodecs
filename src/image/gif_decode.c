#include "capy_image.h"

#define GIF_LZW_MAX 4096u

struct gif_lzw_tmp {
  uint16_t prefix[GIF_LZW_MAX];
  uint8_t suffix[GIF_LZW_MAX];
  uint8_t stack[GIF_LZW_MAX];
};

static uint16_t gif_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void gif_reset_out(struct capy_image_rgba32 *out) {
  if (!out) return;
  out->width = 0u;
  out->height = 0u;
  out->pixels = 0;
  out->allocator.alloc = 0;
  out->allocator.free = 0;
  out->allocator.user_data = 0;
}

static int gif_skip_subblocks(const uint8_t *data, size_t size, size_t *pos) {
  while (*pos < size) {
    uint8_t n = data[(*pos)++];
    if (n == 0u) return CAPY_IMAGE_OK;
    if ((size_t)n > size - *pos) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
    *pos += (size_t)n;
  }
  return CAPY_IMAGE_ERR_TRUNCATED_DATA;
}

static uint32_t gif_palette_argb(const uint8_t *pal, uint32_t count,
                                 uint32_t idx) {
  if (!pal || idx >= count) return 0xFF000000u;
  return 0xFF000000u | ((uint32_t)pal[idx * 3u] << 16) |
         ((uint32_t)pal[idx * 3u + 1u] << 8) | (uint32_t)pal[idx * 3u + 2u];
}

struct gif_bits {
  const uint8_t *data;
  size_t size;
  size_t pos;
  uint8_t block_rem;
  uint32_t bit_buf;
  uint32_t bit_cnt;
  int ended;
};

static int gif_next_code(struct gif_bits *bs, uint32_t width, uint32_t *out) {
  while (bs->bit_cnt < width) {
    if (bs->block_rem == 0u) {
      if (bs->ended || bs->pos >= bs->size) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
      bs->block_rem = bs->data[bs->pos++];
      if (bs->block_rem == 0u) {
        bs->ended = 1;
        return CAPY_IMAGE_ERR_TRUNCATED_DATA;
      }
    }
    if (bs->pos >= bs->size) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
    bs->bit_buf |= (uint32_t)bs->data[bs->pos++] << bs->bit_cnt;
    bs->bit_cnt += 8u;
    bs->block_rem--;
  }
  *out = bs->bit_buf & ((1u << width) - 1u);
  bs->bit_buf >>= width;
  bs->bit_cnt -= width;
  return CAPY_IMAGE_OK;
}

static uint32_t gif_interlace_row(uint32_t seq, uint32_t h) {
  static const uint32_t start[4] = {0u, 4u, 2u, 1u};
  static const uint32_t step[4] = {8u, 8u, 4u, 2u};
  uint32_t y = 0u;
  uint32_t p;
  for (p = 0u; p < 4u; ++p) {
    uint32_t rows = (h > start[p]) ? ((h - 1u - start[p]) / step[p] + 1u) : 0u;
    if (seq < rows) {
      y = start[p] + seq * step[p];
      return y;
    }
    seq -= rows;
  }
  return h;
}

static int gif_decode_image_lzw(struct gif_bits *bs, uint8_t min_cs,
                                uint32_t canvas_w, uint32_t canvas_h,
                                uint32_t left, uint32_t top, uint32_t iw,
                                uint32_t ih, int interlace,
                                const uint8_t *pal, uint32_t pal_cnt,
                                int has_trans, uint8_t trans_idx,
                                struct gif_lzw_tmp *tmp, uint32_t *pixels) {
  uint32_t clear_code = 1u << min_cs;
  uint32_t eoi_code = clear_code + 1u;
  uint32_t next_code = eoi_code + 1u;
  uint32_t cs = (uint32_t)min_cs + 1u;
  uint32_t old_code = GIF_LZW_MAX;
  uint32_t first_char = 0u;
  uint64_t total_px = (uint64_t)iw * (uint64_t)ih;
  uint64_t px_i = 0u;
  uint32_t i;

  for (i = 0u; i < clear_code; ++i) {
    tmp->prefix[i] = GIF_LZW_MAX;
    tmp->suffix[i] = (uint8_t)i;
  }

  while (px_i < total_px) {
    uint32_t code = 0u;
    uint32_t in_code;
    uint32_t cur;
    uint32_t sp = 0u;
    int rc = gif_next_code(bs, cs, &code);
    if (rc != CAPY_IMAGE_OK) return rc;
    if (code == eoi_code) break;
    if (code == clear_code) {
      cs = (uint32_t)min_cs + 1u;
      next_code = eoi_code + 1u;
      old_code = GIF_LZW_MAX;
      continue;
    }
    if (code > next_code || (code == next_code && old_code == GIF_LZW_MAX)) {
      return CAPY_IMAGE_ERR_CORRUPT_DATA;
    }
    in_code = code;
    cur = code;
    if (cur == next_code) {
      tmp->stack[sp++] = (uint8_t)first_char;
      cur = old_code;
    }
    while (cur >= clear_code) {
      if (cur >= GIF_LZW_MAX || sp >= GIF_LZW_MAX) {
        return CAPY_IMAGE_ERR_CORRUPT_DATA;
      }
      tmp->stack[sp++] = tmp->suffix[cur];
      cur = tmp->prefix[cur];
    }
    if (sp >= GIF_LZW_MAX) return CAPY_IMAGE_ERR_CORRUPT_DATA;
    first_char = cur;
    tmp->stack[sp++] = (uint8_t)first_char;

    if (old_code != GIF_LZW_MAX && next_code < GIF_LZW_MAX) {
      tmp->prefix[next_code] = (uint16_t)old_code;
      tmp->suffix[next_code] = (uint8_t)first_char;
      next_code++;
      if (next_code == (1u << cs) && cs < 12u) cs++;
    }
    old_code = in_code;

    while (sp > 0u && px_i < total_px) {
      uint8_t cidx = tmp->stack[--sp];
      uint32_t lx = (uint32_t)(px_i % iw);
      uint32_t ly_raw = (uint32_t)(px_i / iw);
      uint32_t ly = interlace ? gif_interlace_row(ly_raw, ih) : ly_raw;
      uint32_t cx = left + lx;
      uint32_t cy = top + ly;
      if (cx < canvas_w && cy < canvas_h && (!has_trans || cidx != trans_idx)) {
        pixels[(size_t)cy * canvas_w + cx] =
            gif_palette_argb(pal, pal_cnt, cidx);
      }
      px_i++;
    }
  }
  return CAPY_IMAGE_OK;
}

int capy_gif_decode_memory_limited(const uint8_t *data, size_t size,
                                   const struct capy_image_allocator *allocator,
                                   const struct capy_image_limits *limits,
                                   struct capy_image_rgba32 *out) {
  struct capy_image_limits def_limits;
  const struct capy_image_limits *lim;
  uint32_t width, height;
  uint8_t gflags, bg_idx;
  const uint8_t *gct = 0;
  uint32_t gct_cnt = 0u;
  size_t pos = 13u;
  int has_trans = 0;
  uint8_t trans_idx = 0u;
  size_t out_bytes;
  uint32_t *pixels = 0;
  struct gif_lzw_tmp *tmp = 0;

  gif_reset_out(out);
  if (!data || !allocator || !allocator->alloc || !out) {
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  }
  capy_image_default_limits(&def_limits);
  lim = limits ? limits : &def_limits;
  if (lim->max_width == 0u || lim->max_height == 0u ||
      lim->max_output_bytes == 0u) {
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  }
  if (size < 13u) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
  if (!(data[0] == 'G' && data[1] == 'I' && data[2] == 'F' && data[3] == '8' &&
        (data[4] == '7' || data[4] == '9') && data[5] == 'a')) {
    return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  }
  width = gif_u16le(data + 6u);
  height = gif_u16le(data + 8u);
  gflags = data[10];
  bg_idx = data[11];
  if (width == 0u || height == 0u) return CAPY_IMAGE_ERR_CORRUPT_DATA;
  if (width > lim->max_width || height > lim->max_height) {
    return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  }
  if ((uint64_t)width * height > SIZE_MAX / sizeof(uint32_t)) {
    return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  }
  out_bytes = (size_t)width * (size_t)height * sizeof(uint32_t);
  if (out_bytes > lim->max_output_bytes ||
      sizeof(*tmp) > lim->max_temporary_bytes) {
    return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  }
  if (gflags & 0x80u) {
    gct_cnt = 1u << ((gflags & 0x07u) + 1u);
    if ((size_t)gct_cnt * 3u > size - pos) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
    gct = data + pos;
    pos += (size_t)gct_cnt * 3u;
  }

  while (pos < size) {
    uint8_t tag = data[pos++];
    if (tag == 0x3Bu) return CAPY_IMAGE_ERR_CORRUPT_DATA;
    if (tag == 0x21u) {
      uint8_t label;
      if (pos >= size) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
      label = data[pos++];
      if (label == 0xF9u) {
        if (pos + 6u > size) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
        if (data[pos] == 4u) {
          has_trans = (data[pos + 1u] & 0x01u) ? 1 : 0;
          trans_idx = data[pos + 4u];
        }
      }
      if (gif_skip_subblocks(data, size, &pos) != CAPY_IMAGE_OK) {
        return CAPY_IMAGE_ERR_TRUNCATED_DATA;
      }
      continue;
    }
    if (tag == 0x2Cu) {
      uint32_t ileft, itop, iw, ih, lct_cnt = 0u;
      uint8_t lflags, min_cs;
      const uint8_t *lct = 0;
      const uint8_t *pal;
      uint32_t pal_cnt;
      struct gif_bits bs;
      int rc;

      if (pos + 10u > size) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
      ileft = gif_u16le(data + pos);
      itop = gif_u16le(data + pos + 2u);
      iw = gif_u16le(data + pos + 4u);
      ih = gif_u16le(data + pos + 6u);
      lflags = data[pos + 8u];
      pos += 9u;
      if (iw == 0u || ih == 0u) return CAPY_IMAGE_ERR_CORRUPT_DATA;
      if (lflags & 0x80u) {
        lct_cnt = 1u << ((lflags & 0x07u) + 1u);
        if ((size_t)lct_cnt * 3u > size - pos) {
          return CAPY_IMAGE_ERR_TRUNCATED_DATA;
        }
        lct = data + pos;
        pos += (size_t)lct_cnt * 3u;
      }
      if (pos >= size) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
      min_cs = data[pos++];
      if (min_cs < 2u || min_cs > 8u) return CAPY_IMAGE_ERR_CORRUPT_DATA;

      pixels = (uint32_t *)allocator->alloc(out_bytes, allocator->user_data);
      if (!pixels) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
      tmp = (struct gif_lzw_tmp *)allocator->alloc(sizeof(*tmp),
                                                   allocator->user_data);
      if (!tmp) {
        if (allocator->free) allocator->free(pixels, allocator->user_data);
        return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
      }
      {
        uint32_t fill = (has_trans && gct) ? 0x00000000u
                        : (gct ? gif_palette_argb(gct, gct_cnt, bg_idx)
                               : 0xFF000000u);
        size_t cnt = (size_t)width * (size_t)height;
        size_t px_k;
        for (px_k = 0u; px_k < cnt; ++px_k) pixels[px_k] = fill;
      }
      pal = lct ? lct : gct;
      pal_cnt = lct ? lct_cnt : gct_cnt;
      bs.data = data;
      bs.size = size;
      bs.pos = pos;
      bs.block_rem = 0u;
      bs.bit_buf = 0u;
      bs.bit_cnt = 0u;
      bs.ended = 0;

      rc = gif_decode_image_lzw(&bs, min_cs, width, height, ileft, itop, iw, ih,
                                (lflags & 0x40u) ? 1 : 0, pal, pal_cnt,
                                has_trans, trans_idx, tmp, pixels);
      if (allocator->free) allocator->free(tmp, allocator->user_data);
      if (rc != CAPY_IMAGE_OK) {
        if (allocator->free) allocator->free(pixels, allocator->user_data);
        return rc;
      }
      out->width = width;
      out->height = height;
      out->pixels = pixels;
      out->allocator = *allocator;
      return CAPY_IMAGE_OK;
    }
    return CAPY_IMAGE_ERR_CORRUPT_DATA;
  }
  return CAPY_IMAGE_ERR_TRUNCATED_DATA;
}

int capy_gif_decode_memory(const uint8_t *data, size_t size,
                           const struct capy_image_allocator *allocator,
                           struct capy_image_rgba32 *out) {
  return capy_gif_decode_memory_limited(data, size, allocator, 0, out);
}

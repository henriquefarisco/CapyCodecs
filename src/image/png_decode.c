#include "capy_image.h"

#define CAPY_PNG_SIG_LEN 8u

static const uint8_t capy_png_sig[CAPY_PNG_SIG_LEN] = {
    0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

static uint16_t capy_png_u16be(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t capy_png_u32be(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void capy_png_zero(void *ptr, size_t len) {
  uint8_t *p = (uint8_t *)ptr;
  while (len--) *p++ = 0;
}

static void capy_png_rgba32_reset(struct capy_image_rgba32 *image) {
  if (!image) return;
  image->width = 0;
  image->height = 0;
  image->pixels = 0;
  image->allocator.alloc = 0;
  image->allocator.free = 0;
  image->allocator.user_data = 0;
}

static int capy_png_mem_equal(const uint8_t *a, const uint8_t *b, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    if (a[i] != b[i]) return 0;
  }
  return 1;
}

static void capy_png_copy(uint8_t *dst, const uint8_t *src, size_t len) {
  for (size_t i = 0; i < len; ++i) dst[i] = src[i];
}

static uint8_t capy_png_paeth(uint8_t a, uint8_t b, uint8_t c) {
  int p = (int)a + (int)b - (int)c;
  int pa = p - (int)a;
  int pb = p - (int)b;
  int pc = p - (int)c;
  if (pa < 0) pa = -pa;
  if (pb < 0) pb = -pb;
  if (pc < 0) pc = -pc;
  if (pa <= pb && pa <= pc) return a;
  if (pb <= pc) return b;
  return c;
}

static void capy_png_free_temp(const struct capy_image_allocator *allocator,
                               void *ptr) {
  if (allocator && allocator->free && ptr) {
    allocator->free(ptr, allocator->user_data);
  }
}

static int capy_png_idat_append(const struct capy_image_allocator *allocator,
                                uint8_t **buf, size_t *len, size_t *cap,
                                const uint8_t *chunk, size_t chunk_len,
                                size_t max_bytes) {
  if (!allocator || !allocator->alloc || !buf || !len || !cap || !chunk) {
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  }
  if (*len + chunk_len < *len || *len + chunk_len > max_bytes) {
    return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
  }
  if (*len + chunk_len > *cap) {
    size_t needed = *len + chunk_len;
    size_t new_cap = *cap ? *cap : 256u;
    uint8_t *next;
    while (new_cap < needed) {
      size_t grown = new_cap * 2u;
      if (grown <= new_cap) {
        new_cap = needed;
        break;
      }
      new_cap = grown;
    }
    if (new_cap > max_bytes) new_cap = max_bytes;
    if (new_cap < needed) return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
    next = (uint8_t *)allocator->alloc(new_cap, allocator->user_data);
    if (!next) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
    if (*buf && *len) capy_png_copy(next, *buf, *len);
    capy_png_free_temp(allocator, *buf);
    *buf = next;
    *cap = new_cap;
  }
  capy_png_copy(*buf + *len, chunk, chunk_len);
  *len += chunk_len;
  return 0;
}

static int capy_png_channels(uint8_t color_type) {
  switch (color_type) {
    case 0u: return 1;
    case 2u: return 3;
    case 3u: return 1;
    case 4u: return 2;
    case 6u: return 4;
    default: return 0;
  }
}

static int capy_png_valid_depth(uint8_t color_type, uint8_t bit_depth) {
  switch (color_type) {
    case 0u:
      return bit_depth == 1u || bit_depth == 2u || bit_depth == 4u ||
             bit_depth == 8u || bit_depth == 16u;
    case 3u:
      return bit_depth == 1u || bit_depth == 2u || bit_depth == 4u ||
             bit_depth == 8u;
    case 2u:
    case 4u:
    case 6u:
      return bit_depth == 8u || bit_depth == 16u;
    default:
      return 0;
  }
}

static int capy_png_reconstruct_row(uint8_t *recon, const uint8_t *row,
                                    const uint8_t *prev, size_t row_bytes,
                                    int filter_bpp) {
  uint8_t filter;
  const uint8_t *in;
  if (!recon || !row || filter_bpp <= 0) return -1;
  filter = row[0];
  in = row + 1;
  if (filter > 4u) return -1;
  for (size_t i = 0; i < row_bytes; ++i) {
    uint8_t a = i >= (size_t)filter_bpp ? recon[i - (size_t)filter_bpp] : 0u;
    uint8_t b = prev ? prev[i] : 0u;
    uint8_t c = (prev && i >= (size_t)filter_bpp)
                    ? prev[i - (size_t)filter_bpp]
                    : 0u;
    switch (filter) {
      case 0u: recon[i] = in[i]; break;
      case 1u: recon[i] = (uint8_t)(in[i] + a); break;
      case 2u: recon[i] = (uint8_t)(in[i] + b); break;
      case 3u: recon[i] = (uint8_t)(in[i] + ((uint8_t)(((uint16_t)a + b) >> 1))); break;
      case 4u: recon[i] = (uint8_t)(in[i] + capy_png_paeth(a, b, c)); break;
      default: return -1;
    }
  }
  return 0;
}

struct capy_png_pal_state {
  uint8_t plte[768];
  uint16_t plte_entries;
  uint8_t plte_seen;
  uint8_t trns[256];
  uint16_t trns_len;
  uint8_t trns_seen;
  uint16_t trns_gray;
  uint16_t trns_rgb[3];
};

static uint8_t capy_png_sample_sub8(const uint8_t *recon, uint32_t x,
                                    uint8_t bit_depth) {
  uint32_t ppb = 8u / (uint32_t)bit_depth;
  uint8_t byte_val = recon[x / ppb];
  uint32_t shift = (ppb - 1u - (x % ppb)) * (uint32_t)bit_depth;
  uint8_t mask = (uint8_t)((1u << bit_depth) - 1u);
  return (uint8_t)((byte_val >> shift) & mask);
}

static uint8_t capy_png_scale_gray(uint8_t v, uint8_t bit_depth) {
  switch (bit_depth) {
    case 1u: return v ? 255u : 0u;
    case 2u: return (uint8_t)(v * 85u);
    case 4u: return (uint8_t)(v * 17u);
    default: return v;
  }
}

static void capy_png_write_pixel(uint32_t *pixels, uint32_t index,
                                 const uint8_t *recon, uint32_t x,
                                 uint8_t color_type, uint8_t bit_depth,
                                 const struct capy_png_pal_state *ps) {
  uint8_t r = 0u, g = 0u, b = 0u, a = 0xFFu;
  if (color_type == 3u) {
    uint8_t idx = (bit_depth < 8u) ? capy_png_sample_sub8(recon, x, bit_depth)
                                   : recon[x];
    if (idx < ps->plte_entries) {
      r = ps->plte[(size_t)idx * 3u];
      g = ps->plte[(size_t)idx * 3u + 1u];
      b = ps->plte[(size_t)idx * 3u + 2u];
    }
    if (ps->trns_seen && idx < ps->trns_len) a = ps->trns[idx];
  } else if (color_type == 0u) {
    if (bit_depth < 8u) {
      uint8_t raw_v = capy_png_sample_sub8(recon, x, bit_depth);
      uint8_t gv = capy_png_scale_gray(raw_v, bit_depth);
      r = g = b = gv;
      if (ps->trns_seen && raw_v == ps->trns_gray) a = 0u;
    } else if (bit_depth == 8u) {
      r = g = b = recon[x];
      if (ps->trns_seen && recon[x] == ps->trns_gray) a = 0u;
    } else {
      uint16_t v16 = capy_png_u16be(recon + (size_t)x * 2u);
      r = g = b = (uint8_t)(v16 >> 8);
      if (ps->trns_seen && v16 == ps->trns_gray) a = 0u;
    }
  } else if (color_type == 2u) {
    if (bit_depth == 8u) {
      r = recon[x * 3u];
      g = recon[x * 3u + 1u];
      b = recon[x * 3u + 2u];
      if (ps->trns_seen && r == ps->trns_rgb[0] && g == ps->trns_rgb[1] &&
          b == ps->trns_rgb[2]) {
        a = 0u;
      }
    } else {
      uint16_t r16 = capy_png_u16be(recon + (size_t)x * 6u);
      uint16_t g16 = capy_png_u16be(recon + (size_t)x * 6u + 2u);
      uint16_t b16 = capy_png_u16be(recon + (size_t)x * 6u + 4u);
      r = (uint8_t)(r16 >> 8);
      g = (uint8_t)(g16 >> 8);
      b = (uint8_t)(b16 >> 8);
      if (ps->trns_seen && r16 == ps->trns_rgb[0] && g16 == ps->trns_rgb[1] &&
          b16 == ps->trns_rgb[2]) {
        a = 0u;
      }
    }
  } else if (color_type == 4u) {
    if (bit_depth == 8u) {
      r = g = b = recon[x * 2u];
      a = recon[x * 2u + 1u];
    } else {
      r = g = b = recon[x * 4u];
      a = recon[x * 4u + 2u];
    }
  } else if (color_type == 6u) {
    if (bit_depth == 8u) {
      r = recon[x * 4u];
      g = recon[x * 4u + 1u];
      b = recon[x * 4u + 2u];
      a = recon[x * 4u + 3u];
    } else {
      r = recon[x * 8u];
      g = recon[x * 8u + 2u];
      b = recon[x * 8u + 4u];
      a = recon[x * 8u + 6u];
    }
  }
  pixels[index] = ((uint32_t)a << 24) | ((uint32_t)r << 16) |
                  ((uint32_t)g << 8) | (uint32_t)b;
}

static size_t capy_png_row_bytes(uint32_t w, int channels, uint8_t bit_depth) {
  uint64_t bits = (uint64_t)w * (uint64_t)channels * (uint64_t)bit_depth;
  uint64_t bytes = (bits + 7u) >> 3;
  if (bytes > SIZE_MAX) return 0u;
  return (size_t)bytes;
}

int capy_png_decode_memory_limited(const uint8_t *data, size_t size,
                                   const struct capy_image_allocator *allocator,
                                   const struct capy_image_inflater *inflater,
                                   const struct capy_image_limits *limits,
                                   struct capy_image_rgba32 *out) {
  uint32_t width = 0u, height = 0u;
  uint8_t bit_depth = 0u, color_type = 0u, compression_method = 0u;
  uint8_t filter_method = 0u, interlace = 0u;
  int channels = 0, filter_bpp = 1;
  struct capy_png_pal_state ps;
  uint8_t *idat = 0, *raw = 0, *recon = 0, *prev_recon = 0;
  uint32_t *pixels = 0;
  size_t idat_len = 0u, idat_cap = 0u, pos = 0u;
  uint8_t ihdr_seen = 0u, idat_seen = 0u, iend_seen = 0u;
  int ok = 0, result = CAPY_IMAGE_ERR_CORRUPT_DATA;
  struct capy_image_limits eff;

  if (!out) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  capy_png_rgba32_reset(out);
  if (!data || !allocator || !allocator->alloc || !allocator->free ||
      !inflater || !inflater->inflate) {
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  }
  eff = limits ? *limits : (capy_image_default_limits(&eff), eff);
  if (size < CAPY_PNG_SIG_LEN) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
  if (!capy_png_mem_equal(data, capy_png_sig, CAPY_PNG_SIG_LEN)) {
    return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  }
  capy_png_zero(&ps, sizeof(ps));
  pos = CAPY_PNG_SIG_LEN;

  while (pos + 8u <= size) {
    uint32_t chunk_len = capy_png_u32be(data + pos);
    uint32_t chunk_type = capy_png_u32be(data + pos + 4u);
    const uint8_t *chunk_data;
    pos += 8u;
    if ((size_t)chunk_len > size - pos || 4u > size - pos - chunk_len) {
      result = CAPY_IMAGE_ERR_TRUNCATED_DATA;
      goto done;
    }
    chunk_data = data + pos;
    if (chunk_type == 0x49484452u && chunk_len == 13u) {
      if (ihdr_seen || idat_seen) { result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done; }
      width = capy_png_u32be(chunk_data);
      height = capy_png_u32be(chunk_data + 4u);
      bit_depth = chunk_data[8];
      color_type = chunk_data[9];
      compression_method = chunk_data[10];
      filter_method = chunk_data[11];
      interlace = chunk_data[12];
      ihdr_seen = 1u;
      if (width > eff.max_width || height > eff.max_height) {
        result = CAPY_IMAGE_ERR_RESOURCE_LIMIT;
        goto done;
      }
    } else if (chunk_type == 0x49444154u) {
      if (!ihdr_seen) { result = CAPY_IMAGE_ERR_CORRUPT_DATA; goto done; }
      result = capy_png_idat_append(allocator, &idat, &idat_len, &idat_cap,
                                    chunk_data, chunk_len,
                                    eff.max_temporary_bytes);
      if (result != CAPY_IMAGE_OK) goto done;
      idat_seen = 1u;
    } else if (chunk_type == 0x49454E44u) {
      iend_seen = 1u;
      break;
    } else if (chunk_type == 0x504C5445u) {
      if (!ihdr_seen || idat_seen || ps.plte_seen ||
          chunk_len == 0u || (chunk_len % 3u) != 0u || chunk_len > 768u) {
        result = CAPY_IMAGE_ERR_CORRUPT_DATA;
        goto done;
      }
      capy_png_copy(ps.plte, chunk_data, chunk_len);
      ps.plte_entries = (uint16_t)(chunk_len / 3u);
      ps.plte_seen = 1u;
    } else if (chunk_type == 0x74524E53u) {
      if (!ihdr_seen || idat_seen || ps.trns_seen) {
        result = CAPY_IMAGE_ERR_CORRUPT_DATA;
        goto done;
      }
      if (color_type == 3u) {
        if (!ps.plte_seen || chunk_len > ps.plte_entries || chunk_len > 256u) {
          result = CAPY_IMAGE_ERR_CORRUPT_DATA;
          goto done;
        }
        for (uint32_t i = 0u; i < 256u; ++i) ps.trns[i] = 0xFFu;
        capy_png_copy(ps.trns, chunk_data, chunk_len);
        ps.trns_len = (uint16_t)chunk_len;
        ps.trns_seen = 1u;
      } else if (color_type == 0u && chunk_len == 2u) {
        ps.trns_gray = capy_png_u16be(chunk_data);
        ps.trns_seen = 1u;
      } else if (color_type == 2u && chunk_len == 6u) {
        ps.trns_rgb[0] = capy_png_u16be(chunk_data);
        ps.trns_rgb[1] = capy_png_u16be(chunk_data + 2u);
        ps.trns_rgb[2] = capy_png_u16be(chunk_data + 4u);
        ps.trns_seen = 1u;
      } else {
        result = CAPY_IMAGE_ERR_CORRUPT_DATA;
        goto done;
      }
    } else if ((chunk_type & 0x20000000u) == 0u) {
      result = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
      goto done;
    }
    pos += (size_t)chunk_len + 4u;
  }

  channels = capy_png_channels(color_type);
  if (!ihdr_seen || !iend_seen || idat_len == 0u || width == 0u ||
      height == 0u) {
    result = CAPY_IMAGE_ERR_CORRUPT_DATA;
    goto done;
  }
  if (!capy_png_valid_depth(color_type, bit_depth) ||
      compression_method != 0u || filter_method != 0u ||
      (interlace != 0u && interlace != 1u) || channels == 0) {
    result = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
    goto done;
  }
  if (color_type == 3u && !ps.plte_seen) {
    result = CAPY_IMAGE_ERR_CORRUPT_DATA;
    goto done;
  }
  filter_bpp = ((int)channels * (int)bit_depth + 7) / 8;
  if (filter_bpp < 1) filter_bpp = 1;

  {
    static const uint32_t k_r0[7] = {0u, 0u, 4u, 0u, 2u, 0u, 1u};
    static const uint32_t k_ri[7] = {8u, 8u, 8u, 4u, 4u, 2u, 2u};
    static const uint32_t k_c0[7] = {0u, 4u, 0u, 2u, 0u, 1u, 0u};
    static const uint32_t k_ci[7] = {8u, 8u, 4u, 4u, 2u, 2u, 1u};
    size_t row_bytes = capy_png_row_bytes(width, channels, bit_depth);
    size_t raw_size = 0u;
    size_t out_bytes = (size_t)width * (size_t)height * sizeof(uint32_t);
    size_t inflated;
    if (row_bytes == 0u) { result = CAPY_IMAGE_ERR_RESOURCE_LIMIT; goto done; }
    if (interlace == 0u) {
      size_t stride = row_bytes + 1u;
      raw_size = stride * (size_t)height;
      if (stride <= row_bytes || raw_size / stride != (size_t)height) {
        result = CAPY_IMAGE_ERR_RESOURCE_LIMIT;
        goto done;
      }
    } else {
      for (int p = 0; p < 7; ++p) {
        uint32_t pw = (width > k_c0[p]) ? (width - k_c0[p] + k_ci[p] - 1u) / k_ci[p] : 0u;
        uint32_t ph = (height > k_r0[p]) ? (height - k_r0[p] + k_ri[p] - 1u) / k_ri[p] : 0u;
        if (pw > 0u && ph > 0u) {
          size_t prb = capy_png_row_bytes(pw, channels, bit_depth);
          size_t pstride = prb + 1u;
          size_t pbytes = pstride * (size_t)ph;
          if (prb == 0u || pstride <= prb || pbytes / pstride != (size_t)ph ||
              raw_size + pbytes < raw_size) {
            result = CAPY_IMAGE_ERR_RESOURCE_LIMIT;
            goto done;
          }
          raw_size += pbytes;
        }
      }
    }
    if (raw_size == 0u || raw_size > eff.max_temporary_bytes) {
      result = CAPY_IMAGE_ERR_RESOURCE_LIMIT;
      goto done;
    }
    if (out_bytes / sizeof(uint32_t) / (size_t)width != (size_t)height ||
        out_bytes > eff.max_output_bytes) {
      result = CAPY_IMAGE_ERR_RESOURCE_LIMIT;
      goto done;
    }
    raw = (uint8_t *)allocator->alloc(raw_size, allocator->user_data);
    recon = (uint8_t *)allocator->alloc(row_bytes, allocator->user_data);
    prev_recon = (uint8_t *)allocator->alloc(row_bytes, allocator->user_data);
    pixels = (uint32_t *)allocator->alloc(out_bytes, allocator->user_data);
    if (!raw || !recon || !prev_recon || !pixels) {
      result = CAPY_IMAGE_ERR_OUT_OF_MEMORY;
      goto done;
    }
    capy_png_zero(raw, raw_size);
    capy_png_zero(prev_recon, row_bytes);
    inflated = raw_size;
    if (inflater->inflate(raw, &inflated, idat, idat_len,
                          inflater->user_data) != 0 || inflated != raw_size) {
      result = CAPY_IMAGE_ERR_INFLATER_FAILED;
      goto done;
    }
    if (interlace == 0u) {
      size_t stride = row_bytes + 1u;
      for (uint32_t y = 0u; y < height; ++y) {
        const uint8_t *row = raw + (size_t)y * stride;
        const uint8_t *prev = y > 0u ? prev_recon : 0;
        if (capy_png_reconstruct_row(recon, row, prev, row_bytes, filter_bpp) != 0) {
          result = CAPY_IMAGE_ERR_CORRUPT_DATA;
          goto done;
        }
        for (uint32_t x = 0u; x < width; ++x) {
          capy_png_write_pixel(pixels, y * width + x, recon, x,
                               color_type, bit_depth, &ps);
        }
        capy_png_copy(prev_recon, recon, row_bytes);
      }
    } else {
      size_t raw_off = 0u;
      for (int p = 0; p < 7; ++p) {
        uint32_t pw = (width > k_c0[p]) ? (width - k_c0[p] + k_ci[p] - 1u) / k_ci[p] : 0u;
        uint32_t ph = (height > k_r0[p]) ? (height - k_r0[p] + k_ri[p] - 1u) / k_ri[p] : 0u;
        size_t prb;
        if (pw == 0u || ph == 0u) continue;
        prb = capy_png_row_bytes(pw, channels, bit_depth);
        capy_png_zero(prev_recon, prb);
        for (uint32_t y = 0u; y < ph; ++y) {
          const uint8_t *row = raw + raw_off;
          const uint8_t *prev = y > 0u ? prev_recon : 0;
          uint32_t dy = k_r0[p] + y * k_ri[p];
          if (capy_png_reconstruct_row(recon, row, prev, prb, filter_bpp) != 0) {
            result = CAPY_IMAGE_ERR_CORRUPT_DATA;
            goto done;
          }
          for (uint32_t x = 0u; x < pw; ++x) {
            uint32_t dx = k_c0[p] + x * k_ci[p];
            capy_png_write_pixel(pixels, dy * width + dx, recon, x,
                                 color_type, bit_depth, &ps);
          }
          capy_png_copy(prev_recon, recon, prb);
          raw_off += prb + 1u;
        }
      }
    }
  }

  out->width = width;
  out->height = height;
  out->pixels = pixels;
  out->allocator = *allocator;
  pixels = 0;
  ok = 1;

done:
  capy_png_free_temp(allocator, idat);
  capy_png_free_temp(allocator, raw);
  capy_png_free_temp(allocator, recon);
  capy_png_free_temp(allocator, prev_recon);
  capy_png_free_temp(allocator, pixels);
  if (!ok) capy_png_rgba32_reset(out);
  return ok ? CAPY_IMAGE_OK : result;
}

int capy_png_decode_memory(const uint8_t *data, size_t size,
                           const struct capy_image_allocator *allocator,
                           const struct capy_image_inflater *inflater,
                           struct capy_image_rgba32 *out) {
  struct capy_image_limits limits;
  capy_image_default_limits(&limits);
  return capy_png_decode_memory_limited(data, size, allocator, inflater,
                                        &limits, out);
}

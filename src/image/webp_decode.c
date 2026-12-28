/*
 * CapyCodecs freestanding WebP decoder: RIFF/WEBP, VP8X, ALPH, ANIM/ANMF, VP8L, VP8.
 */
#include "capy_image.h"
#include "internal/webp_internal.h"

static void wp_apply_alph(const uint8_t *alph, size_t alen,
                          struct capy_image_rgba32 *img,
                          const struct capy_image_allocator *al) {
  uint8_t flags, comp, filt;
  size_t total, i;
  uint8_t *plane = 0;
  uint32_t *tmp = 0;
  if (!alph || alen < 2u || !img || !img->pixels ||
      img->width == 0u || img->height == 0u ||
      (size_t)img->width > (size_t)-1 / 4u / (size_t)img->height) return;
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
    vp8l_br_init(&br, alph + 1u, alen - 1u);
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

static uint32_t wp_u24le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static int wp_decode_subchunks(const uint8_t *data, size_t size,
                               const struct capy_image_allocator *allocator,
                               const struct capy_image_limits *lim,
                               struct capy_image_rgba32 *out) {
  size_t pos = 0u;
  const uint8_t *vp8l = 0, *vp8 = 0, *alph = 0;
  size_t vp8l_len = 0u, vp8_len = 0u, alph_len = 0u;
  int rc;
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

static void wp_blend_over(uint32_t *dst, uint32_t src) {
  uint32_t sa = (src >> 24) & 0xFFu;
  if (sa == 255u) { *dst = src; return; }
  if (sa == 0u) return;
  {
    uint32_t d = *dst, da = 255u - sa;
    uint32_t r = (((src >> 16) & 0xFFu) * sa + ((d >> 16) & 0xFFu) * da + 127u) / 255u;
    uint32_t g = (((src >> 8) & 0xFFu) * sa + ((d >> 8) & 0xFFu) * da + 127u) / 255u;
    uint32_t b = ((src & 0xFFu) * sa + (d & 0xFFu) * da + 127u) / 255u;
    uint32_t oa = sa + (((d >> 24) & 0xFFu) * da + 127u) / 255u;
    *dst = (oa << 24) | (r << 16) | (g << 8) | b;
  }
}

int wp_webp_anim_info_and_frame(const uint8_t *data, size_t size,
                                uint32_t target_frame, int decode_frame,
                                const struct capy_image_allocator *allocator,
                                const struct capy_image_limits *limits,
                                struct capy_image_rgba32 *out,
                                uint32_t *out_count, uint32_t *out_delay_ms) {
  struct capy_image_limits def_lim;
  const struct capy_image_limits *lim = limits ? limits : &def_lim;
  size_t pos = 12u;
  uint32_t canvas_w = 0u, canvas_h = 0u, bg_color = 0x00000000u, count = 0u;
  uint32_t *canvas = 0;
  size_t out_bytes = 0u;
  int rc = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;

  if (out) wp_zero(out, sizeof(*out));
  if (out_count) *out_count = 0u;
  if (out_delay_ms) *out_delay_ms = 100u;
  if (!data || size < 12u) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  if (!wp_eq4(data, "RIFF") || !wp_eq4(data + 8u, "WEBP"))
    return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  if (!limits) capy_image_default_limits(&def_lim);

  while (pos + 8u <= size) {
    uint32_t csz = wp_u32le(data + pos + 4u);
    size_t pay = pos + 8u;
    size_t step = 8u + (size_t)csz + ((csz & 1u) ? 1u : 0u);
    if (csz > size - pay) return CAPY_IMAGE_ERR_TRUNCATED_DATA;
    if (wp_eq4(data + pos, "VP8X") && csz >= 10u) {
      canvas_w = 1u + wp_u24le(data + pay + 4u);
      canvas_h = 1u + wp_u24le(data + pay + 7u);
    } else if (wp_eq4(data + pos, "ANIM") && csz >= 6u) {
      bg_color = wp_u32le(data + pay);
    } else if (wp_eq4(data + pos, "ANMF") && csz >= 16u) {
      uint32_t fx = 2u * wp_u24le(data + pay);
      uint32_t fy = 2u * wp_u24le(data + pay + 3u);
      uint32_t fw = 1u + wp_u24le(data + pay + 6u);
      uint32_t fh = 1u + wp_u24le(data + pay + 9u);
      uint32_t dur = wp_u24le(data + pay + 12u);
      uint8_t flags = data[pay + 15u];
      if (decode_frame && count <= target_frame) {
        struct capy_image_rgba32 sub;
        if (!allocator || !allocator->alloc) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
        if (!canvas) {
          if (canvas_w == 0u || canvas_h == 0u) {
            if (fx > UINT32_MAX - fw || fy > UINT32_MAX - fh)
              return CAPY_IMAGE_ERR_CORRUPT_DATA;
            canvas_w = fx + fw;
            canvas_h = fy + fh;
          }
          if (canvas_w == 0u || canvas_h == 0u ||
              canvas_w > lim->max_width || canvas_h > lim->max_height)
            return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
          if ((size_t)canvas_w > (size_t)-1 / sizeof(uint32_t) / (size_t)canvas_h)
            return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
          out_bytes = (size_t)canvas_w * (size_t)canvas_h * sizeof(uint32_t);
          if (out_bytes > lim->max_output_bytes) return CAPY_IMAGE_ERR_RESOURCE_LIMIT;
          canvas = (uint32_t *)wp_alloc(allocator, out_bytes);
          if (!canvas) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;
          for (size_t i = 0u; i < (size_t)canvas_w * canvas_h; ++i) canvas[i] = bg_color;
        }
        if (csz <= 16u) { wp_free(allocator, canvas); return CAPY_IMAGE_ERR_CORRUPT_DATA; }
        rc = wp_decode_subchunks(data + pay + 16u, (size_t)csz - 16u, allocator, lim, &sub);
        if (rc != CAPY_IMAGE_OK) { wp_free(allocator, canvas); return rc; }
        if (fx < canvas_w && fy < canvas_h) {
          uint32_t my = canvas_h - fy, mx = canvas_w - fx;
          for (uint32_t y = 0u; y < sub.height && y < my; ++y) {
            for (uint32_t x = 0u; x < sub.width && x < mx; ++x) {
              uint32_t sp = sub.pixels[(size_t)y * sub.width + x];
              size_t di = (size_t)(fy + y) * canvas_w + (fx + x);
              if (flags & 0x02u) canvas[di] = sp;
              else wp_blend_over(&canvas[di], sp);
            }
          }
        }
        capy_image_rgba32_free(&sub);
        if (count == target_frame) {
          out->width = canvas_w;
          out->height = canvas_h;
          out->pixels = canvas;
          out->allocator = *allocator;
          if (out_delay_ms) *out_delay_ms = dur > 0u ? dur : 100u;
          if (out_count) *out_count = count + 1u;
          return CAPY_IMAGE_OK;
        }
        if ((flags & 0x01u) && fx < canvas_w && fy < canvas_h) {
          uint32_t my = canvas_h - fy, mx = canvas_w - fx;
          for (uint32_t y = 0u; y < fh && y < my; ++y) {
            for (uint32_t x = 0u; x < fw && x < mx; ++x) {
              canvas[(size_t)(fy + y) * canvas_w + (fx + x)] = bg_color;
            }
          }
        }
      }
      count++;
    }
    if (step == 0u || step > size - pos) break;
    pos += step;
  }
  if (canvas) wp_free(allocator, canvas);
  if (out_count) *out_count = count;
  if (count == 0u) return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  return decode_frame ? CAPY_IMAGE_ERR_CORRUPT_DATA : CAPY_IMAGE_OK;
}

int capy_webp_decode_memory_limited(const uint8_t *data, size_t size,
                                    const struct capy_image_allocator *allocator,
                                    const struct capy_image_limits *limits,
                                    struct capy_image_rgba32 *out) {
  struct capy_image_limits def_lim;
  const struct capy_image_limits *lim = limits ? limits : &def_lim;
  int rc;
  if (!out) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  wp_zero(out, sizeof(*out));
  if (!data || !allocator || !allocator->alloc || size < 12u)
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  if (!wp_eq4(data, "RIFF") || !wp_eq4(data + 8u, "WEBP"))
    return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  if (!limits) capy_image_default_limits(&def_lim);
  /* Dispatch animated VP8X directly without relying on subchunk fallback. */
  if (size >= 30u && wp_eq4(data + 12u, "VP8X") &&
      wp_u32le(data + 16u) >= 10u && (data[20u] & 0x02u) != 0u) {
    return wp_webp_anim_info_and_frame(data, size, 0u, 1, allocator, lim, out, 0, 0);
  }
  rc = wp_decode_subchunks(data + 12u, size - 12u, allocator, lim, out);
  if (rc == CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT) {
    rc = wp_webp_anim_info_and_frame(data, size, 0u, 1, allocator, lim, out, 0, 0);
  }
  return rc;
}

int capy_webp_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_image_allocator *allocator,
                            struct capy_image_rgba32 *out) {
  return capy_webp_decode_memory_limited(data, size, allocator, 0, out);
}

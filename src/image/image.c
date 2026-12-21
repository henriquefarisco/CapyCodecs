#include "capy_image.h"

static void capy_image_rgba32_reset(struct capy_image_rgba32 *image) {
  if (!image) {
    return;
  }
  image->width = 0;
  image->height = 0;
  image->pixels = 0;
  image->allocator.alloc = 0;
  image->allocator.free = 0;
  image->allocator.user_data = 0;
}

uint32_t capy_image_abi_version(void) { return CAPY_IMAGE_ABI_VERSION; }

uint32_t capy_image_codec_features(void) {
  return CAPY_IMAGE_FEATURE_BMP_DECODE | CAPY_IMAGE_FEATURE_PNG_DECODE |
         CAPY_IMAGE_FEATURE_JPEG_DECODE | CAPY_IMAGE_FEATURE_ARGB32_OUTPUT |
         CAPY_IMAGE_FEATURE_ALLOCATOR_INJECTION |
         CAPY_IMAGE_FEATURE_PNG_INFLATER_INJECTION |
         CAPY_IMAGE_FEATURE_PER_CALL_LIMITS | CAPY_IMAGE_FEATURE_DETECT |
         CAPY_IMAGE_FEATURE_GENERIC_DECODE | CAPY_IMAGE_FEATURE_METADATA |
         CAPY_IMAGE_FEATURE_QOI_DECODE | CAPY_IMAGE_FEATURE_STRERROR |
         CAPY_IMAGE_FEATURE_FORMAT_NAME | CAPY_IMAGE_FEATURE_ICO_DECODE |
         CAPY_IMAGE_FEATURE_GIF_DECODE | CAPY_IMAGE_FEATURE_WEBP_DECODE;
}

/* Short ASCII name for a detected format. All enum values listed (no
   `default:`) so a future format trips -Wswitch; the trailing return covers
   any out-of-range integer cast so the result is never NULL. */
const char *capy_image_format_name(enum capy_image_format format) {
  switch (format) {
  case CAPY_IMAGE_FORMAT_UNKNOWN:
    return "unknown";
  case CAPY_IMAGE_FORMAT_BMP:
    return "BMP";
  case CAPY_IMAGE_FORMAT_PNG:
    return "PNG";
  case CAPY_IMAGE_FORMAT_JPEG:
    return "JPEG";
  case CAPY_IMAGE_FORMAT_QOI:
    return "QOI";
  case CAPY_IMAGE_FORMAT_ICO:
    return "ICO";
  case CAPY_IMAGE_FORMAT_GIF:
    return "GIF";
  case CAPY_IMAGE_FORMAT_WEBP:
    return "WEBP";
  }
  return "unknown";
}

/* Human-readable description for each capy_image_error code. All enum values
   are listed with no `default:` so a future code trips -Wswitch; the trailing
   return covers any out-of-range integer cast so the result is never NULL. */
const char *capy_image_strerror(enum capy_image_error err) {
  switch (err) {
  case CAPY_IMAGE_OK:
    return "no error";
  case CAPY_IMAGE_ERR_INVALID_ARGUMENT:
    return "invalid argument";
  case CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT:
    return "unsupported image format";
  case CAPY_IMAGE_ERR_CORRUPT_DATA:
    return "corrupt image data";
  case CAPY_IMAGE_ERR_TRUNCATED_DATA:
    return "truncated image data";
  case CAPY_IMAGE_ERR_OUT_OF_MEMORY:
    return "out of memory";
  case CAPY_IMAGE_ERR_RESOURCE_LIMIT:
    return "image exceeds resource limit";
  case CAPY_IMAGE_ERR_INFLATER_FAILED:
    return "image inflater failed";
  }
  return "unknown image error";
}

void capy_image_default_limits(struct capy_image_limits *limits) {
  if (!limits) {
    return;
  }
  limits->max_width = CAPY_IMAGE_MAX_WIDTH;
  limits->max_height = CAPY_IMAGE_MAX_HEIGHT;
  limits->max_output_bytes = (size_t)CAPY_IMAGE_MAX_WIDTH *
                             (size_t)CAPY_IMAGE_MAX_HEIGHT *
                             sizeof(uint32_t);
  /* Worst-case temporary buffer is a PNG raw scanline pass: one filter byte
     per row plus four bytes per pixel across the maximum image. This stays at
     or above max_output_bytes so callers that decode a max-size RGBA PNG are
     not rejected by the temporary budget. */
  limits->max_temporary_bytes =
      ((size_t)CAPY_IMAGE_MAX_WIDTH * sizeof(uint32_t) + 1u) *
      (size_t)CAPY_IMAGE_MAX_HEIGHT;
}

void capy_image_rgba32_free(struct capy_image_rgba32 *image) {
  if (!image) {
    return;
  }
  if (image->pixels && image->allocator.free) {
    image->allocator.free(image->pixels, image->allocator.user_data);
  }
  capy_image_rgba32_reset(image);
}

static uint32_t capy_lerp_chan(uint32_t c00, uint32_t c10, uint32_t c01,
                               uint32_t c11, uint32_t fx, uint32_t fy) {
  uint32_t ix = 256u - fx;
  uint32_t iy = 256u - fy;
  uint32_t top = (c00 * ix + c10 * fx + 128u) >> 8;
  uint32_t bot = (c01 * ix + c11 * fx + 128u) >> 8;
  return (top * iy + bot * fy + 128u) >> 8;
}

int capy_image_scale_bilinear(const struct capy_image_rgba32 *src,
                              uint32_t dst_w, uint32_t dst_h,
                              const struct capy_image_allocator *allocator,
                              struct capy_image_rgba32 *out) {
  uint32_t *px;
  size_t out_bytes;
  if (!out) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  capy_image_rgba32_reset(out);
  if (!src || !src->pixels || src->width == 0u || src->height == 0u ||
      dst_w == 0u || dst_h == 0u || dst_w > CAPY_IMAGE_MAX_WIDTH ||
      dst_h > CAPY_IMAGE_MAX_HEIGHT || !allocator || !allocator->alloc) {
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  }
  out_bytes = (size_t)dst_w * (size_t)dst_h * sizeof(uint32_t);
  px = (uint32_t *)allocator->alloc(out_bytes, allocator->user_data);
  if (!px) return CAPY_IMAGE_ERR_OUT_OF_MEMORY;

  for (uint32_t y = 0u; y < dst_h; ++y) {
    uint64_t gy = (dst_h > 1u && src->height > 1u)
                      ? (((uint64_t)y * (uint64_t)(src->height - 1u)) << 8) /
                            (uint64_t)(dst_h - 1u)
                      : 0u;
    uint32_t y0 = (uint32_t)(gy >> 8);
    uint32_t y1 = (y0 + 1u < src->height) ? (y0 + 1u) : y0;
    uint32_t fy = (uint32_t)(gy & 0xFFu);
    for (uint32_t x = 0u; x < dst_w; ++x) {
      uint64_t gx = (dst_w > 1u && src->width > 1u)
                        ? (((uint64_t)x * (uint64_t)(src->width - 1u)) << 8) /
                              (uint64_t)(dst_w - 1u)
                        : 0u;
      uint32_t x0 = (uint32_t)(gx >> 8);
      uint32_t x1 = (x0 + 1u < src->width) ? (x0 + 1u) : x0;
      uint32_t fx = (uint32_t)(gx & 0xFFu);
      uint32_t p00 = src->pixels[(size_t)y0 * src->width + x0];
      uint32_t p10 = src->pixels[(size_t)y0 * src->width + x1];
      uint32_t p01 = src->pixels[(size_t)y1 * src->width + x0];
      uint32_t p11 = src->pixels[(size_t)y1 * src->width + x1];
      uint32_t a = capy_lerp_chan((p00 >> 24) & 0xFFu, (p10 >> 24) & 0xFFu,
                                  (p01 >> 24) & 0xFFu, (p11 >> 24) & 0xFFu,
                                  fx, fy);
      uint32_t r = capy_lerp_chan((p00 >> 16) & 0xFFu, (p10 >> 16) & 0xFFu,
                                  (p01 >> 16) & 0xFFu, (p11 >> 16) & 0xFFu,
                                  fx, fy);
      uint32_t g = capy_lerp_chan((p00 >> 8) & 0xFFu, (p10 >> 8) & 0xFFu,
                                  (p01 >> 8) & 0xFFu, (p11 >> 8) & 0xFFu,
                                  fx, fy);
      uint32_t b = capy_lerp_chan(p00 & 0xFFu, p10 & 0xFFu, p01 & 0xFFu,
                                  p11 & 0xFFu, fx, fy);
      px[(size_t)y * dst_w + x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  out->width = dst_w;
  out->height = dst_h;
  out->pixels = px;
  out->allocator = *allocator;
  return CAPY_IMAGE_OK;
}

void capy_image_blend_argb32(uint32_t *dst, uint32_t dst_w, uint32_t dst_h,
                             int32_t dst_x, int32_t dst_y,
                             const uint32_t *src, uint32_t src_w,
                             uint32_t src_h) {
  if (!dst || !src || dst_w == 0u || dst_h == 0u) return;
  for (uint32_t sy = 0u; sy < src_h; ++sy) {
    int32_t dy = dst_y + (int32_t)sy;
    if (dy < 0 || (uint32_t)dy >= dst_h) continue;
    for (uint32_t sx = 0u; sx < src_w; ++sx) {
      int32_t dx = dst_x + (int32_t)sx;
      uint32_t sp, sa;
      if (dx < 0 || (uint32_t)dx >= dst_w) continue;
      sp = src[(size_t)sy * src_w + sx];
      sa = (sp >> 24) & 0xFFu;
      if (sa == 0u) continue;
      if (sa == 255u) {
        dst[(size_t)dy * dst_w + (uint32_t)dx] = sp;
      } else {
        uint32_t dp = dst[(size_t)dy * dst_w + (uint32_t)dx];
        uint32_t da = 255u - sa;
        uint32_t r = (((sp >> 16) & 0xFFu) * sa + ((dp >> 16) & 0xFFu) * da + 127u) / 255u;
        uint32_t g = (((sp >> 8) & 0xFFu) * sa + ((dp >> 8) & 0xFFu) * da + 127u) / 255u;
        uint32_t b = ((sp & 0xFFu) * sa + (dp & 0xFFu) * da + 127u) / 255u;
        uint32_t oa = sa + (((dp >> 24) & 0xFFu) * da + 127u) / 255u;
        dst[(size_t)dy * dst_w + (uint32_t)dx] =
            (oa << 24) | (r << 16) | (g << 8) | b;
      }
    }
  }
}

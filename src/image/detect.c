#include "capy_image.h"
#include "internal/webp_internal.h"

static const uint8_t capy_detect_png_sig[8] = {
    0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

static int capy_detect_prefix_equal(const uint8_t *data, const uint8_t *prefix,
                                    size_t len) {
  for (size_t i = 0; i < len; ++i) {
    if (data[i] != prefix[i]) {
      return 0;
    }
  }
  return 1;
}

static void capy_detect_rgba32_reset(struct capy_image_rgba32 *image) {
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

int capy_image_detect_memory(const uint8_t *data, size_t size,
                             enum capy_image_format *out_format) {
  if (!data || !out_format) {
    return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  }
  *out_format = CAPY_IMAGE_FORMAT_UNKNOWN;
  if (size >= 2u && data[0] == 0x42u && data[1] == 0x4Du) {
    *out_format = CAPY_IMAGE_FORMAT_BMP;
    return CAPY_IMAGE_OK;
  }
  if (size >= sizeof(capy_detect_png_sig) &&
      capy_detect_prefix_equal(data, capy_detect_png_sig,
                               sizeof(capy_detect_png_sig))) {
    *out_format = CAPY_IMAGE_FORMAT_PNG;
    return CAPY_IMAGE_OK;
  }
  if (size >= 2u && data[0] == 0xFFu && data[1] == 0xD8u) {
    *out_format = CAPY_IMAGE_FORMAT_JPEG;
    return CAPY_IMAGE_OK;
  }
  if (size >= 4u && data[0] == 0x71u && data[1] == 0x6Fu &&
      data[2] == 0x69u && data[3] == 0x66u) {
    *out_format = CAPY_IMAGE_FORMAT_QOI;
    return CAPY_IMAGE_OK;
  }
  if (size >= 4u && data[0] == 0x00u && data[1] == 0x00u &&
      data[2] == 0x01u && data[3] == 0x00u) {
    *out_format = CAPY_IMAGE_FORMAT_ICO;
    return CAPY_IMAGE_OK;
  }
  if (size >= 6u && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' &&
      data[3] == '8' && (data[4] == '7' || data[4] == '9') &&
      data[5] == 'a') {
    *out_format = CAPY_IMAGE_FORMAT_GIF;
    return CAPY_IMAGE_OK;
  }
  if (size >= 12u && data[0] == 'R' && data[1] == 'I' && data[2] == 'F' &&
      data[3] == 'F' && data[8] == 'W' && data[9] == 'E' && data[10] == 'B' &&
      data[11] == 'P') {
    *out_format = CAPY_IMAGE_FORMAT_WEBP;
    return CAPY_IMAGE_OK;
  }
  return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
}

int capy_image_decode_memory(const uint8_t *data, size_t size,
                             const struct capy_image_allocator *allocator,
                             const struct capy_image_inflater *inflater,
                             const struct capy_image_limits *limits,
                             struct capy_image_rgba32 *out) {
  enum capy_image_format format = CAPY_IMAGE_FORMAT_UNKNOWN;
  int rc = capy_image_detect_memory(data, size, &format);
  if (rc != CAPY_IMAGE_OK) {
    capy_detect_rgba32_reset(out);
    return rc;
  }
  switch (format) {
    case CAPY_IMAGE_FORMAT_BMP:
      return capy_bmp_decode_memory_limited(data, size, allocator, limits, out);
    case CAPY_IMAGE_FORMAT_PNG:
      return capy_png_decode_memory_limited(data, size, allocator, inflater,
                                            limits, out);
    case CAPY_IMAGE_FORMAT_JPEG:
      return capy_jpeg_decode_memory_limited(data, size, allocator, limits,
                                             out);
    case CAPY_IMAGE_FORMAT_QOI:
      return capy_qoi_decode_memory_limited(data, size, allocator, limits, out);
    case CAPY_IMAGE_FORMAT_ICO:
      return capy_ico_decode_memory_limited(data, size, allocator, inflater,
                                           limits, out);
    case CAPY_IMAGE_FORMAT_GIF:
      return capy_gif_decode_memory_limited(data, size, allocator, limits, out);
    case CAPY_IMAGE_FORMAT_WEBP:
      return capy_webp_decode_memory_limited(data, size, allocator, limits, out);
    default:
      capy_detect_rgba32_reset(out);
      return CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  }
}

static uint32_t capy_gif_count_frames(const uint8_t *data, size_t size) {
  size_t pos = 13u;
  uint32_t count = 0u;
  if (size < 13u) return 0u;
  if (data[10] & 0x80u) pos += (size_t)(1u << ((data[10] & 0x07u) + 1u)) * 3u;
  while (pos < size) {
    uint8_t tag = data[pos++];
    if (tag == 0x3Bu) break;
    if (tag == 0x21u) {
      if (pos >= size) break;
      pos++;
      while (pos < size) {
        uint8_t n = data[pos++];
        if (n == 0u || (size_t)n > size - pos) break;
        pos += n;
      }
    } else if (tag == 0x2Cu) {
      if (pos + 10u > size) break;
      if (data[pos + 8u] & 0x80u) {
        size_t lct = (size_t)(1u << ((data[pos + 8u] & 0x07u) + 1u)) * 3u;
        pos += 9u;
        if (lct > size - pos) break;
        pos += lct;
      } else {
        pos += 9u;
      }
      if (pos >= size) break;
      pos++; /* LZW min code size */
      while (pos < size) {
        uint8_t n = data[pos++];
        if (n == 0u || (size_t)n > size - pos) break;
        pos += n;
      }
      count++;
    } else {
      break;
    }
  }
  return count;
}

int capy_image_anim_frame_count(const uint8_t *data, size_t size,
                                uint32_t *out_count) {
  enum capy_image_format fmt = CAPY_IMAGE_FORMAT_UNKNOWN;
  int rc;
  if (!data || !out_count) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  *out_count = 0u;
  rc = capy_image_detect_memory(data, size, &fmt);
  if (rc != CAPY_IMAGE_OK) return rc;
  if (fmt == CAPY_IMAGE_FORMAT_GIF) {
    uint32_t cnt = capy_gif_count_frames(data, size);
    if (cnt == 0u) return CAPY_IMAGE_ERR_CORRUPT_DATA;
    *out_count = cnt;
    return CAPY_IMAGE_OK;
  }
  if (fmt == CAPY_IMAGE_FORMAT_WEBP) {
    uint32_t cnt = 0u;
    if (wp_webp_anim_info_and_frame(data, size, 0u, 0, 0, 0, 0, &cnt, 0) ==
            CAPY_IMAGE_OK &&
        cnt > 0u) {
      *out_count = cnt;
      return CAPY_IMAGE_OK;
    }
    *out_count = 1u;
    return CAPY_IMAGE_OK;
  }
  *out_count = 1u;
  return CAPY_IMAGE_OK;
}

int capy_image_anim_decode_frame(const uint8_t *data, size_t size,
                                 uint32_t frame_index,
                                 const struct capy_image_allocator *allocator,
                                 const struct capy_image_inflater *inflater,
                                 const struct capy_image_limits *limits,
                                 struct capy_image_rgba32 *out,
                                 uint32_t *out_delay_ms) {
  enum capy_image_format fmt = CAPY_IMAGE_FORMAT_UNKNOWN;
  int rc;
  if (out_delay_ms) *out_delay_ms = 100u;
  if (!out) return CAPY_IMAGE_ERR_INVALID_ARGUMENT;
  capy_detect_rgba32_reset(out);
  rc = capy_image_detect_memory(data, size, &fmt);
  if (rc != CAPY_IMAGE_OK) return rc;
  if (fmt == CAPY_IMAGE_FORMAT_WEBP) {
    uint32_t cnt = 0u;
    if (wp_webp_anim_info_and_frame(data, size, 0u, 0, 0, 0, 0, &cnt, 0) ==
            CAPY_IMAGE_OK &&
        cnt > 0u) {
      return wp_webp_anim_info_and_frame(data, size, frame_index, 1, allocator,
                                         limits, out, 0, out_delay_ms);
    }
  }
  if (frame_index != 0u && fmt != CAPY_IMAGE_FORMAT_GIF) {
    return CAPY_IMAGE_ERR_CORRUPT_DATA;
  }
  if (out_delay_ms) *out_delay_ms = 0u;
  return capy_image_decode_memory(data, size, allocator, inflater, limits, out);
}

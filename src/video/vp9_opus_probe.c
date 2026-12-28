/*
 * Honest VP9 uncompressed header / superframe probe & OpusHead / TOC probe.
 * NOTE: Neither VP9 nor Opus has a verified full pure-C11 decode pipeline in
 * CapyCodecs yet; callers must keep canPlayType/isTypeSupported false (0) for
 * both codecs and treat decode attempts as CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT
 * / CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT.
 */
#include "internal/vp9_opus_probe.h"
#include "capy_video.h"

struct vp9_br {
  const uint8_t *d;
  size_t len;
  size_t bit_pos;
};

static uint32_t vp9_bits(struct vp9_br *b, unsigned n) {
  uint32_t v = 0u;
  for (unsigned i = 0u; i < n; ++i) {
    size_t bi = b->bit_pos >> 3;
    unsigned shift = 7u - (unsigned)(b->bit_pos & 7u);
    if (bi >= b->len) return 0u;
    v = (v << 1) | ((uint32_t)(b->d[bi] >> shift) & 1u);
    b->bit_pos++;
  }
  return v;
}

int vp9_probe_frame_header(const uint8_t *data, size_t len,
                           struct vp9_frame_probe *out) {
  struct vp9_br b;
  uint32_t marker, prof_lo, prof_hi;
  if (!out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out = (struct vp9_frame_probe){0};
  out->bit_depth = 8u;
  if (!data || len < 3u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  /* Check VP9 superframe footer (0xC0..0xDF with matching trailing marker). */
  if ((data[len - 1u] & 0xE0u) == 0xC0u) {
    uint8_t m = data[len - 1u];
    unsigned bytes_per_sz = ((m >> 3) & 3u) + 1u;
    unsigned nframes = (m & 7u) + 1u;
    size_t idx_len = 2u + (size_t)nframes * bytes_per_sz;
    if (idx_len <= len && data[len - idx_len] == m) {
      out->is_superframe = 1;
      out->superframe_count = nframes;
      /* Parse first sub-frame header inside the superframe. */
      size_t first_sz = 0u;
      for (unsigned k = 0u; k < bytes_per_sz; ++k)
        first_sz |= (size_t)data[len - idx_len + 1u + k] << (k * 8u);
      if (first_sz >= 3u && first_sz <= len - idx_len) len = first_sz;
    }
  }
  b.d = data; b.len = len; b.bit_pos = 0u;
  marker = vp9_bits(&b, 2u);
  if (marker != 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  prof_lo = vp9_bits(&b, 1u);
  prof_hi = vp9_bits(&b, 1u);
  out->profile = (uint8_t)((prof_hi << 1) | prof_lo);
  if (out->profile == 3u) (void)vp9_bits(&b, 1u); /* reserved zero */
  out->show_existing_frame = (int)vp9_bits(&b, 1u);
  if (out->show_existing_frame) return CAPY_VIDEO_OK;
  out->is_keyframe = (vp9_bits(&b, 1u) == 0u);
  out->show_frame = (int)vp9_bits(&b, 1u);
  out->error_resilient = (int)vp9_bits(&b, 1u);
  if (out->is_keyframe) {
    if (vp9_bits(&b, 8u) != 0x49u || vp9_bits(&b, 8u) != 0x83u ||
        vp9_bits(&b, 8u) != 0x42u)
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (out->profile >= 2u) out->bit_depth = vp9_bits(&b, 1u) ? 12u : 10u;
    out->color_space = (uint8_t)vp9_bits(&b, 3u);
    if (out->color_space != 7u) {
      out->full_range = (int)vp9_bits(&b, 1u);
      if (out->profile == 1u || out->profile == 3u) {
        (void)vp9_bits(&b, 2u); /* subsampling x/y */
        (void)vp9_bits(&b, 1u); /* reserved */
      }
    } else if (out->profile == 1u || out->profile == 3u) {
      (void)vp9_bits(&b, 1u); /* reserved */
    }
    if (b.bit_pos + 32u > b.len * 8u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    out->width = vp9_bits(&b, 16u) + 1u;
    out->height = vp9_bits(&b, 16u) + 1u;
  }
  return CAPY_VIDEO_OK;
}

static uint16_t op_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t op_u32le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int opus_probe_head(const uint8_t *data, size_t len,
                    struct opus_head_probe *out) {
  if (!out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out = (struct opus_head_probe){0};
  if (!data || len < 19u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  if (data[0] != 'O' || data[1] != 'p' || data[2] != 'u' || data[3] != 's' ||
      data[4] != 'H' || data[5] != 'e' || data[6] != 'a' || data[7] != 'd')
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->version = data[8];
  if ((out->version & 0xF0u) != 0u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  out->channels = data[9];
  if (out->channels == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->pre_skip = op_u16le(data + 10u);
  out->input_sample_rate = op_u32le(data + 12u);
  out->output_gain_q8 = (int16_t)op_u16le(data + 16u);
  out->mapping_family = data[18];
  if (out->mapping_family != 0u) {
    if (len < 21u + (size_t)out->channels) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  return CAPY_VIDEO_OK;
}

int opus_probe_packet_toc(const uint8_t *data, size_t len,
                          struct opus_packet_probe *out) {
  static const uint16_t k_silk_ms[4] = {100u, 200u, 400u, 600u}; /* x0.1 ms */
  static const uint16_t k_hyb_ms[2] = {100u, 200u};
  static const uint16_t k_celt_ms[4] = {25u, 50u, 100u, 200u};
  uint8_t toc, cfg, code;
  if (!out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out = (struct opus_packet_probe){0};
  if (!data || len == 0u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  toc = data[0];
  cfg = (uint8_t)(toc >> 3);
  code = (uint8_t)(toc & 3u);
  out->config = cfg;
  out->stereo = (toc & 4u) ? 1 : 0;
  out->code = code;
  if (cfg < 12u) {
    out->mode = OPUS_MODE_SILK;
    out->frame_duration_us = (uint32_t)k_silk_ms[cfg & 3u] * 100u;
  } else if (cfg < 16u) {
    out->mode = OPUS_MODE_HYBRID;
    out->frame_duration_us = (uint32_t)k_hyb_ms[cfg & 1u] * 100u;
  } else {
    out->mode = OPUS_MODE_CELT;
    out->frame_duration_us = (uint32_t)k_celt_ms[cfg & 3u] * 100u;
  }
  if (code == 0u) out->frame_count = 1u;
  else if (code == 1u || code == 2u) out->frame_count = 2u;
  else {
    if (len < 2u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    out->frame_count = (uint8_t)(data[1] & 0x3Fu);
    if (out->frame_count == 0u || out->frame_count > 48u)
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  return CAPY_VIDEO_OK;
}

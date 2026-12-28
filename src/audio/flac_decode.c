/*
 * src/audio/flac_decode.c — Freestanding RFC 9639 FLAC audio decoder.
 * Supports STREAMINFO, CONSTANT/VERBATIM/FIXED/LPC subframes, Rice/Rice2,
 * wasted bits, L/R/left-side/right-side/mid-side decorrelation, CRC-8/16.
 * Zero malloc, zero stdio, zero <math.h>; 64-bit accumulators prevent UB.
 */
#include "flac_decode.h"

#define FLAC_MAX_BLOCKSIZE 65535u
#define FLAC_MAX_LPC_ORDER 32u

struct flac_br {
  const uint8_t *data;
  size_t size;
  size_t byte_pos;
  uint64_t bit_buf;
  int bit_cnt;
  int err;
};

struct flac_info {
  uint16_t min_block;
  uint16_t max_block;
  uint32_t sample_rate;
  uint16_t channels;
  uint16_t bps;
  uint64_t total_samples;
};

static uint16_t flac_be16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t flac_be24(const uint8_t *p) {
  return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static int64_t flac_asr64(int64_t x, int shift) {
  if (shift <= 0) return x;
  if (shift >= 63) return x < 0 ? -1 : 0;
  if (x >= 0) return x >> shift;
  return -(int64_t)(((uint64_t)(-(x + 1))) >> shift) - 1;
}

static int64_t flac_sext64(uint64_t u, int bits) {
  uint64_t m;
  if (bits <= 0) return 0;
  if (bits >= 64) return (int64_t)u;
  m = (uint64_t)1u << (bits - 1);
  u &= (bits == 64) ? ~UINT64_C(0) : (((uint64_t)1u << bits) - 1u);
  return (int64_t)((u ^ m) - m);
}

static uint8_t flac_crc8(const uint8_t *data, size_t len) {
  uint8_t crc = 0u;
  size_t i;
  for (i = 0u; i < len; ++i) {
    int b;
    crc ^= data[i];
    for (b = 0; b < 8; ++b) {
      crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x07u) : (uint8_t)(crc << 1);
    }
  }
  return crc;
}

static uint16_t flac_crc16(const uint8_t *data, size_t len) {
  uint16_t crc = 0u;
  size_t i;
  for (i = 0u; i < len; ++i) {
    int b;
    crc ^= (uint16_t)((uint16_t)data[i] << 8);
    for (b = 0; b < 8; ++b) {
      crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

static void br_init(struct flac_br *br, const uint8_t *data, size_t size, size_t pos) {
  br->data = data;
  br->size = size;
  br->byte_pos = pos;
  br->bit_buf = 0u;
  br->bit_cnt = 0;
  br->err = 0;
}

static void br_refill(struct flac_br *br, int need) {
  while (br->bit_cnt < need && br->bit_cnt <= 56 && br->byte_pos < br->size) {
    br->bit_buf = (br->bit_buf << 8) | (uint64_t)br->data[br->byte_pos++];
    br->bit_cnt += 8;
  }
}

static uint32_t br_read_u(struct flac_br *br, int n) {
  uint64_t mask;
  if (n <= 0) return 0u;
  if (n > 32) { br->err = 1; return 0u; }
  br_refill(br, n);
  if (br->bit_cnt < n) { br->err = 1; return 0u; }
  br->bit_cnt -= n;
  mask = (n == 32) ? UINT64_C(0xFFFFFFFF) : (((uint64_t)1u << n) - 1u);
  return (uint32_t)((br->bit_buf >> br->bit_cnt) & mask);
}

static int64_t br_read_s(struct flac_br *br, int n) {
  uint64_t u;
  if (n <= 0) return 0;
  if (n > 32) {
    uint32_t hi = br_read_u(br, n - 32);
    uint32_t lo = br_read_u(br, 32);
    u = ((uint64_t)hi << 32) | (uint64_t)lo;
  } else {
    u = (uint64_t)br_read_u(br, n);
  }
  return flac_sext64(u, n);
}

static uint64_t br_read_unary(struct flac_br *br, uint64_t max_zeros) {
  uint64_t zeros = 0u;
  for (;;) {
    int shift;
    if (br->bit_cnt == 0) {
      br_refill(br, 8);
      if (br->bit_cnt == 0) { br->err = 1; return 0u; }
    }
    shift = br->bit_cnt - 1;
    if (((br->bit_buf >> shift) & 1u) != 0u) {
      br->bit_cnt--;
      return zeros;
    }
    br->bit_cnt--;
    zeros++;
    if (zeros > max_zeros) { br->err = 1; return 0u; }
  }
}

static void br_align_zero(struct flac_br *br) {
  int rem = br->bit_cnt & 7;
  if (rem > 0) {
    uint32_t pad = br_read_u(br, rem);
    if (pad != 0u) br->err = 1;
  }
}

static size_t br_aligned_pos(const struct flac_br *br) {
  return br->byte_pos - (size_t)(br->bit_cnt >> 3);
}

static int br_read_utf8_num(struct flac_br *br, uint64_t *out) {
  uint32_t b0 = br_read_u(br, 8);
  int extra = 0, i;
  uint64_t val;
  if (br->err) return 0;
  if ((b0 & 0x80u) == 0u) { *out = b0; return 1; }
  if ((b0 & 0xE0u) == 0xC0u) { val = b0 & 0x1Fu; extra = 1; }
  else if ((b0 & 0xF0u) == 0xE0u) { val = b0 & 0x0Fu; extra = 2; }
  else if ((b0 & 0xF8u) == 0xF0u) { val = b0 & 0x07u; extra = 3; }
  else if ((b0 & 0xFCu) == 0xF8u) { val = b0 & 0x03u; extra = 4; }
  else if ((b0 & 0xFEu) == 0xFCu) { val = b0 & 0x01u; extra = 5; }
  else if (b0 == 0xFEu) { val = 0u; extra = 6; }
  else return 0;
  for (i = 0; i < extra; ++i) {
    uint32_t bi = br_read_u(br, 8);
    if (br->err || (bi & 0xC0u) != 0x80u) return 0;
    val = (val << 6) | (uint64_t)(bi & 0x3Fu);
  }
  *out = val;
  return 1;
}

static int flac_parse_headers(const uint8_t *data, size_t size,
                              const struct capy_audio_limits *limits,
                              struct flac_info *info, size_t *out_audio_off) {
  size_t pos = 4u;
  int saw_streaminfo = 0;
  int is_last = 0;
  uint32_t blocks = 0u;

  if (size < 4u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (data[0] != 'f' || data[1] != 'L' || data[2] != 'a' || data[3] != 'C') {
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  }
  while (!is_last) {
    uint8_t hdr, btype;
    uint32_t blen;
    if (++blocks > limits->max_chunks) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
    if (size - pos < 4u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    hdr = data[pos];
    is_last = (hdr & 0x80u) != 0u;
    btype = hdr & 0x7Fu;
    blen = flac_be24(data + pos + 1u);
    pos += 4u;
    if (btype == 127u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    if ((size_t)blen > size - pos) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    if (!saw_streaminfo) {
      uint64_t sr, ch, bps, ts;
      if (btype != 0u || blen != 34u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      info->min_block = flac_be16(data + pos);
      info->max_block = flac_be16(data + pos + 2u);
      if (info->min_block < 16u || info->max_block < 16u ||
          info->min_block > info->max_block) {
        return CAPY_AUDIO_ERR_CORRUPT_DATA;
      }
      sr = ((uint64_t)data[pos + 10u] << 12) |
           ((uint64_t)data[pos + 11u] << 4) |
           ((uint64_t)data[pos + 12u] >> 4);
      ch = ((uint64_t)(data[pos + 12u] >> 1) & 0x07u) + 1u;
      bps = ((((uint64_t)data[pos + 12u] & 0x01u) << 4) |
             ((uint64_t)data[pos + 13u] >> 4)) + 1u;
      ts = (((uint64_t)data[pos + 13u] & 0x0Fu) << 32) |
           ((uint64_t)data[pos + 14u] << 24) |
           ((uint64_t)data[pos + 15u] << 16) |
           ((uint64_t)data[pos + 16u] << 8) |
           ((uint64_t)data[pos + 17u]);
      if (sr == 0u || ch == 0u || bps < 4u || bps > 32u) {
        return CAPY_AUDIO_ERR_CORRUPT_DATA;
      }
      if (sr > limits->max_sample_rate || ch > limits->max_channels) {
        return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
      }
      info->sample_rate = (uint32_t)sr;
      info->channels = (uint16_t)ch;
      info->bps = (uint16_t)bps;
      info->total_samples = ts;
      saw_streaminfo = 1;
    } else if (btype == 0u) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    pos += (size_t)blen;
  }
  if (!saw_streaminfo) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  *out_audio_off = pos;
  return CAPY_AUDIO_OK;
}

static void flac_fill_meta(const struct flac_info *info, uint64_t frames,
                           struct capy_audio_metadata *meta) {
  enum capy_audio_sample_format fmt;
  uint16_t out_bps, balign;
  if (info->bps <= 16u) { fmt = CAPY_AUDIO_SAMPLE_S16_LE; out_bps = 16u; }
  else if (info->bps <= 24u) { fmt = CAPY_AUDIO_SAMPLE_S24_LE_PACKED; out_bps = 24u; }
  else { fmt = CAPY_AUDIO_SAMPLE_S32_LE; out_bps = 32u; }
  balign = (uint16_t)(info->channels * (out_bps / 8u));
  meta->container = CAPY_AUDIO_CONTAINER_FLAC;
  meta->sample_format = fmt;
  meta->sample_rate = info->sample_rate;
  meta->channels = info->channels;
  meta->bits_per_sample = out_bps;
  meta->block_align = balign;
  meta->frame_count = frames;
  meta->pcm_bytes = (frames <= SIZE_MAX / balign) ? ((size_t)frames * balign) : 0u;
}

static int decode_residual(struct flac_br *br, uint32_t blocksize,
                           uint32_t pred_order, int64_t *res) {
  uint32_t method = br_read_u(br, 2);
  uint32_t porder = br_read_u(br, 4);
  uint32_t parts = 1u << porder;
  uint32_t psize, p, pos = 0u;
  int param_bits, esc_param;
  if (br->err || method > 1u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  if (parts == 0u || (blocksize % parts) != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  psize = blocksize / parts;
  if (psize < pred_order) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  param_bits = (method == 0u) ? 4 : 5;
  esc_param = (method == 0u) ? 15 : 31;

  for (p = 0u; p < parts; ++p) {
    uint32_t n = (p == 0u) ? (psize - pred_order) : psize;
    int param = (int)br_read_u(br, param_bits);
    uint32_t i;
    if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    if (param == esc_param) {
      int ebps = (int)br_read_u(br, 5);
      if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
      if (ebps == 0) {
        for (i = 0u; i < n; ++i) res[pos++] = 0;
      } else {
        for (i = 0u; i < n; ++i) {
          res[pos++] = br_read_s(br, ebps);
          if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
        }
      }
    } else {
      uint64_t max_q = (param >= 63) ? 0u : (UINT64_C(1) << (63 - param));
      for (i = 0u; i < n; ++i) {
        uint64_t q = br_read_unary(br, max_q > 1048576u ? 1048576u : max_q);
        uint64_t r = (param > 0) ? (uint64_t)br_read_u(br, param) : 0u;
        uint64_t u;
        if (br->err) return CAPY_AUDIO_ERR_CORRUPT_DATA;
        if (param > 0 && q > (UINT64_MAX >> param)) return CAPY_AUDIO_ERR_CORRUPT_DATA;
        u = (q << param) | r;
        if ((u & 1u) == 0u) res[pos++] = (int64_t)(u >> 1);
        else res[pos++] = -(int64_t)(u >> 1) - 1;
      }
    }
  }
  return CAPY_AUDIO_OK;
}

static int decode_subframe(struct flac_br *br, uint32_t blocksize, int eff_bps,
                           int64_t *out, int64_t *res) {
  uint32_t pad, type, wasted_flag;
  int wasted = 0, bps;
  uint32_t i;
  int rc;

  pad = br_read_u(br, 1);
  type = br_read_u(br, 6);
  wasted_flag = br_read_u(br, 1);
  if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (pad != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  if (wasted_flag) {
    uint64_t z = br_read_unary(br, (uint64_t)eff_bps);
    if (br->err) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    wasted = (int)z + 1;
    if (wasted >= eff_bps) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  bps = eff_bps - wasted;

  if (type == 0u) { /* CONSTANT */
    int64_t v = br_read_s(br, bps);
    if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    for (i = 0u; i < blocksize; ++i) out[i] = v;
  } else if (type == 1u) { /* VERBATIM */
    for (i = 0u; i < blocksize; ++i) {
      out[i] = br_read_s(br, bps);
      if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    }
  } else if (type >= 8u && type <= 12u) { /* FIXED */
    uint32_t order = type - 8u;
    if (order > blocksize) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    for (i = 0u; i < order; ++i) {
      out[i] = br_read_s(br, bps);
      if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    }
    rc = decode_residual(br, blocksize, order, res);
    if (rc != CAPY_AUDIO_OK) return rc;
    for (i = order; i < blocksize; ++i) {
      int64_t pred = 0;
      uint32_t k = i - order;
      if (order == 1u) pred = out[i - 1u];
      else if (order == 2u) pred = 2 * out[i - 1u] - out[i - 2u];
      else if (order == 3u) pred = 3 * out[i - 1u] - 3 * out[i - 2u] + out[i - 3u];
      else if (order == 4u)
        pred = 4 * out[i - 1u] - 6 * out[i - 2u] + 4 * out[i - 3u] - out[i - 4u];
      out[i] = (int64_t)((uint64_t)pred + (uint64_t)res[k]);
    }
  } else if (type >= 32u && type <= 63u) { /* LPC */
    uint32_t order = type - 31u, j;
    int qlp_prec, qlp_shift;
    int64_t coef[FLAC_MAX_LPC_ORDER];
    if (order > blocksize || order > FLAC_MAX_LPC_ORDER) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    for (i = 0u; i < order; ++i) {
      out[i] = br_read_s(br, bps);
      if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    }
    qlp_prec = (int)br_read_u(br, 4);
    if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    if (qlp_prec == 15) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    qlp_prec += 1;
    qlp_shift = (int)br_read_s(br, 5);
    if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    if (qlp_shift < 0) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    for (j = 0u; j < order; ++j) {
      coef[j] = br_read_s(br, qlp_prec);
      if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    }
    rc = decode_residual(br, blocksize, order, res);
    if (rc != CAPY_AUDIO_OK) return rc;
    for (i = order; i < blocksize; ++i) {
      uint64_t sum = 0u;
      for (j = 0u; j < order; ++j) {
        sum += (uint64_t)coef[j] * (uint64_t)out[i - 1u - j];
      }
      out[i] = (int64_t)((uint64_t)flac_asr64((int64_t)sum, qlp_shift) +
                         (uint64_t)res[i - order]);
    }
  } else {
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }

  if (wasted > 0) {
    for (i = 0u; i < blocksize; ++i) {
      out[i] = (int64_t)((uint64_t)out[i] << wasted);
    }
  }
  return CAPY_AUDIO_OK;
}

static int parse_frame_hdr(struct flac_br *br, const uint8_t *data, size_t fstart,
                           const struct flac_info *info, uint32_t *out_bs,
                           uint32_t *out_sr, uint32_t *out_ch,
                           uint32_t *out_ch_assign, int *out_bps) {
  static const uint32_t k_sr[12] = {
    0u, 88200u, 176400u, 192000u, 8000u, 16000u, 22050u, 24000u,
    32000u, 44100u, 48000u, 96000u
  };
  static const uint8_t k_bps[8] = {0u, 8u, 12u, 0u, 16u, 20u, 24u, 32u};
  uint32_t sync, resv, bs_code, sr_code, ch_code, bps_code, crc_got;
  uint32_t bs = 0u, sr = 0u, ch = 0u;
  int bps;
  uint64_t coded_num = 0u;
  size_t hdr_end;

  sync = br_read_u(br, 14);
  resv = br_read_u(br, 1);
  (void)br_read_u(br, 1); /* blocking strategy */
  if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (sync != 0x3FFEu || resv != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;

  bs_code = br_read_u(br, 4);
  sr_code = br_read_u(br, 4);
  ch_code = br_read_u(br, 4);
  bps_code = br_read_u(br, 3);
  if (br_read_u(br, 1) != 0u || br->err) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  if (bs_code == 0u || sr_code == 15u || ch_code > 10u || bps_code == 3u) {
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  if (!br_read_utf8_num(br, &coded_num)) return CAPY_AUDIO_ERR_CORRUPT_DATA;

  if (bs_code == 1u) bs = 192u;
  else if (bs_code >= 2u && bs_code <= 5u) bs = 576u << (bs_code - 2u);
  else if (bs_code == 6u) bs = br_read_u(br, 8) + 1u;
  else if (bs_code == 7u) bs = br_read_u(br, 16) + 1u;
  else bs = 256u << (bs_code - 8u);

  if (sr_code == 0u) sr = info->sample_rate;
  else if (sr_code <= 11u) sr = k_sr[sr_code];
  else if (sr_code == 12u) sr = br_read_u(br, 8) * 1000u;
  else if (sr_code == 13u) sr = br_read_u(br, 16);
  else sr = br_read_u(br, 16) * 10u;

  ch = (ch_code <= 7u) ? (ch_code + 1u) : 2u;
  bps = (bps_code == 0u) ? (int)info->bps : (int)k_bps[bps_code];
  if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (bs == 0u || bs > FLAC_MAX_BLOCKSIZE || sr == 0u ||
      ch != info->channels || bps != (int)info->bps) {
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  hdr_end = br_aligned_pos(br);
  crc_got = br_read_u(br, 8);
  if (br->err) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (flac_crc8(data + fstart, hdr_end - fstart) != (uint8_t)crc_got) {
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  *out_bs = bs;
  *out_sr = sr;
  *out_ch = ch;
  *out_ch_assign = ch_code;
  *out_bps = bps;
  return CAPY_AUDIO_OK;
}

static void write_interleaved(uint8_t *dst, uint64_t frame_off, uint32_t bs,
                              uint16_t ch, int src_bps, int64_t *const *chbuf) {
  uint32_t i, c;
  if (src_bps <= 16) {
    int sh = 16 - src_bps;
    for (i = 0u; i < bs; ++i) {
      size_t base = (size_t)(frame_off + i) * ch * 2u;
      for (c = 0u; c < ch; ++c) {
        int32_t v = (int32_t)((uint32_t)chbuf[c][i] << sh);
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        dst[base + c * 2u] = (uint8_t)(v & 0xFF);
        dst[base + c * 2u + 1u] = (uint8_t)(((uint32_t)v >> 8) & 0xFFu);
      }
    }
  } else if (src_bps <= 24) {
    int sh = 24 - src_bps;
    for (i = 0u; i < bs; ++i) {
      size_t base = (size_t)(frame_off + i) * ch * 3u;
      for (c = 0u; c < ch; ++c) {
        int32_t v = (int32_t)((uint32_t)chbuf[c][i] << sh);
        if (v > 8388607) v = 8388607;
        else if (v < -8388608) v = -8388608;
        dst[base + c * 3u] = (uint8_t)(v & 0xFF);
        dst[base + c * 3u + 1u] = (uint8_t)(((uint32_t)v >> 8) & 0xFFu);
        dst[base + c * 3u + 2u] = (uint8_t)(((uint32_t)v >> 16) & 0xFFu);
      }
    }
  } else {
    int sh = 32 - src_bps;
    for (i = 0u; i < bs; ++i) {
      size_t base = (size_t)(frame_off + i) * ch * 4u;
      for (c = 0u; c < ch; ++c) {
        uint32_t v = (uint32_t)chbuf[c][i] << sh;
        dst[base + c * 4u] = (uint8_t)(v & 0xFFu);
        dst[base + c * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        dst[base + c * 4u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
        dst[base + c * 4u + 3u] = (uint8_t)((v >> 24) & 0xFFu);
      }
    }
  }
}

int capy_flac_codec_supported(void) { return 1; }

int capy_flac_query_memory(const uint8_t *data, size_t size,
                           const struct capy_audio_limits *limits,
                           struct capy_audio_metadata *out_metadata) {
  struct capy_audio_limits defs;
  struct flac_info info;
  size_t off = 0u;
  int rc;
  if (!data || !out_metadata) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  *out_metadata = (struct capy_audio_metadata){0};
  if (!limits) { capy_audio_default_limits(&defs); limits = &defs; }
  if (size > limits->max_input_bytes) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  rc = flac_parse_headers(data, size, limits, &info, &off);
  if (rc != CAPY_AUDIO_OK) return rc;
  if (info.total_samples > limits->max_frames) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  flac_fill_meta(&info, info.total_samples, out_metadata);
  if (info.total_samples > 0u &&
      (out_metadata->pcm_bytes == 0u ||
       out_metadata->pcm_bytes > limits->max_output_bytes)) {
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  }
  return CAPY_AUDIO_OK;
}

int capy_flac_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_audio_allocator *allocator,
                            const struct capy_audio_limits *limits,
                            struct capy_audio_pcm *out) {
  struct capy_audio_limits defs;
  struct flac_info info;
  struct capy_audio_metadata meta;
  size_t pos = 0u, out_cap = 0u, work_bs;
  uint8_t *pcm = 0;
  int64_t *res = 0;
  int64_t *chbuf[CAPY_AUDIO_MAX_CHANNELS];
  uint64_t produced = 0u;
  uint32_t c;
  int rc = CAPY_AUDIO_OK;

  if (!out) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  *out = (struct capy_audio_pcm){0};
  if (!data || !allocator || !allocator->alloc || !allocator->free) {
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  }
  for (c = 0u; c < CAPY_AUDIO_MAX_CHANNELS; ++c) chbuf[c] = 0;
  if (!limits) { capy_audio_default_limits(&defs); limits = &defs; }
  if (size > limits->max_input_bytes) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;

  rc = flac_parse_headers(data, size, limits, &info, &pos);
  if (rc != CAPY_AUDIO_OK) return rc;
  flac_fill_meta(&info, info.total_samples, &meta);
  if (info.total_samples > limits->max_frames) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  if (info.total_samples > 0u &&
      (meta.pcm_bytes == 0u || meta.pcm_bytes > limits->max_output_bytes ||
       meta.pcm_bytes > CAPY_AUDIO_MAX_OUTPUT_BYTES)) {
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  }

  work_bs = (info.max_block >= 16u) ? (size_t)info.max_block : 4096u;
  res = (int64_t *)allocator->alloc(work_bs * sizeof(int64_t), allocator->user_data);
  if (!res) { rc = CAPY_AUDIO_ERR_OUT_OF_MEMORY; goto fail; }
  for (c = 0u; c < info.channels; ++c) {
    chbuf[c] = (int64_t *)allocator->alloc(work_bs * sizeof(int64_t), allocator->user_data);
    if (!chbuf[c]) { rc = CAPY_AUDIO_ERR_OUT_OF_MEMORY; goto fail; }
  }

  if (info.total_samples > 0u) {
    out_cap = meta.pcm_bytes;
    pcm = (uint8_t *)allocator->alloc(out_cap, allocator->user_data);
    if (!pcm) { rc = CAPY_AUDIO_ERR_OUT_OF_MEMORY; goto fail; }
  }

  while (pos < size) {
    struct flac_br br;
    uint32_t bs = 0u, sr = 0u, ch = 0u, ch_assign = 0u;
    int bps = 0;
    size_t fend, fstart = pos;
    uint16_t crc_got;
    uint64_t need_bytes;

    br_init(&br, data, size, pos);
    rc = parse_frame_hdr(&br, data, fstart, &info, &bs, &sr, &ch, &ch_assign, &bps);
    if (rc != CAPY_AUDIO_OK) goto fail;
    if (bs > work_bs) { rc = CAPY_AUDIO_ERR_CORRUPT_DATA; goto fail; }

    for (c = 0u; c < ch; ++c) {
      int eff = bps;
      if ((ch_assign == 8u || ch_assign == 10u) && c == 1u) eff = bps + 1;
      else if (ch_assign == 9u && c == 0u) eff = bps + 1;
      rc = decode_subframe(&br, bs, eff, chbuf[c], res);
      if (rc != CAPY_AUDIO_OK) goto fail;
    }
    br_align_zero(&br);
    if (br.err) { rc = CAPY_AUDIO_ERR_CORRUPT_DATA; goto fail; }
    fend = br_aligned_pos(&br);
    crc_got = (uint16_t)br_read_u(&br, 16);
    if (br.err) { rc = CAPY_AUDIO_ERR_TRUNCATED_DATA; goto fail; }
    if (flac_crc16(data + fstart, fend - fstart) != crc_got) {
      rc = CAPY_AUDIO_ERR_CORRUPT_DATA; goto fail;
    }
    pos = br_aligned_pos(&br);

    if (ch_assign == 8u) {
      uint32_t i;
      for (i = 0u; i < bs; ++i) chbuf[1][i] = chbuf[0][i] - chbuf[1][i];
    } else if (ch_assign == 9u) {
      uint32_t i;
      for (i = 0u; i < bs; ++i) chbuf[0][i] = chbuf[0][i] + chbuf[1][i];
    } else if (ch_assign == 10u) {
      uint32_t i;
      for (i = 0u; i < bs; ++i) {
        int64_t side = chbuf[1][i];
        int64_t mid = (int64_t)(((uint64_t)chbuf[0][i] << 1) | ((uint64_t)side & 1u));
        chbuf[0][i] = flac_asr64((int64_t)((uint64_t)mid + (uint64_t)side), 1);
        chbuf[1][i] = flac_asr64((int64_t)((uint64_t)mid - (uint64_t)side), 1);
      }
    }

    if (produced > limits->max_frames || bs > limits->max_frames - produced ||
        meta.block_align == 0u ||
        produced + bs > UINT64_MAX / (uint64_t)meta.block_align) {
      rc = CAPY_AUDIO_ERR_RESOURCE_LIMIT; goto fail;
    }
    need_bytes = (produced + bs) * (uint64_t)meta.block_align;
    if (need_bytes > limits->max_output_bytes || need_bytes > CAPY_AUDIO_MAX_OUTPUT_BYTES) {
      rc = CAPY_AUDIO_ERR_RESOURCE_LIMIT; goto fail;
    }
    if (info.total_samples > 0u && produced + bs > info.total_samples) {
      if (produced >= info.total_samples) { rc = CAPY_AUDIO_ERR_CORRUPT_DATA; goto fail; }
      bs = (uint32_t)(info.total_samples - produced);
    }
    if (need_bytes > out_cap) {
      size_t ncap = out_cap ? out_cap : 65536u;
      uint8_t *nb;
      size_t k;
      while (ncap < (size_t)need_bytes) {
        ncap = (ncap > limits->max_output_bytes / 2u) ? limits->max_output_bytes : ncap * 2u;
      }
      nb = (uint8_t *)allocator->alloc(ncap, allocator->user_data);
      if (!nb) { rc = CAPY_AUDIO_ERR_OUT_OF_MEMORY; goto fail; }
      for (k = 0u; k < (size_t)produced * meta.block_align; ++k) nb[k] = pcm[k];
      if (pcm) allocator->free(pcm, allocator->user_data);
      pcm = nb;
      out_cap = ncap;
    }
    write_interleaved(pcm, produced, bs, info.channels, (int)info.bps, chbuf);
    produced += bs;
  }

  if (produced == 0u || (info.total_samples > 0u && produced != info.total_samples)) {
    rc = CAPY_AUDIO_ERR_TRUNCATED_DATA;
    goto fail;
  }
  meta.frame_count = produced;
  meta.pcm_bytes = (size_t)produced * meta.block_align;
  out->metadata = meta;
  out->samples = pcm;
  out->allocator = *allocator;
  pcm = 0;
  rc = CAPY_AUDIO_OK;

fail:
  if (pcm) allocator->free(pcm, allocator->user_data);
  if (res) allocator->free(res, allocator->user_data);
  for (c = 0u; c < CAPY_AUDIO_MAX_CHANNELS; ++c) {
    if (chbuf[c]) allocator->free(chbuf[c], allocator->user_data);
  }
  return rc;
}

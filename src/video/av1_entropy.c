/*
 * src/video/av1_entropy.c — Pure C11 freestanding AV1 multi-symbol 15-bit CDF
 * arithmetic entropy decoder (§8.2).
 * Zero malloc, zero stdio, zero .data/.bss, zero libc, zero src/audio/ coupling.
 */
#include "av1_entropy.h"
#include "capy_video.h"

static uint32_t ec_floor_log2(uint32_t x) {
  uint32_t s = 0u;
  while (x > 1u) {
    x >>= 1;
    s++;
  }
  return s;
}

static uint32_t ec_read_raw_bits(struct av1_ec *ec, uint32_t n) {
  uint32_t v = 0u, i;
  for (i = 0u; i < n; ++i) {
    uint32_t bit = 0u;
    size_t byte_idx = ec->bit_pos >> 3;
    if (byte_idx < ec->len) {
      uint32_t shift = (uint32_t)(7u - (ec->bit_pos & 7u));
      bit = (uint32_t)((ec->buf[byte_idx] >> shift) & 1u);
    }
    ec->bit_pos++;
    v = (v << 1) | bit;
  }
  return v;
}

static void ec_renorm(struct av1_ec *ec) {
  uint32_t rng = ec->rng;
  uint32_t val = ec->val;
  uint32_t d, bits, pad;
  if (rng == 0u) {
    ec->err = 1;
    return;
  }
  if (rng >= AV1_CDF_PROB_TOP) return;
  d = 15u - ec_floor_log2(rng);
  if (d == 0u) return;
  bits = ec_read_raw_bits(ec, d);
  pad = (1u << d) - 1u;
  ec->rng = rng << d;
  ec->val = (val << d) + pad - bits;
  ec->max_bits -= (int32_t)d;
}

int av1_ec_init(struct av1_ec *ec, const uint8_t *buf, size_t len,
                int disable_cdf_update) {
  uint32_t num_bits, raw, padded;
  if (!ec || !buf || len == 0u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  ec->buf = buf;
  ec->len = len;
  ec->bit_pos = 0u;
  ec->allow_update_cdf = disable_cdf_update ? 0 : 1;
  ec->err = 0;

  num_bits = (len >= 2u) ? 15u : (uint32_t)(len * 8u);
  raw = ec_read_raw_bits(ec, num_bits);
  padded = raw << (15u - num_bits);
  ec->val = (AV1_CDF_PROB_TOP - 1u) ^ padded;
  ec->rng = AV1_CDF_PROB_TOP;
  ec->max_bits = (len > (size_t)0x0FFFFFFFu)
                     ? 0x7FFFFFFF
                     : (int32_t)(len * 8u) - 15;
  return CAPY_VIDEO_OK;
}

void av1_ec_update_cdf(uint16_t *cdf, uint32_t n, uint32_t symbol) {
  uint32_t count, rate, i;
  if (!cdf || n < 2u || n > AV1_EC_MAX_SYMS) return;
  count = (uint32_t)cdf[n - 1u];
  rate = 3u + ((n > 3u) ? 1u : 0u) + ((count >> 4) < 2u ? (count >> 4) : 2u);
  for (i = 0u; i < n - 1u; ++i) {
    uint32_t c = (uint32_t)cdf[i];
    if (i < symbol) {
      c -= (c >> rate);
    } else {
      c += ((AV1_CDF_PROB_TOP - c) >> rate);
    }
    cdf[i] = (uint16_t)c;
  }
  if (count < 32u) cdf[n - 1u] = (uint16_t)(count + 1u);
}

uint32_t av1_ec_read_symbol(struct av1_ec *ec, uint16_t *cdf, uint32_t n) {
  uint32_t cur, prev, i;
  if (!ec || !cdf || n < 2u || n > AV1_EC_MAX_SYMS) {
    if (ec) ec->err = 1;
    return 0u;
  }
  cur = ec->rng;
  prev = cur;
  i = 0u;
  for (;;) {
    prev = cur;
    if (i + 1u >= n) {
      cur = 0u;
      break;
    } else {
      uint32_t c = (uint32_t)cdf[i];
      uint32_t f = (c >= AV1_CDF_PROB_TOP) ? 0u : (AV1_CDF_PROB_TOP - c);
      cur = (((ec->rng >> 8) * (f >> AV1_EC_PROB_SHIFT)) >>
             (7u - AV1_EC_PROB_SHIFT)) +
            AV1_EC_MIN_PROB * (n - i - 1u);
      if (cur > prev) cur = prev;
    }
    if (ec->val >= cur) break;
    i++;
  }
  ec->rng = prev - cur;
  ec->val -= cur;
  if (ec->rng == 0u) {
    ec->err = 1;
    return 0u;
  }
  ec_renorm(ec);
  if (ec->allow_update_cdf) {
    av1_ec_update_cdf(cdf, n, i);
  }
  return i;
}

uint32_t av1_ec_read_bool(struct av1_ec *ec) {
  uint32_t v;
  if (!ec) return 0u;
  v = ((ec->rng >> 8) << 7) + AV1_EC_MIN_PROB;
  if (v > ec->rng) v = ec->rng;
  if (ec->val >= v) {
    ec->rng -= v;
    ec->val -= v;
    ec_renorm(ec);
    return 0u;
  }
  ec->rng = v;
  ec_renorm(ec);
  return 1u;
}

uint32_t av1_ec_read_literal(struct av1_ec *ec, uint32_t n) {
  uint32_t x = 0u, i;
  if (!ec || n == 0u) return 0u;
  if (n > 32u) {
    ec->err = 1;
    return 0u;
  }
  for (i = 0u; i < n; ++i) {
    x = (x << 1) | av1_ec_read_bool(ec);
  }
  return x;
}

uint32_t av1_ec_read_ns(struct av1_ec *ec, uint32_t n) {
  uint32_t w, m, v, extra;
  if (!ec || n <= 1u) return 0u;
  w = ec_floor_log2(n) + 1u;
  m = (1u << w) - n;
  v = av1_ec_read_literal(ec, w - 1u);
  if (v < m) return v;
  extra = av1_ec_read_bool(ec);
  return (v << 1) - m + extra;
}

int av1_ec_exit(struct av1_ec *ec) {
  if (!ec) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (ec->err) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (ec->max_bits < -14) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  return CAPY_VIDEO_OK;
}

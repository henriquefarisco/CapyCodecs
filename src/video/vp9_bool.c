/*
 * src/video/vp9_bool.c — Pure C11 freestanding VP9 boolean range decoder
 * (VP9 Bitstream & Decoding Process Specification §9.2).
 */
#include "vp9_bool.h"
#include "vp9_probs.h"

static void vp9_bool_fill(struct vp9_bool_dec *bd) {
  int shift = 24 - 8 - bd->count;
  while (shift >= 0 && bd->pos < bd->size) {
    bd->value |= (uint32_t)bd->data[bd->pos++] << shift;
    bd->count += 8;
    shift -= 8;
  }
}

int vp9_bool_init(struct vp9_bool_dec *bd, const uint8_t *buf, size_t len) {
  if (!bd) return -1;
  bd->data = buf;
  bd->size = len;
  bd->pos = 0u;
  bd->range = 255u;
  bd->value = 0u;
  bd->count = -8;
  bd->error = 0;
  if (!buf || len == 0u) {
    bd->error = 1;
    return -1;
  }
  vp9_bool_fill(bd);
  return 0;
}

int vp9_bool_check_marker(struct vp9_bool_dec *bd) {
  int m;
  if (!bd || bd->error) return -1;
  m = vp9_bool_read_bit(bd);
  if (bd->error || m != 0) {
    bd->error = 1;
    return -1;
  }
  return 0;
}

int vp9_bool_read(struct vp9_bool_dec *bd, uint8_t prob) {
  uint32_t split, bigsplit, range, value;
  int bit;

  if (!bd || bd->error) return 0;
  if (bd->count < 0) {
    vp9_bool_fill(bd);
    if (bd->count < 0) {
      bd->error = 1;
      return 0;
    }
  }
  range = bd->range;
  value = bd->value;
  split = 1u + (((range - 1u) * (uint32_t)prob) >> 8);
  bigsplit = split << 24;
  if (value >= bigsplit) {
    bit = 1;
    range -= split;
    value -= bigsplit;
  } else {
    bit = 0;
    range = split;
  }
  while (range < 128u) {
    range <<= 1;
    value <<= 1;
    bd->count--;
  }
  bd->range = range;
  bd->value = value;
  if (bd->count < 0) {
    vp9_bool_fill(bd);
  }
  return bit;
}

int vp9_bool_read_bit(struct vp9_bool_dec *bd) {
  return vp9_bool_read(bd, 128u);
}

uint32_t vp9_bool_read_literal(struct vp9_bool_dec *bd, int n) {
  uint32_t v = 0u;
  int i;
  if (!bd || bd->error) return 0u;
  if (n < 0 || n > 32) {
    bd->error = 1;
    return 0u;
  }
  for (i = 0; i < n; ++i) {
    v = (v << 1) | (uint32_t)vp9_bool_read_bit(bd);
    if (bd->error) return 0u;
  }
  return v;
}

int32_t vp9_bool_read_signed(struct vp9_bool_dec *bd, int n) {
  uint32_t mag;
  int sign;
  if (!bd || bd->error) return 0;
  if (n <= 0 || n > 31) {
    bd->error = 1;
    return 0;
  }
  mag = vp9_bool_read_literal(bd, n);
  sign = vp9_bool_read_bit(bd);
  if (bd->error) return 0;
  return sign ? -(int32_t)mag : (int32_t)mag;
}

uint32_t vp9_bool_read_uniform(struct vp9_bool_dec *bd, uint32_t n) {
  int l = 0;
  uint32_t m, v;
  if (!bd || bd->error || n == 0u) {
    if (bd) bd->error = 1;
    return 0u;
  }
  if (n == 1u) return 0u;
  {
    uint32_t t = n - 1u;
    while (t > 0u) { l++; t >>= 1; }
  }
  m = (1u << l) - n;
  v = vp9_bool_read_literal(bd, l - 1);
  if (bd->error) return 0u;
  if (v < m) return v;
  return (v << 1) - m + (uint32_t)vp9_bool_read_bit(bd);
}

int vp9_bool_read_tree(struct vp9_bool_dec *bd, const int8_t *tree,
                       const uint8_t *probs, int start) {
  int i = start;
  int guard = 0;
  if (!bd || !tree || !probs || bd->error) return 0;
  do {
    if (++guard > 64) {
      bd->error = 1;
      return 0;
    }
    i = tree[i + vp9_bool_read(bd, probs[i >> 1])];
    if (bd->error) return 0;
  } while (i > 0);
  return -i;
}

static uint32_t vp9_decode_term_subexp(struct vp9_bool_dec *bd) {
  int bit;
  if (vp9_bool_read_bit(bd) == 0) {
    return vp9_bool_read_literal(bd, 4);
  }
  if (vp9_bool_read_bit(bd) == 0) {
    return vp9_bool_read_literal(bd, 4) + 16u;
  }
  if (vp9_bool_read_bit(bd) == 0) {
    return vp9_bool_read_literal(bd, 5) + 32u;
  }
  {
    uint32_t v = vp9_bool_read_literal(bd, 7);
    if (v < 65u) return v + 64u;
    bit = vp9_bool_read_bit(bd);
    return (v << 1) - 1u + (uint32_t)bit;
  }
}

static uint32_t vp9_inv_recenter_nonneg(uint32_t v, uint32_t m) {
  if (v > (m << 1)) return v;
  if ((v & 1u) == 0u) return m + (v >> 1);
  return m - ((v + 1u) >> 1);
}

static uint8_t vp9_inv_remap_prob(uint8_t delta_prob, uint8_t prob) {
  uint32_t m = (uint32_t)prob - 1u;
  uint32_t v = (uint32_t)vp9_inv_map_table[delta_prob];
  if ((m << 1) <= 255u) {
    return (uint8_t)(1u + vp9_inv_recenter_nonneg(v, m));
  }
  return (uint8_t)(255u - vp9_inv_recenter_nonneg(v, 255u - 1u - m));
}

uint8_t vp9_bool_read_prob_diff(struct vp9_bool_dec *bd, uint8_t old_prob) {
  if (!bd || bd->error) return old_prob;
  if (vp9_bool_read(bd, 252u)) {
    uint32_t delta = vp9_decode_term_subexp(bd);
    if (bd->error || delta >= 255u) {
      bd->error = 1;
      return old_prob;
    }
    return vp9_inv_remap_prob((uint8_t)delta, old_prob);
  }
  return old_prob;
}

uint8_t vp9_bool_read_mv_prob(struct vp9_bool_dec *bd, uint8_t old_prob) {
  if (!bd || bd->error) return old_prob;
  if (vp9_bool_read(bd, 252u)) {
    uint32_t v = vp9_bool_read_literal(bd, 7);
    if (bd->error) return old_prob;
    return (uint8_t)((v << 1) | 1u);
  }
  return old_prob;
}

int vp9_bool_error(const struct vp9_bool_dec *bd) {
  return (!bd || bd->error) ? 1 : 0;
}

size_t vp9_bool_pos(const struct vp9_bool_dec *bd) {
  size_t buffered_bytes;
  if (!bd) return 0u;
  buffered_bytes = (bd->count > 0) ? (size_t)((bd->count + 7) >> 3) : 0u;
  return (buffered_bytes <= bd->pos) ? (bd->pos - buffered_bytes) : 0u;
}

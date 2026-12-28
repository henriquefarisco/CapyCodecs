/*
 * src/audio/opus_ec.c — Pure C11 RFC 6716 §4.1 range decoder.
 */
#include "opus_ec.h"
#include "internal/opus_math.h"

#define EC_SYM_BITS 8u
#define EC_CODE_BITS 32u
#define EC_SYM_MAX ((1u << EC_SYM_BITS) - 1u)
#define EC_CODE_SHIFT (EC_CODE_BITS - EC_SYM_BITS - 1u) /* 23 */
#define EC_CODE_TOP (1u << (EC_CODE_BITS - 1u))          /* 0x80000000 */
#define EC_CODE_BOT (EC_CODE_TOP >> EC_SYM_BITS)         /* 0x00800000 */
#define EC_CODE_EXTRA ((EC_CODE_BITS - 2u) % EC_SYM_BITS + 1u) /* 7 */
#define EC_WINDOW_SIZE 32

static uint32_t ec_read_byte(struct capy_opus_ec_dec *dec) {
  if (dec->offs < dec->storage) return (uint32_t)dec->buf[dec->offs++];
  return 0u;
}

static uint32_t ec_read_byte_from_end(struct capy_opus_ec_dec *dec) {
  if (dec->end_offs < dec->storage) {
    return (uint32_t)dec->buf[dec->storage - ++dec->end_offs];
  }
  dec->error = 1;
  return 0u;
}

static void ec_dec_normalize(struct capy_opus_ec_dec *dec) {
  while (dec->rng <= EC_CODE_BOT) {
    uint32_t sym;
    dec->nbits_total += (int)EC_SYM_BITS;
    sym = (uint32_t)dec->rem;
    dec->rem = (int)ec_read_byte(dec);
    sym = ((sym << EC_SYM_BITS) | (uint32_t)dec->rem) >>
          (EC_SYM_BITS - EC_CODE_EXTRA);
    dec->val = ((dec->val << EC_SYM_BITS) + (EC_SYM_MAX - (sym & EC_SYM_MAX))) &
               (EC_CODE_TOP - 1u);
    dec->rng <<= EC_SYM_BITS;
  }
}

void capy_opus_ec_dec_init(struct capy_opus_ec_dec *dec,
                           const uint8_t *buf, uint32_t storage) {
  if (!dec) return;
  capy_opus_memset(dec, 0u, sizeof(*dec));
  if (!buf || storage == 0u) {
    dec->rng = EC_CODE_TOP;
    dec->error = 1;
    return;
  }
  dec->buf = buf;
  dec->storage = storage;
  dec->end_offs = 0u;
  dec->end_window = 0u;
  dec->nend_bits = 0;
  /* Matches RFC 6716 §4.1.6: EC_CODE_BITS + 1 - 24 = 9; after 3 norm shifts = 33. */
  dec->nbits_total = (int)(EC_CODE_BITS + 1u) -
                     (int)(((EC_CODE_BITS - EC_CODE_EXTRA) / EC_SYM_BITS) *
                           EC_SYM_BITS);
  dec->offs = 0u;
  dec->rng = 1u << EC_CODE_EXTRA;
  dec->rem = (int)ec_read_byte(dec);
  dec->val = dec->rng - 1u -
             ((uint32_t)dec->rem >> (EC_SYM_BITS - EC_CODE_EXTRA));
  dec->ext = 0u;
  dec->error = 0;
  ec_dec_normalize(dec);
}

int capy_opus_ec_tell(const struct capy_opus_ec_dec *dec) {
  if (!dec || dec->rng == 0u) return 0;
  return dec->nbits_total - capy_opus_ilog32(dec->rng);
}

int capy_opus_ec_tell_frac(const struct capy_opus_ec_dec *dec) {
  uint32_t nbits;
  int l, i;
  uint32_t r;
  if (!dec || dec->rng == 0u) return 0;
  nbits = (uint32_t)dec->nbits_total << 3;
  l = capy_opus_ilog32(dec->rng);
  r = (l >= 16) ? (dec->rng >> (l - 16)) : (dec->rng << (16 - l));
  for (i = 0; i < 3; ++i) {
    uint32_t b;
    r = (r * r) >> 15;
    b = r >> 16;
    l = (l << 1) | (int)b;
    r >>= b;
  }
  return (int)nbits - l;
}

int capy_opus_ec_get_error(const struct capy_opus_ec_dec *dec) {
  if (!dec) return 1;
  if (dec->error) return 1;
  if (capy_opus_ec_tell(dec) > (int)dec->storage * 8 + 1) return 1;
  return 0;
}

uint32_t capy_opus_ec_decode(struct capy_opus_ec_dec *dec, uint32_t ft) {
  uint32_t s;
  if (!dec || ft == 0u) {
    if (dec) dec->error = 1;
    return 0u;
  }
  dec->ext = dec->rng / ft;
  if (dec->ext == 0u) {
    dec->error = 1;
    return 0u;
  }
  s = dec->val / dec->ext;
  return ft - ((s + 1u < ft) ? (s + 1u) : ft);
}

uint32_t capy_opus_ec_decode_bin(struct capy_opus_ec_dec *dec, unsigned bits) {
  uint32_t s, ft;
  if (!dec || bits > 31u) {
    if (dec) dec->error = 1;
    return 0u;
  }
  ft = 1u << bits;
  dec->ext = dec->rng >> bits;
  if (dec->ext == 0u) {
    dec->error = 1;
    return 0u;
  }
  s = dec->val / dec->ext;
  return ft - ((s + 1u < ft) ? (s + 1u) : ft);
}

void capy_opus_ec_dec_update(struct capy_opus_ec_dec *dec,
                             uint32_t fl, uint32_t fh, uint32_t ft) {
  uint32_t r;
  if (!dec || fh <= fl || fh > ft) {
    if (dec) dec->error = 1;
    return;
  }
  r = dec->ext;
  dec->val -= r * (ft - fh);
  dec->rng = (fl > 0u) ? (r * (fh - fl)) : (dec->rng - r * (ft - fh));
  if (dec->rng == 0u) {
    dec->rng = EC_CODE_TOP;
    dec->error = 1;
    return;
  }
  ec_dec_normalize(dec);
}

int capy_opus_ec_dec_bit_logp(struct capy_opus_ec_dec *dec, unsigned logp) {
  uint32_t r, d, s;
  int ret;
  if (!dec || logp > 30u) {
    if (dec) dec->error = 1;
    return 0;
  }
  r = dec->rng;
  d = dec->val;
  s = r >> logp;
  ret = (d < s) ? 1 : 0;
  if (!ret) dec->val = d - s;
  dec->rng = ret ? s : (r - s);
  if (dec->rng == 0u) {
    dec->rng = EC_CODE_TOP;
    dec->error = 1;
    return 0;
  }
  ec_dec_normalize(dec);
  return ret;
}

int capy_opus_ec_dec_icdf(struct capy_opus_ec_dec *dec,
                          const uint8_t *icdf, unsigned ftb) {
  uint32_t s, d, r, t, v;
  int ret = -1;
  if (!dec || !icdf || ftb > 16u) {
    if (dec) dec->error = 1;
    return 0;
  }
  s = dec->rng;
  d = dec->val;
  r = s >> ftb;
  t = s;
  do {
    v = t;
    ret++;
    t = r * (uint32_t)icdf[ret];
    if (ret >= 256) {
      dec->error = 1;
      return 0;
    }
  } while (d < t);
  dec->val = d - t;
  dec->rng = v - t;
  if (dec->rng == 0u) {
    dec->rng = EC_CODE_TOP;
    dec->error = 1;
    return 0;
  }
  ec_dec_normalize(dec);
  return ret;
}

uint32_t capy_opus_ec_dec_bits(struct capy_opus_ec_dec *dec, unsigned bits) {
  uint32_t window, ret;
  int available;
  if (!dec || bits > 25u) {
    if (dec) dec->error = 1;
    return 0u;
  }
  if (bits == 0u) return 0u;
  window = dec->end_window;
  available = dec->nend_bits;
  if ((unsigned)available < bits) {
    do {
      if (available > EC_WINDOW_SIZE - (int)EC_SYM_BITS) {
        dec->error = 1;
        return 0u;
      }
      window |= ec_read_byte_from_end(dec) << available;
      available += (int)EC_SYM_BITS;
    } while (available <= EC_WINDOW_SIZE - (int)EC_SYM_BITS);
  }
  ret = window & (((uint32_t)1u << bits) - 1u);
  window >>= bits;
  available -= (int)bits;
  dec->end_window = window;
  dec->nend_bits = available;
  dec->nbits_total += (int)bits;
  if (dec->offs + dec->end_offs > dec->storage + (uint32_t)(available / 8) + 2u) {
    /* Soft collision check: exact check uses ec_tell <= storage * 8. */
    if (capy_opus_ec_tell(dec) > (int)dec->storage * 8) dec->error = 1;
  }
  return ret;
}

uint32_t capy_opus_ec_dec_uint(struct capy_opus_ec_dec *dec, uint32_t ft) {
  unsigned ftb;
  if (!dec || ft == 0u) {
    if (dec) dec->error = 1;
    return 0u;
  }
  if (ft == 1u) return 0u;
  ft--;
  ftb = (unsigned)capy_opus_ilog32(ft);
  if (ftb > 8u) {
    uint32_t t;
    ftb -= 8u;
    t = capy_opus_ec_decode(dec, (ft >> ftb) + 1u);
    capy_opus_ec_dec_update(dec, t, t + 1u, (ft >> ftb) + 1u);
    t = (t << ftb) | capy_opus_ec_dec_bits(dec, ftb);
    if (t > ft) {
      dec->error = 1;
      return ft;
    }
    return t;
  } else {
    uint32_t t;
    ft++;
    t = capy_opus_ec_decode(dec, ft);
    capy_opus_ec_dec_update(dec, t, t + 1u, ft);
    return t;
  }
}

/* RFC 6716 §4.3.2.1 Laplace-distributed integer decoder (ft = 1 << 15).
 * Matches libopus ec_laplace_decode() with LAPLACE_FS_SHIFT=15, NMIN=16. */
int capy_opus_ec_dec_laplace(struct capy_opus_ec_dec *dec,
                             uint32_t fs, int decay) {
  int val = 0;
  uint32_t fl = 0u, fm;
  fm = capy_opus_ec_decode_bin(dec, 15u);
  if (fm >= fs) {
    val++;
    fl = fs;
    /* fs = 1 + ((32768 - 32 - fs) * (16384 - decay) >> 15) */
    {
      uint32_t ft = 32768u - 32u;
      fs = 1u + (uint32_t)(((int64_t)(ft - fs) * (int64_t)(16384 - decay)) >> 15);
    }
    while (fs > 1u && fm >= fl + 2u * fs) {
      fs *= 2u;
      fl += fs;
      fs = (((fs - 2u) * (uint32_t)decay) >> 15) + 1u;
      val++;
    }
    if (fs <= 1u) {
      int di = (int)(fm - fl) >> 1;
      val += di;
      fl += (uint32_t)(2 * di);
    }
    if (fm < fl + fs) {
      val = -val;
    } else {
      fl += fs;
    }
  }
  {
    uint32_t fh = (fl + fs < 32768u) ? (fl + fs) : 32768u;
    capy_opus_ec_dec_update(dec, fl, fh, 32768u);
  }
  return val;
}

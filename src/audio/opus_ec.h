/*
 * src/audio/opus_ec.h — Freestanding RFC 6716 §4.1 range decoder.
 * Pure C11, zero allocation, zero libc/<math.h>.
 */
#ifndef CAPY_CODECS_OPUS_EC_H
#define CAPY_CODECS_OPUS_EC_H

#include <stddef.h>
#include <stdint.h>

struct capy_opus_ec_dec {
  const uint8_t *buf;
  uint32_t storage;
  uint32_t end_offs;
  uint32_t end_window;
  int nend_bits;
  int nbits_total;
  uint32_t offs;
  uint32_t rng;
  uint32_t val;
  uint32_t ext;
  int rem;
  int error;
};

void capy_opus_ec_dec_init(struct capy_opus_ec_dec *dec,
                           const uint8_t *buf, uint32_t storage);

/* Returns integer total bits consumed so far (RFC 6716 §4.1.6). */
int capy_opus_ec_tell(const struct capy_opus_ec_dec *dec);

/* Returns total bits consumed in 1/8th-bit precision (BITRES=3). */
int capy_opus_ec_tell_frac(const struct capy_opus_ec_dec *dec);

/* Returns non-zero if range coder overflowed or collided with raw bits. */
int capy_opus_ec_get_error(const struct capy_opus_ec_dec *dec);

/* Exact RFC 6716 §4.1.3 primitive decoders. */
uint32_t capy_opus_ec_decode(struct capy_opus_ec_dec *dec, uint32_t ft);
uint32_t capy_opus_ec_decode_bin(struct capy_opus_ec_dec *dec, unsigned bits);
void capy_opus_ec_dec_update(struct capy_opus_ec_dec *dec,
                             uint32_t fl, uint32_t fh, uint32_t ft);

/* Decode a bit with probability 1 / (1 << logp) of being 1. */
int capy_opus_ec_dec_bit_logp(struct capy_opus_ec_dec *dec, unsigned logp);

/* Decode a symbol using an inverse CDF table (scaled by 1 << ftb). */
int capy_opus_ec_dec_icdf(struct capy_opus_ec_dec *dec,
                          const uint8_t *icdf, unsigned ftb);

/* Decode a uniform integer in [0, ft - 1]. */
uint32_t capy_opus_ec_dec_uint(struct capy_opus_ec_dec *dec, uint32_t ft);

/* Read `bits` raw bits (0..25) from the end of the buffer (RFC 6716 §4.1.5). */
uint32_t capy_opus_ec_dec_bits(struct capy_opus_ec_dec *dec, unsigned bits);

/* Read a Laplace-distributed integer (RFC 6716 §4.3.2.1). */
int capy_opus_ec_dec_laplace(struct capy_opus_ec_dec *dec,
                             uint32_t fs, int decay);

#endif /* CAPY_CODECS_OPUS_EC_H */

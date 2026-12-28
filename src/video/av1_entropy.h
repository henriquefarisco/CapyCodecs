/*
 * src/video/av1_entropy.h — Pure C11 freestanding AV1 multi-symbol 15-bit CDF
 * arithmetic entropy decoder (§8.2).
 * Zero malloc, zero stdio, zero .data/.bss, zero libc, zero src/audio/ coupling.
 */
#ifndef CAPY_CODECS_AV1_ENTROPY_H
#define CAPY_CODECS_AV1_ENTROPY_H

#include <stddef.h>
#include <stdint.h>

#define AV1_CDF_PROB_BITS 15u
#define AV1_CDF_PROB_TOP  (1u << AV1_CDF_PROB_BITS)
#define AV1_EC_PROB_SHIFT 6u
#define AV1_EC_MIN_PROB   4u
#define AV1_EC_MAX_SYMS   16u

struct av1_ec {
  const uint8_t *buf;
  size_t len;
  size_t bit_pos;
  uint32_t rng;     /* SymbolRange in [16384..32768] after renorm */
  uint32_t val;     /* SymbolValue (15-bit inverted value) */
  int32_t max_bits; /* SymbolMaxBits remaining before over-read */
  int allow_update_cdf;
  int err;
};

/* Initializes AV1 §8.2.1 symbol decoder over `len` bytes. */
int av1_ec_init(struct av1_ec *ec, const uint8_t *buf, size_t len,
                int disable_cdf_update);

/* Reads one multi-symbol value in [0, n-1] using standard CDF table cdf[0..n-2]
 * (with cdf[n-1] holding adaptation count in 0..32 when update enabled). */
uint32_t av1_ec_read_symbol(struct av1_ec *ec, uint16_t *cdf, uint32_t n);

/* Updates CDF entry in-place per AV1 §8.2.5 (no-op if !allow_update_cdf). */
void av1_ec_update_cdf(uint16_t *cdf, uint32_t n, uint32_t symbol);

/* Reads a 1-bit equiprobable symbol (L(1) via EC). */
uint32_t av1_ec_read_bool(struct av1_ec *ec);

/* Reads an n-bit equiprobable literal (1..32 bits, MSB-first). */
uint32_t av1_ec_read_literal(struct av1_ec *ec, uint32_t n);

/* Reads a non-symmetric unsigned integer in [0, n-1] (§8.2.4 / §4.10.7). */
uint32_t av1_ec_read_ns(struct av1_ec *ec, uint32_t n);

/* Validates trailing bits per AV1 §8.2.6 (exit_symbol). */
int av1_ec_exit(struct av1_ec *ec);

#endif /* CAPY_CODECS_AV1_ENTROPY_H */

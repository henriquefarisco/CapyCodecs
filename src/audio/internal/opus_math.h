/*
 * src/audio/internal/opus_math.h — Pure C11 freestanding helpers for Opus.
 * Zero libc / <math.h> dependencies.
 */
#ifndef CAPY_AUDIO_INTERNAL_OPUS_MATH_H
#define CAPY_AUDIO_INTERNAL_OPUS_MATH_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_OPUS_PI 3.14159265358979323846264338327950288
#define CAPY_OPUS_HALF_PI 1.57079632679489661923132169163975144
#define CAPY_OPUS_TWO_PI 6.28318530717958647692528676655900577
#define CAPY_OPUS_LN2 0.69314718055994530941723212145817657

static inline void capy_opus_memset(void *dst, uint8_t val, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = val;
}

static inline void capy_opus_memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

static inline void capy_opus_memmove(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  if (d < s || d >= s + n) {
    for (i = 0u; i < n; ++i) d[i] = s[i];
  } else {
    for (i = n; i > 0u; --i) d[i - 1u] = s[i - 1u];
  }
}

static inline int capy_opus_ilog32(uint32_t v) {
  int ret = 0;
  if (v & 0xFFFF0000u) { v >>= 16; ret += 16; }
  if (v & 0x0000FF00u) { v >>= 8; ret += 8; }
  if (v & 0x000000F0u) { v >>= 4; ret += 4; }
  if (v & 0x0000000Cu) { v >>= 2; ret += 2; }
  if (v & 0x00000002u) { v >>= 1; ret += 1; }
  return ret + (int)v;
}

static inline int capy_opus_imin(int a, int b) { return a < b ? a : b; }
static inline int capy_opus_imax(int a, int b) { return a > b ? a : b; }
static inline int capy_opus_iclamp(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
static inline float capy_opus_fmin(float a, float b) { return a < b ? a : b; }
static inline float capy_opus_fmax(float a, float b) { return a > b ? a : b; }
static inline float capy_opus_fabs(float a) { return a < 0.0f ? -a : a; }
static inline float capy_opus_fclamp(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static inline int capy_opus_is_finite(float x) {
  union { float f; uint32_t u; } v;
  v.f = x;
  return (v.u & 0x7F800000u) != 0x7F800000u;
}

/* Range-reduced Taylor sin/cos in double precision for high-accuracy tables. */
static inline double capy_opus_sin_unit(double x) {
  double x2 = x * x;
  double p = 1.0 / 355687428096000.0;
  p = -1.0 / 1307674368000.0 + x2 * p;
  p = 1.0 / 6227020800.0 + x2 * p;
  p = -1.0 / 39916800.0 + x2 * p;
  p = 1.0 / 362880.0 + x2 * p;
  p = -1.0 / 5040.0 + x2 * p;
  p = 1.0 / 120.0 + x2 * p;
  p = -1.0 / 6.0 + x2 * p;
  return x * (1.0 + x2 * p);
}

static inline double capy_opus_sin(double x) {
  double sign = 1.0;
  int64_t k;
  if (x < 0.0) { x = -x; sign = -1.0; }
  if (x > CAPY_OPUS_TWO_PI) {
    k = (int64_t)(x / CAPY_OPUS_TWO_PI);
    x -= (double)k * CAPY_OPUS_TWO_PI;
  }
  if (x > CAPY_OPUS_PI) { x -= CAPY_OPUS_PI; sign = -sign; }
  if (x > CAPY_OPUS_HALF_PI) x = CAPY_OPUS_PI - x;
  return sign * capy_opus_sin_unit(x);
}

static inline double capy_opus_cos(double x) {
  return capy_opus_sin(x + CAPY_OPUS_HALF_PI);
}

/* Exact-to-float-precision sqrt via IEEE-754 seed + Newton-Raphson. */
static inline float capy_opus_sqrtf(float x) {
  union { float f; uint32_t u; } v;
  float y;
  int i;
  if (x <= 0.0f) return 0.0f;
  if (!capy_opus_is_finite(x)) return 0.0f;
  v.f = x;
  v.u = 0x1FBD1DF5u + (v.u >> 1);
  y = v.f;
  for (i = 0; i < 4; ++i) y = 0.5f * (y + x / y);
  return y;
}

/* Base-2 exponential exp2(x) using integer shift + degree-6 minimax poly. */
static inline float capy_opus_exp2f(float x) {
  int k;
  float f, p;
  union { float f; uint32_t u; } s;
  if (x <= -126.0f) return 0.0f;
  if (x >= 127.0f) return 1.0e38f;
  k = (int)x;
  if ((float)k > x) k--;
  f = x - (float)k;
  /* Polynomial for 2^f on [0, 1] */
  p = 0.0018775767f;
  p = p * f + 0.0089893397f;
  p = p * f + 0.0558263180f;
  p = p * f + 0.2401536170f;
  p = p * f + 0.6931530800f;
  p = p * f + 1.0f;
  s.u = (uint32_t)(k + 127) << 23;
  return p * s.f;
}

/* Approximate log2(x) accurate to ~1e-6 for positive finite floats. */
static inline float capy_opus_log2f(float x) {
  union { float f; uint32_t u; } v;
  int e;
  float m, t, t2, l;
  if (x <= 0.0f || !capy_opus_is_finite(x)) return -126.0f;
  v.f = x;
  e = (int)((v.u >> 23) & 0xFFu) - 127;
  v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;
  m = v.f;
  if (m > 1.41421356f) { m *= 0.5f; e++; }
  t = (m - 1.0f) / (m + 1.0f);
  t2 = t * t;
  l = t * (2.0f + t2 * (0.66666667f + t2 * (0.4f + t2 * (0.28571429f + t2 * 0.22222222f))));
  return (float)e + l * 1.4426950408889634f;
}

static inline float capy_opus_floorf(float x) {
  int i = (int)x;
  return ((float)i > x) ? (float)(i - 1) : (float)i;
}

#endif /* CAPY_AUDIO_INTERNAL_OPUS_MATH_H */

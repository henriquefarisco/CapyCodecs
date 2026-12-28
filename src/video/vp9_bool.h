/*
 * src/video/vp9_bool.h — Pure C11 freestanding VP9 boolean range decoder
 * (VP9 Bitstream & Decoding Process Specification §9.2).
 * Zero malloc, zero stdio, zero libc; strict bounds checking.
 */
#ifndef CAPY_CODECS_VP9_BOOL_H
#define CAPY_CODECS_VP9_BOOL_H

#include <stddef.h>
#include <stdint.h>

struct vp9_bool_dec {
  const uint8_t *data;
  size_t size;
  size_t pos;
  uint32_t range;
  uint32_t value;
  int count; /* available unread bits in `value` minus 8 (libvpx convention) */
  int error;
};

int vp9_bool_init(struct vp9_bool_dec *bd, const uint8_t *buf, size_t len);
int vp9_bool_read(struct vp9_bool_dec *bd, uint8_t prob);
int vp9_bool_read_bit(struct vp9_bool_dec *bd);
uint32_t vp9_bool_read_literal(struct vp9_bool_dec *bd, int n);
int32_t vp9_bool_read_signed(struct vp9_bool_dec *bd, int n);
uint32_t vp9_bool_read_uniform(struct vp9_bool_dec *bd, uint32_t n);
int vp9_bool_read_tree(struct vp9_bool_dec *bd, const int8_t *tree,
                       const uint8_t *probs, int start);
uint8_t vp9_bool_read_prob_diff(struct vp9_bool_dec *bd, uint8_t old_prob);
uint8_t vp9_bool_read_mv_prob(struct vp9_bool_dec *bd, uint8_t old_prob);
int vp9_bool_error(const struct vp9_bool_dec *bd);
size_t vp9_bool_pos(const struct vp9_bool_dec *bd);
int vp9_bool_check_marker(struct vp9_bool_dec *bd);

#endif /* CAPY_CODECS_VP9_BOOL_H */

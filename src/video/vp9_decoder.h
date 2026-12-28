/*
 * src/video/vp9_decoder.h — Pure C11 freestanding stateful VP9 Profile 0
 * multi-frame decoder (keyframes, intra-only, inter P/golden/altref, superframes,
 * show_existing_frame, probability adaptation, and in-loop deblocking).
 * Zero malloc, zero stdio, zero giant static .bss, zero src/audio/ coupling.
 */
#ifndef CAPY_CODECS_VP9_DECODER_H
#define CAPY_CODECS_VP9_DECODER_H

#include "capy_image.h"
#include "vp9_tile.h"
#include <stddef.h>
#include <stdint.h>

struct vp9_decoder;

int vp9_decoder_open(struct vp9_decoder **out,
                     const struct capy_image_allocator *allocator,
                     uint32_t max_width, uint32_t max_height);

/* Decodes a VP9 packet (single frame or packed superframe).
 * On success returns CAPY_VIDEO_OK; if a visible frame was emitted,
 * *out_has_frame == 1 and caller must release out_frame via vp9_kf_frame_free().
 * Hidden altref frames set *out_has_frame == 0 while updating reference slots. */
int vp9_decoder_decode_packet(struct vp9_decoder *dec,
                              const uint8_t *data, size_t len,
                              struct vp9_kf_frame *out_frame,
                              int *out_has_frame);

void vp9_decoder_close(struct vp9_decoder *dec);

#endif /* CAPY_CODECS_VP9_DECODER_H */

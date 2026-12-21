#ifndef CAPY_CODECS_JPEG_INTERNAL_H
#define CAPY_CODECS_JPEG_INTERNAL_H

#include "../capy_image.h"

#define CAPY_JPEG_MAX_COMPS 4

#define CAPY_JPEG_SOI 0xD8
#define CAPY_JPEG_EOI 0xD9
#define CAPY_JPEG_SOF0 0xC0
#define CAPY_JPEG_SOF1 0xC1
#define CAPY_JPEG_SOF2 0xC2
#define CAPY_JPEG_DHT 0xC4
#define CAPY_JPEG_DQT 0xDB
#define CAPY_JPEG_SOS 0xDA
#define CAPY_JPEG_DRI 0xDD
#define CAPY_JPEG_RST0 0xD0
#define CAPY_JPEG_RST7 0xD7
#define CAPY_JPEG_APP0 0xE0
#define CAPY_JPEG_APP14 0xEE
#define CAPY_JPEG_APP15 0xEF
#define CAPY_JPEG_COM 0xFE

struct capy_jpeg_huff {
  uint8_t bits[17];
  uint8_t vals[256];
  int maxcode[18];
  int delta[17];
  int built;
};

struct capy_jpeg_comp {
  uint8_t id;
  uint8_t h_samp;
  uint8_t v_samp;
  uint8_t qtable_idx;
  uint8_t dc_huff_idx;
  uint8_t ac_huff_idx;
  int dc_pred;
};

struct capy_jpeg_ctx {
  const uint8_t *data;
  size_t len;
  size_t pos;
  const struct capy_image_limits *limits;
  uint32_t width;
  uint32_t height;
  uint8_t precision;
  uint8_t ncomp;
  uint8_t progressive;
  uint8_t has_adobe;
  uint8_t adobe_transform;
  int max_h;
  int max_v;
  int16_t qtable[4][64];
  struct capy_jpeg_huff dc_huff[4];
  struct capy_jpeg_huff ac_huff[4];
  struct capy_jpeg_comp comp[CAPY_JPEG_MAX_COMPS];
  uint16_t restart_interval;
  uint32_t bits;
  int bits_left;
  int eof;
  int eobrun;
};

#endif /* CAPY_CODECS_JPEG_INTERNAL_H */

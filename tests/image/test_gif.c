#include "test_image_common.h"

struct gif_test_heap {
  uint8_t storage[65536];
  size_t used;
  int alloc_calls;
  int free_calls;
};

static void *gif_alloc(size_t size, void *ctx) {
  struct gif_test_heap *h = (struct gif_test_heap *)ctx;
  size_t aligned = (size + 15u) & ~(size_t)15u;
  void *p;
  if (!h || aligned == 0u || aligned > sizeof(h->storage) - h->used) return 0;
  p = h->storage + h->used;
  h->used += aligned;
  h->alloc_calls++;
  return p;
}

static void gif_free(void *ptr, void *ctx) {
  struct gif_test_heap *h = (struct gif_test_heap *)ctx;
  (void)ptr;
  if (h) h->free_calls++;
}

void test_gif_decode(void) {
  /* Valid 2x2 GIF89a (red, green, blue, white pixels; LZW min code 2). */
  static const uint8_t gif_2x2[] = {
      'G', 'I', 'F', '8', '9', 'a',
      0x02u, 0x00u, 0x02u, 0x00u, /* 2x2 */
      0x91u, 0x00u, 0x00u,        /* GCT present, 4 entries */
      0xFFu, 0x00u, 0x00u,        /* 0: red */
      0x00u, 0xFFu, 0x00u,        /* 1: green */
      0x00u, 0x00u, 0xFFu,        /* 2: blue */
      0xFFu, 0xFFu, 0xFFu,        /* 3: white */
      0x2Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u, 0x02u, 0x00u, 0x00u,
      0x02u,                      /* LZW min code size 2 */
      0x04u,                      /* 4 LZW bytes */
      0x84u, 0x1Du, 0x81u, 0x05u, /* clear(4),0,1,2,3,eoi(5) -> LSB bitstream */
      0x00u,
      0x3Bu};
  /* Wait: verify exact LSB bitstream for clear(4=100), 0(000), 1(001), 2(010), 3(011), eoi(5=101):
   * 3-bit codes packed LSB first:
   * byte0: [100] [000] [01](of 001) = 01_000_100 = 0x44
   * byte1: [0](top of 001) [010] [011] [1](low of 101) = wait let's encode cleanly:
   * bits: 100 | 000 | 001 | 010 | 011 | 101 = 18 bits:
   * b0 = 0..7   = 100 | 000 | 01 -> 0b10000100 = 0x84? No: 100=4(bits 0..2), 000=0(bits 3..5), 001(bits 6..7=01) -> 0b01_000_100 = 0x44!
   * b1 = 8..15  = 0(bit0) | 010(bits1..3) | 011(bits4..6) | 1(bit7 of 101) -> 0b1_011_010_0 = 0xB4!
   * b2 = 16..17 = 10(bits0..1 of 101) -> 0x02! */
  static const uint8_t gif_2x2_ok[] = {
      'G', 'I', 'F', '8', '9', 'a',
      0x02u, 0x00u, 0x02u, 0x00u,
      0x91u, 0x00u, 0x00u,
      0xFFu, 0x00u, 0x00u,
      0x00u, 0xFFu, 0x00u,
      0x00u, 0x00u, 0xFFu,
      0xFFu, 0xFFu, 0xFFu,
      0x2Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u, 0x02u, 0x00u, 0x00u,
      0x02u,
      0x03u, 0x44u, 0x34u, 0x05u, 0x00u,
      0x3Bu};
  struct gif_test_heap heap;
  struct capy_image_allocator alloc;
  struct capy_image_rgba32 img;
  struct capy_image_metadata meta;
  enum capy_image_format fmt = CAPY_IMAGE_FORMAT_UNKNOWN;
  struct capy_image_limits lim;

  (void)gif_2x2;
  heap.used = 0u;
  heap.alloc_calls = 0;
  heap.free_calls = 0;
  alloc.alloc = gif_alloc;
  alloc.free = gif_free;
  alloc.user_data = &heap;

  TEST_EXPECT((capy_image_codec_features() & CAPY_IMAGE_FEATURE_GIF_DECODE) != 0u);
  TEST_EXPECT(capy_image_detect_memory(gif_2x2_ok, sizeof(gif_2x2_ok), &fmt) ==
              CAPY_IMAGE_OK);
  TEST_EXPECT(fmt == CAPY_IMAGE_FORMAT_GIF);
  TEST_EXPECT(capy_image_query_memory(gif_2x2_ok, sizeof(gif_2x2_ok), &meta) ==
              CAPY_IMAGE_OK);
  TEST_EXPECT(meta.format == CAPY_IMAGE_FORMAT_GIF && meta.width == 2u &&
              meta.height == 2u);
  TEST_EXPECT(capy_image_decode_memory(gif_2x2_ok, sizeof(gif_2x2_ok), &alloc, 0,
                                       0, &img) == CAPY_IMAGE_OK);
  TEST_EXPECT(img.width == 2u && img.height == 2u && img.pixels != 0);
  TEST_EXPECT(img.pixels[0] == 0xFFFF0000u);
  TEST_EXPECT(img.pixels[1] == 0xFF00FF00u);
  TEST_EXPECT(img.pixels[2] == 0xFF0000FFu);
  TEST_EXPECT(img.pixels[3] == 0xFFFFFFFFu);
  capy_image_rgba32_free(&img);

  capy_image_default_limits(&lim);
  lim.max_width = 1u;
  TEST_EXPECT(capy_gif_decode_memory_limited(gif_2x2_ok, sizeof(gif_2x2_ok),
                                             &alloc, &lim, &img) ==
              CAPY_IMAGE_ERR_RESOURCE_LIMIT);
  TEST_EXPECT(capy_gif_decode_memory(gif_2x2_ok, 10u, &alloc, &img) ==
              CAPY_IMAGE_ERR_TRUNCATED_DATA);
}

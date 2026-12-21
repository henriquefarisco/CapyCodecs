#include "test_image_common.h"

struct webp_test_heap {
  uint8_t storage[65536];
  size_t used;
  int alloc_calls;
  int free_calls;
};

static void *wp_t_alloc(size_t size, void *ctx) {
  struct webp_test_heap *h = (struct webp_test_heap *)ctx;
  size_t aligned = (size + 15u) & ~(size_t)15u;
  void *p;
  if (!h || aligned == 0u || aligned > sizeof(h->storage) - h->used) return 0;
  p = h->storage + h->used;
  h->used += aligned;
  h->alloc_calls++;
  return p;
}

static void wp_t_free(void *ptr, void *ctx) {
  struct webp_test_heap *h = (struct webp_test_heap *)ctx;
  (void)ptr;
  if (h) h->free_calls++;
}

void test_webp_decode(void) {
  /* 4x4 lossless VP8L (solid #11AA55, opaque alpha). */
  static const uint8_t k_webp_ll[38] = {
      0x52u, 0x49u, 0x46u, 0x46u, 0x1Eu, 0x00u, 0x00u, 0x00u, 0x57u, 0x45u,
      0x42u, 0x50u, 0x56u, 0x50u, 0x38u, 0x4Cu, 0x11u, 0x00u, 0x00u, 0x00u,
      0x2Fu, 0x03u, 0xC0u, 0x00u, 0x00u, 0x07u, 0x50u, 0xD5u, 0x46u, 0x94u,
      0xAAu, 0xFFu, 0x81u, 0x88u, 0xE8u, 0x7Fu, 0x00u, 0x00u};
  /* 16x16 lossy VP8 keyframe (ffmpeg testsrc, quality 80). */
  static const uint8_t k_webp_lossy[300] = {
      0x52u, 0x49u, 0x46u, 0x46u, 0x24u, 0x01u, 0x00u, 0x00u, 0x57u, 0x45u,
      0x42u, 0x50u, 0x56u, 0x50u, 0x38u, 0x20u, 0x18u, 0x01u, 0x00u, 0x00u,
      0x90u, 0x06u, 0x00u, 0x9Du, 0x01u, 0x2Au, 0x10u, 0x00u, 0x10u, 0x00u,
      0x01u, 0x40u, 0x26u, 0x25u, 0xB0u, 0x02u, 0x74u, 0x72u, 0x00u, 0xFBu,
      0x33u, 0xB9u, 0x25u, 0xFDu, 0x33u, 0xDFu, 0x49u, 0xE0u, 0x00u, 0xE9u,
      0x0Du, 0xFDu, 0x5Au, 0xFFu, 0x47u, 0xEAu, 0x9Du, 0x72u, 0x02u, 0xB1u,
      0x2Bu, 0x11u, 0x03u, 0x60u, 0x8Fu, 0xFDu, 0xA7u, 0x00u, 0x07u, 0xE8u,
      0x01u, 0xE6u, 0xD9u, 0xFFu, 0x61u, 0xA4u, 0x35u, 0x4Bu, 0xFFu, 0xA4u,
      0x00u, 0x00u, 0xFEu, 0xFBu, 0xA1u, 0xF6u, 0x8Cu, 0xE8u, 0x14u, 0x18u,
      0x5Du, 0xD2u, 0x6Fu, 0x61u, 0x98u, 0x63u, 0x8Du, 0x7Bu, 0x7Bu, 0x37u,
      0x9Du, 0x84u, 0xB7u, 0xBFu, 0x28u, 0xE4u, 0x0Au, 0x23u, 0x62u, 0xFEu,
      0x5Bu, 0xCBu, 0xD9u, 0xBFu, 0x62u, 0x4Du, 0xACu, 0x30u, 0xAFu, 0xA7u,
      0xFEu, 0xCEu, 0x74u, 0x34u, 0xB8u, 0xFDu, 0xB1u, 0xBEu, 0xE5u, 0x6Bu,
      0xF7u, 0x8Eu, 0x0Au, 0xDDu, 0xEAu, 0x4Fu, 0xDAu, 0xFEu, 0xA1u, 0xF1u,
      0x8Du, 0xF9u, 0xEBu, 0xF8u, 0x29u, 0x5Fu, 0x9Eu, 0xC8u, 0x95u, 0xC7u,
      0x4Eu, 0x10u, 0x5Au, 0x94u, 0x47u, 0x59u, 0xC3u, 0xD4u, 0x31u, 0x63u,
      0x7Cu, 0x75u, 0x82u, 0xDFu, 0xFEu, 0xCEu, 0x8Du, 0xFDu, 0x87u, 0x7Bu,
      0x4Au, 0x6Cu, 0x4Eu, 0xBAu, 0xA4u, 0xF2u, 0xBBu, 0x92u, 0xF7u, 0x23u,
      0x55u, 0xFBu, 0x57u, 0xFCu, 0x77u, 0xAFu, 0xADu, 0xFAu, 0x2Fu, 0x2Bu,
      0x75u, 0x96u, 0x67u, 0x5Fu, 0xFDu, 0x91u, 0xACu, 0xA8u, 0x2Du, 0x95u,
      0x61u, 0xBFu, 0xF9u, 0xA2u, 0xCFu, 0xF9u, 0xC7u, 0x91u, 0xC1u, 0xAAu,
      0xBFu, 0xFEu, 0x52u, 0xBFu, 0xFEu, 0x87u, 0x17u, 0x8Fu, 0xC9u, 0xD5u,
      0x71u, 0xDCu, 0x59u, 0xAEu, 0xA1u, 0x2Fu, 0xFCu, 0x17u, 0x8Cu, 0x42u,
      0xC7u, 0xA6u, 0x02u, 0x18u, 0x57u, 0x1Du, 0xFFu, 0x0Cu, 0xE7u, 0x14u,
      0x87u, 0xE9u, 0x90u, 0xCBu, 0xFFu, 0x52u, 0xCFu, 0x2Bu, 0x03u, 0x1Du,
      0x8Du, 0x7Bu, 0xCDu, 0x20u, 0x55u, 0xFFu, 0x8Cu, 0x0Bu, 0x2Eu, 0xFCu,
      0xFEu, 0x69u, 0xCEu, 0xCEu, 0x7Eu, 0x23u, 0x81u, 0x04u, 0x43u, 0x15u,
      0x63u, 0x27u, 0x7Eu, 0xD1u, 0x9Du, 0x3Bu, 0x7Fu, 0xFAu, 0xE1u, 0xEEu,
      0x6Au, 0x1Du, 0xD5u, 0x1Bu, 0x67u, 0xF8u, 0x66u, 0x49u, 0x37u, 0x5Fu,
      0xFBu, 0x6Du, 0xF1u, 0x0Au, 0xF6u, 0x3Cu, 0xD0u, 0xBEu, 0x80u, 0x00u};
  /* Synthetic VP8X + ALPH (raw uncompressed alpha) wrapping k_webp_lossy. */
  uint8_t vp8x_alph[12u + 18u + 8u + 257u + 1u + 288u];
  struct webp_test_heap heap;
  struct capy_image_allocator alloc;
  struct capy_image_rgba32 img;
  struct capy_image_metadata meta;
  enum capy_image_format fmt = CAPY_IMAGE_FORMAT_UNKNOWN;
  struct capy_image_limits lim;
  size_t i;
  uint32_t first, diff = 0u;
  uint32_t riff_sz;

  heap.used = 0u;
  heap.alloc_calls = 0;
  heap.free_calls = 0;
  alloc.alloc = wp_t_alloc;
  alloc.free = wp_t_free;
  alloc.user_data = &heap;

  TEST_EXPECT((capy_image_codec_features() & CAPY_IMAGE_FEATURE_WEBP_DECODE) != 0u);
  TEST_EXPECT(capy_image_detect_memory(k_webp_ll, sizeof(k_webp_ll), &fmt) ==
              CAPY_IMAGE_OK);
  TEST_EXPECT(fmt == CAPY_IMAGE_FORMAT_WEBP);
  TEST_EXPECT(capy_image_query_memory(k_webp_ll, sizeof(k_webp_ll), &meta) ==
              CAPY_IMAGE_OK);
  TEST_EXPECT(meta.format == CAPY_IMAGE_FORMAT_WEBP && meta.width == 4u &&
              meta.height == 4u);
  TEST_EXPECT(capy_image_decode_memory(k_webp_ll, sizeof(k_webp_ll), &alloc, 0,
                                       0, &img) == CAPY_IMAGE_OK);
  TEST_EXPECT(img.width == 4u && img.height == 4u && img.pixels != 0);
  for (i = 0u; i < 16u; ++i) TEST_EXPECT(img.pixels[i] == 0xFF11AA54u);
  capy_image_rgba32_free(&img);

  heap.used = 0u;
  TEST_EXPECT(capy_image_detect_memory(k_webp_lossy, sizeof(k_webp_lossy),
                                       &fmt) == CAPY_IMAGE_OK);
  TEST_EXPECT(fmt == CAPY_IMAGE_FORMAT_WEBP);
  TEST_EXPECT(capy_image_decode_memory(k_webp_lossy, sizeof(k_webp_lossy),
                                       &alloc, 0, 0, &img) == CAPY_IMAGE_OK);
  TEST_EXPECT(img.width == 16u && img.height == 16u && img.pixels != 0);
  first = img.pixels[0];
  for (i = 0u; i < 256u; ++i) {
    TEST_EXPECT((img.pixels[i] >> 24) == 0xFFu);
    if (img.pixels[i] != first) diff++;
  }
  TEST_EXPECT(diff > 16u);
  capy_image_rgba32_free(&img);

  /* Build VP8X (16x16, alpha flag) + ALPH (raw 0x80) + VP8 chunk. */
  riff_sz = (uint32_t)(sizeof(vp8x_alph) - 8u);
  vp8x_alph[0] = 'R'; vp8x_alph[1] = 'I'; vp8x_alph[2] = 'F'; vp8x_alph[3] = 'F';
  vp8x_alph[4] = (uint8_t)(riff_sz & 0xFFu);
  vp8x_alph[5] = (uint8_t)((riff_sz >> 8) & 0xFFu);
  vp8x_alph[6] = (uint8_t)((riff_sz >> 16) & 0xFFu);
  vp8x_alph[7] = (uint8_t)((riff_sz >> 24) & 0xFFu);
  vp8x_alph[8] = 'W'; vp8x_alph[9] = 'E'; vp8x_alph[10] = 'B'; vp8x_alph[11] = 'P';
  vp8x_alph[12] = 'V'; vp8x_alph[13] = 'P'; vp8x_alph[14] = '8'; vp8x_alph[15] = 'X';
  vp8x_alph[16] = 10u; vp8x_alph[17] = 0u; vp8x_alph[18] = 0u; vp8x_alph[19] = 0u;
  vp8x_alph[20] = 0x10u; /* alpha flag */
  vp8x_alph[21] = 0u; vp8x_alph[22] = 0u; vp8x_alph[23] = 0u;
  vp8x_alph[24] = 15u; vp8x_alph[25] = 0u; vp8x_alph[26] = 0u; /* w-1 = 15 */
  vp8x_alph[27] = 15u; vp8x_alph[28] = 0u; vp8x_alph[29] = 0u; /* h-1 = 15 */
  vp8x_alph[30] = 'A'; vp8x_alph[31] = 'L'; vp8x_alph[32] = 'P'; vp8x_alph[33] = 'H';
  vp8x_alph[34] = 1u; vp8x_alph[35] = 1u; vp8x_alph[36] = 0u; vp8x_alph[37] = 0u; /* 257 */
  vp8x_alph[38] = 0u; /* raw, no filter */
  for (i = 0u; i < 256u; ++i) vp8x_alph[39u + i] = (uint8_t)(i & 0xFFu);
  vp8x_alph[295] = 0u; /* pad byte for odd ALPH chunk size 257 */
  for (i = 0u; i < 288u; ++i) vp8x_alph[296u + i] = k_webp_lossy[12u + i];

  heap.used = 0u;
  TEST_EXPECT(capy_webp_decode_memory(vp8x_alph, sizeof(vp8x_alph), &alloc,
                                      &img) == CAPY_IMAGE_OK);
  TEST_EXPECT(img.width == 16u && img.height == 16u);
  TEST_EXPECT((img.pixels[0] >> 24) == 0x00u);
  TEST_EXPECT((img.pixels[128] >> 24) == 0x80u);
  TEST_EXPECT((img.pixels[255] >> 24) == 0xFFu);
  capy_image_rgba32_free(&img);

  capy_image_default_limits(&lim);
  lim.max_width = 8u;
  heap.used = 0u;
  TEST_EXPECT(capy_webp_decode_memory_limited(k_webp_lossy, sizeof(k_webp_lossy),
                                               &alloc, &lim, &img) ==
              CAPY_IMAGE_ERR_RESOURCE_LIMIT);
  TEST_EXPECT(capy_webp_decode_memory(k_webp_ll, 16u, &alloc, &img) !=
              CAPY_IMAGE_OK);
}

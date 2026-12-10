#include "../../src/video/capy_video.h"
#include "../fixtures/image/golden_image_fixtures.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct vid_test_heap {
  uint8_t buf[131072];
  size_t used;
};

static void *valloc(size_t sz, void *ctx) {
  struct vid_test_heap *h = (struct vid_test_heap *)ctx;
  size_t al = (sz + 15u) & ~(size_t)15u;
  void *p;
  if (!h || al == 0u || al > sizeof(h->buf) - h->used) return 0;
  p = h->buf + h->used;
  h->used += al;
  return p;
}

static void vfree(void *p, void *ctx) {
  (void)p;
  (void)ctx;
}

static void put_u32le(uint8_t *dst, uint32_t v) {
  dst[0] = (uint8_t)(v & 0xFFu);
  dst[1] = (uint8_t)((v >> 8) & 0xFFu);
  dst[2] = (uint8_t)((v >> 16) & 0xFFu);
  dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

int main(void) {
  struct vid_test_heap heap;
  struct capy_image_allocator alloc;
  struct capy_video_info info;
  struct capy_video_frame frame0, frame1;
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  int fail = 0;

  heap.used = 0u;
  alloc.alloc = valloc;
  alloc.free = vfree;
  alloc.user_data = &heap;

  if (capy_video_abi_version() != CAPY_VIDEO_ABI_VERSION) { fail++; fprintf(stderr, "abi fail\n"); }

  /* 1. Y4M 2-frame stream with distinct Y planes */
  {
    static const uint8_t y4m[] =
        "YUV4MPEG2 W2 H2 F10:1 Ip C420jpeg\n"
        "FRAME\n"
        "\x10\x10\x10\x10\x80\x80"
        "FRAME\n"
        "\xEB\xEB\xEB\xEB\x80\x80";
    if (capy_video_detect_memory(y4m, sizeof(y4m) - 1u, &fmt) != CAPY_VIDEO_OK ||
        fmt != CAPY_VIDEO_FORMAT_Y4M) { fail++; fprintf(stderr, "y4m detect fail\n"); }
    if (capy_video_probe_memory(y4m, sizeof(y4m) - 1u, 0, &info) != CAPY_VIDEO_OK ||
        info.width != 2u || info.height != 2u || info.frame_count != 2u ||
        info.default_delay_ms != 100u) { fail++; fprintf(stderr, "y4m probe fail\n"); }
    if (capy_video_decode_frame(y4m, sizeof(y4m) - 1u, 0u, &alloc, 0, &frame0) !=
            CAPY_VIDEO_OK ||
        capy_video_decode_frame(y4m, sizeof(y4m) - 1u, 1u, &alloc, 0, &frame1) !=
            CAPY_VIDEO_OK ||
        frame0.pixels[0] == frame1.pixels[0]) { fail++; fprintf(stderr, "y4m dec fail\n"); }
    capy_video_frame_free(&frame0);
    capy_video_frame_free(&frame1);
  }

  /* 2. Animated 2-frame GIF */
  {
    static const uint8_t anim_gif[] = {
        'G', 'I', 'F', '8', '9', 'a',
        0x01u, 0x00u, 0x01u, 0x00u, 0x80u, 0x00u, 0x00u,
        0xFFu, 0x00u, 0x00u, /* 0: red */
        0x00u, 0x00u, 0xFFu, /* 1: blue */
        0x21u, 0xF9u, 0x04u, 0x00u, 0x05u, 0x00u, 0x00u, 0x00u, /* delay 50ms */
        0x2Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x01u, 0x00u, 0x00u,
        0x02u, 0x02u, 0x44u, 0x01u, 0x00u, /* clear(4), 0, eoi(5) -> 0x44, 0x01? wait: 4(100),0(000),5(101): 9bits -> b0=0x44, b1=0x0A? Let's encode 4,0,5: 100|000|10 + 1 -> 0x84? Wait: bits 0..2=100(4), 3..5=000(0), 6..7=01(low2 of 5=101), b1=0x01(bit2 of 5)! Yes: 01_000_100=0x44, b1=0x01! */
        0x21u, 0xF9u, 0x04u, 0x00u, 0x08u, 0x00u, 0x00u, 0x00u, /* delay 80ms */
        0x2Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x01u, 0x00u, 0x00u,
        0x02u, 0x02u, 0x4Cu, 0x01u, 0x00u, /* clear(4=100), 1(001), 5(101) -> 01_001_100 = 0x4C, b1=0x01 */
        0x3Bu};
    if (capy_video_probe_memory(anim_gif, sizeof(anim_gif), 0, &info) !=
            CAPY_VIDEO_OK ||
        info.format != CAPY_VIDEO_FORMAT_GIF_ANIM || info.frame_count != 2u) {
      fail++; fprintf(stderr, "gif probe fail\n");
    }
    if (capy_video_decode_frame(anim_gif, sizeof(anim_gif), 0u, &alloc, 0,
                                &frame0) != CAPY_VIDEO_OK ||
        frame0.pixels[0] != 0xFFFF0000u || frame0.delay_ms != 50u) {
      fail++; fprintf(stderr, "gif f0 fail\n");
    }
    if (capy_video_decode_frame(anim_gif, sizeof(anim_gif), 1u, &alloc, 0,
                                &frame1) != CAPY_VIDEO_OK ||
        frame1.pixels[0] != 0xFF0000FFu || frame1.delay_ms != 80u) {
      fail++; fprintf(stderr, "gif f1 fail\n");
    }
    capy_video_frame_free(&frame0);
    capy_video_frame_free(&frame1);
  }

  /* 3. MJPEG 2-frame stream built from golden JPEG fixtures */
  {
    uint8_t mjpeg[1024];
    size_t j1 = sizeof(test_fixture_jpeg_1x1_rgb);
    size_t j2 = sizeof(test_fixture_jpeg_1x1_grayscale);
    memcpy(mjpeg, test_fixture_jpeg_1x1_rgb, j1);
    memcpy(mjpeg + j1, test_fixture_jpeg_1x1_grayscale, j2);
    if (capy_video_probe_memory(mjpeg, j1 + j2, 0, &info) != CAPY_VIDEO_OK ||
        info.format != CAPY_VIDEO_FORMAT_MJPEG || info.frame_count != 2u) {
      fail++; fprintf(stderr, "mjpeg probe fail fc=%u\n", info.frame_count);
    }
    if (capy_video_decode_frame(mjpeg, j1 + j2, 1u, &alloc, 0, &frame1) !=
            CAPY_VIDEO_OK ||
        frame1.width != 1u || frame1.height != 1u) {
      fail++; fprintf(stderr, "mjpeg dec fail\n");
    }
    if (capy_video_decode_frame(mjpeg, j1 + j2, 2u, &alloc, 0, &frame1) !=
        CAPY_VIDEO_ERR_EOF) {
      fail++; fprintf(stderr, "mjpeg eof fail\n");
    }
    capy_video_frame_free(&frame1);
  }

  /* 4. AVI-MJPEG container wrapping two JPEG frames */
  {
    uint8_t avi[2048];
    size_t j1 = sizeof(test_fixture_jpeg_1x1_rgb);
    size_t j1p = (j1 + 1u) & ~(size_t)1u;
    size_t avih_sz = 56u;
    size_t hdrl_payload = 4u + 8u + avih_sz;
    size_t movi_payload = 4u + 2u * (8u + j1p);
    size_t pos = 0u;
    memset(avi, 0, sizeof(avi));
    memcpy(avi + pos, "RIFF", 4); put_u32le(avi + pos + 4, (uint32_t)(4u + 8u + hdrl_payload + 8u + movi_payload));
    memcpy(avi + pos + 8, "AVI ", 4); pos += 12u;
    memcpy(avi + pos, "LIST", 4); put_u32le(avi + pos + 4, (uint32_t)hdrl_payload);
    memcpy(avi + pos + 8, "hdrl", 4); pos += 12u;
    memcpy(avi + pos, "avih", 4); put_u32le(avi + pos + 4, (uint32_t)avih_sz);
    put_u32le(avi + pos + 8, 50000u);     /* 20 fps */
    put_u32le(avi + pos + 8 + 32, 1u);
    put_u32le(avi + pos + 8 + 36, 1u);
    pos += 8u + avih_sz;
    memcpy(avi + pos, "LIST", 4); put_u32le(avi + pos + 4, (uint32_t)movi_payload);
    memcpy(avi + pos + 8, "movi", 4); pos += 12u;
    memcpy(avi + pos, "00dc", 4); put_u32le(avi + pos + 4, (uint32_t)j1);
    memcpy(avi + pos + 8, test_fixture_jpeg_1x1_rgb, j1); pos += 8u + j1p;
    memcpy(avi + pos, "00dc", 4); put_u32le(avi + pos + 4, (uint32_t)j1);
    memcpy(avi + pos + 8, test_fixture_jpeg_1x1_rgb, j1); pos += 8u + j1p;

    if (capy_video_probe_memory(avi, pos, 0, &info) != CAPY_VIDEO_OK ||
        info.format != CAPY_VIDEO_FORMAT_AVI_MJPEG || info.frame_count != 2u ||
        info.default_delay_ms != 50u) fail++;
    if (capy_video_decode_frame(avi, pos, 1u, &alloc, 0, &frame1) !=
            CAPY_VIDEO_OK ||
        frame1.delay_ms != 50u || frame1.width != 1u) fail++;
    capy_video_frame_free(&frame1);
  }

  fprintf(stderr, "[test_video_contracts] failures=%d\n", fail);
  return fail == 0 ? 0 : 1;
}

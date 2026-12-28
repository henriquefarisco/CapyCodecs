/*
 * Negative, malformed, and boundary unit tests for decoupled WebM A_VORBIS
 * decoder (src/audio/webm_vorbis.c).
 */
#include "webm_vorbis.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(expr)                                                            \
  do {                                                                         \
    if (!(expr)) {                                                             \
      fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);                  \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

static void *test_alloc(size_t n, void *u) { (void)u; return malloc(n ? n : 1u); }
static void test_free(void *p, void *u) { (void)u; free(p); }

static size_t put_elem(uint8_t *b, size_t p, uint32_t id, const uint8_t *pl, size_t len) {
  if (id > 0xFFFFFFu) { b[p++] = (uint8_t)(id >> 24); b[p++] = (uint8_t)(id >> 16); b[p++] = (uint8_t)(id >> 8); b[p++] = (uint8_t)id; }
  else if (id > 0xFFFFu) { b[p++] = (uint8_t)(id >> 16); b[p++] = (uint8_t)(id >> 8); b[p++] = (uint8_t)id; }
  else if (id > 0xFFu) { b[p++] = (uint8_t)(id >> 8); b[p++] = (uint8_t)id; }
  else b[p++] = (uint8_t)id;
  if (len < 127u) {
    b[p++] = (uint8_t)(0x80u | len);
  } else {
    b[p++] = (uint8_t)(0x40u | (len >> 8));
    b[p++] = (uint8_t)(len & 0xFFu);
  }
  if (len && pl) memcpy(b + p, pl, len);
  return p + len;
}

static size_t build_ebml_hdr(uint8_t *b) {
  static const uint8_t doc[4] = {'w', 'e', 'b', 'm'};
  uint8_t inner[16];
  size_t ip = put_elem(inner, 0u, 0x4282u, doc, 4u);
  return put_elem(b, 0u, 0x1A45DFA3u, inner, ip);
}

static size_t build_webm_with_codec(uint8_t *out, const char *codec_id,
                                    const uint8_t *cp, size_t cp_len) {
  uint8_t entry[256], tracks[300], seg[340];
  uint8_t tnum = 1u, ttype = 2u;
  size_t ep = 0u, tp = 0u, sp = 0u, p = build_ebml_hdr(out);
  ep = put_elem(entry, ep, 0xD7u, &tnum, 1u);
  ep = put_elem(entry, ep, 0x83u, &ttype, 1u);
  ep = put_elem(entry, ep, 0x86u, (const uint8_t *)codec_id, strlen(codec_id));
  if (cp && cp_len) ep = put_elem(entry, ep, 0x63A2u, cp, cp_len);
  tp = put_elem(tracks, tp, 0xAEu, entry, ep);
  sp = put_elem(seg, sp, 0x1654AE6Bu, tracks, tp);
  p += put_elem(out + p, 0u, 0x18538067u, seg, sp);
  return p;
}

int main(void) {
  struct capy_audio_allocator al = { test_alloc, test_free, NULL };
  struct capy_audio_limits lim;
  struct capy_audio_metadata meta;
  struct capy_audio_pcm pcm;
  uint8_t buf[512];
  size_t n;

  capy_audio_default_limits(&lim);
  CHECK(capy_webm_vorbis_codec_supported() == 1);

  /* Invalid arguments / short / non-EBML */
  CHECK(capy_webm_vorbis_query_memory(NULL, 0u, &lim, &meta) == CAPY_AUDIO_ERR_INVALID_ARGUMENT);
  CHECK(capy_webm_vorbis_query_memory(buf, 4u, &lim, &meta) == CAPY_AUDIO_ERR_TRUNCATED_DATA);
  memset(buf, 0x41, 32u);
  CHECK(capy_webm_vorbis_query_memory(buf, 32u, &lim, &meta) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
  CHECK(capy_webm_vorbis_decode_memory(buf, 32u, &al, &lim, &pcm) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);

  /* WebM with A_OPUS (not Vorbis) must fail closed */
  n = build_webm_with_codec(buf, "A_OPUS", (const uint8_t *)"OpusHead123456", 14u);
  CHECK(capy_webm_vorbis_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
  CHECK(capy_webm_vorbis_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);

  /* WebM with A_VORBIS but missing CodecPrivate */
  n = build_webm_with_codec(buf, "A_VORBIS", NULL, 0u);
  CHECK(capy_webm_vorbis_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);

  /* WebM with A_VORBIS and malformed Xiph CodecPrivate (count != 2) */
  {
    uint8_t bad_cp[32];
    memset(bad_cp, 0, sizeof(bad_cp));
    bad_cp[0] = 1u; /* wrong packet count */
    n = build_webm_with_codec(buf, "A_VORBIS", bad_cp, sizeof(bad_cp));
    CHECK(capy_webm_vorbis_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
  }

  /* WebM with A_VORBIS and truncated Xiph lengths */
  {
    uint8_t bad_cp[12] = { 2u, 200u, 200u, 1, 'v', 'o', 'r', 'b', 'i', 's', 0, 0 };
    n = build_webm_with_codec(buf, "A_VORBIS", bad_cp, sizeof(bad_cp));
    CHECK(capy_webm_vorbis_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_ERR_CORRUPT_DATA);
  }

  /* WebM with A_VORBIS and 3 short Xiph packets failing Vorbis ID check */
  {
    uint8_t bad_cp[30];
    bad_cp[0] = 2u; bad_cp[1] = 8u; bad_cp[2] = 8u;
    memcpy(bad_cp + 3u, "Xvorbis!Yvorbis!Zvorbis!123", 27u);
    n = build_webm_with_codec(buf, "A_VORBIS", bad_cp, sizeof(bad_cp));
    CHECK(capy_webm_vorbis_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
    CHECK(capy_webm_vorbis_decode_memory(buf, n, &al, &lim, &pcm) == CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT);
  }

  /* Resource limit check */
  lim.max_input_bytes = 8u;
  CHECK(capy_webm_vorbis_query_memory(buf, n, &lim, &meta) == CAPY_AUDIO_ERR_RESOURCE_LIMIT);

  printf("[test_webm_vorbis] failures=%d\n", failures);
  return failures ? 1 : 0;
}

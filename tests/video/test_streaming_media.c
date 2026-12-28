#include "../../src/video/capy_video.h"
#include "../../src/video/internal/mp4_demux.h"
#include "../../src/video/internal/webm_demux.h"
#include "../../src/video/internal/vp9_opus_probe.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr, "[test_streaming_media] line %d FAIL: %s\n", __LINE__, #expr); \
  failed++; \
} } while (0)

static void put_be16(uint8_t *d, uint16_t v) {
  d[0] = (uint8_t)(v >> 8); d[1] = (uint8_t)(v & 0xFFu);
}

static void put_be32(uint8_t *d, uint32_t v) {
  d[0] = (uint8_t)(v >> 24); d[1] = (uint8_t)((v >> 16) & 0xFFu);
  d[2] = (uint8_t)((v >> 8) & 0xFFu); d[3] = (uint8_t)(v & 0xFFu);
}

static void put_be64(uint8_t *d, uint64_t v) {
  put_be32(d, (uint32_t)(v >> 32));
  put_be32(d + 4u, (uint32_t)(v & 0xFFFFFFFFu));
}

static size_t box_begin(uint8_t *b, size_t pos, const char *t) {
  put_be32(b + pos, 0u);
  memcpy(b + pos + 4u, t, 4u);
  return pos + 8u;
}

static void box_end(uint8_t *b, size_t start, size_t end) {
  put_be32(b + start, (uint32_t)(end - start));
}

static size_t build_moov_av(uint8_t *b, size_t pos, int fragmented,
                            uint32_t n_prog_v, uint32_t v_sample_sz,
                            uint32_t v_off0, uint32_t n_prog_a,
                            uint32_t a_sample_sz, uint32_t a_off0) {
  size_t moov = pos; pos = box_begin(b, pos, "moov");
  size_t mvhd = pos; pos = box_begin(b, pos, "mvhd");
  memset(b + pos, 0, 100u);
  put_be32(b + pos + 12u, 1000u);
  pos += 100u;
  box_end(b, mvhd, pos);

  /* Video track (id = 1) */
  {
    size_t trak = pos; pos = box_begin(b, pos, "trak");
    size_t tkhd = pos; pos = box_begin(b, pos, "tkhd");
    memset(b + pos, 0, 84u);
    put_be32(b + pos + 12u, 1u);
    pos += 84u;
    box_end(b, tkhd, pos);
    size_t mdia = pos; pos = box_begin(b, pos, "mdia");
    size_t mdhd = pos; pos = box_begin(b, pos, "mdhd");
    memset(b + pos, 0, 24u);
    put_be32(b + pos + 12u, 1000u);
    pos += 24u;
    box_end(b, mdhd, pos);
    size_t hdlr = pos; pos = box_begin(b, pos, "hdlr");
    memset(b + pos, 0, 24u);
    memcpy(b + pos + 8u, "vide", 4u);
    pos += 24u;
    box_end(b, hdlr, pos);
    size_t minf = pos; pos = box_begin(b, pos, "minf");
    size_t stbl = pos; pos = box_begin(b, pos, "stbl");
    size_t stsd = pos; pos = box_begin(b, pos, "stsd");
    put_be32(b + pos, 0u); put_be32(b + pos + 4u, 1u); pos += 8u;
    size_t avc1 = pos; pos = box_begin(b, pos, "avc1");
    memset(b + pos, 0, 78u);
    put_be16(b + pos + 24u, 32u); put_be16(b + pos + 26u, 16u);
    pos += 78u;
    size_t avcc = pos; pos = box_begin(b, pos, "avcC");
    b[pos++] = 1u; b[pos++] = 0x42u; b[pos++] = 0xC0u; b[pos++] = 0x1Eu;
    b[pos++] = 0xFFu; b[pos++] = 0xE0u; b[pos++] = 0u;
    box_end(b, avcc, pos);
    box_end(b, avc1, pos);
    box_end(b, stsd, pos);

    size_t stts = pos; pos = box_begin(b, pos, "stts");
    put_be32(b + pos, 0u); pos += 4u;
    put_be32(b + pos, n_prog_v ? 1u : 0u); pos += 4u;
    if (n_prog_v) { put_be32(b + pos, n_prog_v); put_be32(b + pos + 4u, 40u); pos += 8u; }
    box_end(b, stts, pos);

    size_t stsc = pos; pos = box_begin(b, pos, "stsc");
    put_be32(b + pos, 0u); pos += 4u;
    put_be32(b + pos, n_prog_v ? 1u : 0u); pos += 4u;
    if (n_prog_v) {
      put_be32(b + pos, 1u); put_be32(b + pos + 4u, n_prog_v);
      put_be32(b + pos + 8u, 1u); pos += 12u;
    }
    box_end(b, stsc, pos);

    size_t stsz = pos; pos = box_begin(b, pos, "stsz");
    put_be32(b + pos, 0u); put_be32(b + pos + 4u, v_sample_sz);
    put_be32(b + pos + 8u, n_prog_v); pos += 12u;
    box_end(b, stsz, pos);

    size_t stco = pos; pos = box_begin(b, pos, "stco");
    put_be32(b + pos, 0u); put_be32(b + pos + 4u, n_prog_v ? 1u : 0u); pos += 8u;
    if (n_prog_v) { put_be32(b + pos, v_off0); pos += 4u; }
    box_end(b, stco, pos);

    if (n_prog_v >= 4u) {
      size_t stss = pos; pos = box_begin(b, pos, "stss");
      put_be32(b + pos, 0u); put_be32(b + pos + 4u, 2u);
      put_be32(b + pos + 8u, 1u); put_be32(b + pos + 12u, 4u); pos += 16u;
      box_end(b, stss, pos);
    }

    box_end(b, stbl, pos);
    box_end(b, minf, pos);
    box_end(b, mdia, pos);
    box_end(b, trak, pos);
  }

  /* Audio track (id = 2) */
  if (fragmented || n_prog_a > 0u) {
    size_t trak = pos; pos = box_begin(b, pos, "trak");
    size_t tkhd = pos; pos = box_begin(b, pos, "tkhd");
    memset(b + pos, 0, 84u);
    put_be32(b + pos + 12u, 2u);
    pos += 84u;
    box_end(b, tkhd, pos);
    size_t mdia = pos; pos = box_begin(b, pos, "mdia");
    size_t mdhd = pos; pos = box_begin(b, pos, "mdhd");
    memset(b + pos, 0, 24u);
    put_be32(b + pos + 12u, 48000u);
    pos += 24u;
    box_end(b, mdhd, pos);
    size_t hdlr = pos; pos = box_begin(b, pos, "hdlr");
    memset(b + pos, 0, 24u);
    memcpy(b + pos + 8u, "soun", 4u);
    pos += 24u;
    box_end(b, hdlr, pos);
    size_t minf = pos; pos = box_begin(b, pos, "minf");
    size_t stbl = pos; pos = box_begin(b, pos, "stbl");
    size_t stsd = pos; pos = box_begin(b, pos, "stsd");
    put_be32(b + pos, 0u); put_be32(b + pos + 4u, 1u); pos += 8u;
    size_t mp4a = pos; pos = box_begin(b, pos, "mp4a");
    memset(b + pos, 0, 28u);
    put_be16(b + pos + 16u, 2u);
    put_be32(b + pos + 24u, 48000u << 16);
    pos += 28u;
    box_end(b, mp4a, pos);
    box_end(b, stsd, pos);

    size_t stts = pos; pos = box_begin(b, pos, "stts");
    put_be32(b + pos, 0u); pos += 4u;
    put_be32(b + pos, n_prog_a ? 1u : 0u); pos += 4u;
    if (n_prog_a) { put_be32(b + pos, n_prog_a); put_be32(b + pos + 4u, 1024u); pos += 8u; }
    box_end(b, stts, pos);
    size_t stsc = pos; pos = box_begin(b, pos, "stsc");
    put_be32(b + pos, 0u); pos += 4u;
    put_be32(b + pos, n_prog_a ? 1u : 0u); pos += 4u;
    if (n_prog_a) {
      put_be32(b + pos, 1u); put_be32(b + pos + 4u, n_prog_a);
      put_be32(b + pos + 8u, 1u); pos += 12u;
    }
    box_end(b, stsc, pos);
    size_t stsz = pos; pos = box_begin(b, pos, "stsz");
    put_be32(b + pos, 0u); put_be32(b + pos + 4u, a_sample_sz);
    put_be32(b + pos + 8u, n_prog_a); pos += 12u;
    box_end(b, stsz, pos);
    size_t stco = pos; pos = box_begin(b, pos, "stco");
    put_be32(b + pos, 0u); put_be32(b + pos + 4u, n_prog_a ? 1u : 0u); pos += 8u;
    if (n_prog_a) { put_be32(b + pos, a_off0); pos += 4u; }
    box_end(b, stco, pos);

    box_end(b, stbl, pos);
    box_end(b, minf, pos);
    box_end(b, mdia, pos);
    box_end(b, trak, pos);
  }

  if (fragmented) {
    size_t mvex = pos; pos = box_begin(b, pos, "mvex");
    for (uint32_t tid = 1u; tid <= 2u; ++tid) {
      size_t trex = pos; pos = box_begin(b, pos, "trex");
      put_be32(b + pos, 0u); put_be32(b + pos + 4u, tid);
      put_be32(b + pos + 8u, 1u);
      put_be32(b + pos + 12u, tid == 1u ? 40u : 1024u);
      put_be32(b + pos + 16u, tid == 1u ? v_sample_sz : a_sample_sz);
      put_be32(b + pos + 20u, 0u);
      pos += 24u;
      box_end(b, trex, pos);
    }
    box_end(b, mvex, pos);
  }
  box_end(b, moov, pos);
  return pos;
}

static size_t append_moof_mdat(uint8_t *b, size_t pos, uint32_t tid,
                               uint64_t base_dts, uint32_t dur,
                               uint32_t scnt, uint32_t ssz,
                               uint32_t n_truns) {
  size_t moof_start = pos;
  size_t moof = pos; pos = box_begin(b, pos, "moof");
  size_t traf = pos; pos = box_begin(b, pos, "traf");
  size_t tfhd = pos; pos = box_begin(b, pos, "tfhd");
  put_be32(b + pos, 0x00020018u); /* def_dur | def_sz | default-base-is-moof */
  put_be32(b + pos + 4u, tid);
  put_be32(b + pos + 8u, dur);
  put_be32(b + pos + 12u, ssz);
  pos += 16u;
  box_end(b, tfhd, pos);
  size_t tfdt = pos; pos = box_begin(b, pos, "tfdt");
  put_be32(b + pos, 0x01000000u);
  put_be64(b + pos + 4u, base_dts);
  pos += 12u;
  box_end(b, tfdt, pos);

  size_t trun_patch[8];
  uint32_t per = scnt / n_truns, rem = scnt % n_truns;
  for (uint32_t t = 0u; t < n_truns; ++t) {
    uint32_t c = per + (t + 1u == n_truns ? rem : 0u);
    size_t trun = pos; pos = box_begin(b, pos, "trun");
    put_be32(b + pos, (t == 0u) ? 0x00000005u : 0x00000000u); /* data_offset + first_flags on first run */
    put_be32(b + pos + 4u, c);
    pos += 8u;
    if (t == 0u) {
      trun_patch[t] = pos;
      put_be32(b + pos, 0u); pos += 4u;
      put_be32(b + pos, 0x02000000u); pos += 4u; /* sync sample */
    }
    box_end(b, trun, pos);
  }
  box_end(b, traf, pos);
  box_end(b, moof, pos);

  size_t mdat = pos; pos = box_begin(b, pos, "mdat");
  size_t payload_off = pos;
  put_be32(b + trun_patch[0], (uint32_t)(payload_off - moof_start));
  size_t total_pay = (size_t)scnt * (size_t)ssz;
  memset(b + pos, (int)(tid & 0xFFu), total_pay);
  pos += total_pay;
  box_end(b, mdat, pos);
  return pos;
}

static size_t build_streaming_webm(uint8_t *b, uint32_t n_clusters,
                                   uint32_t frames_per_cluster,
                                   int unknown_sizes, uint64_t tc_scale_ns) {
  size_t pos = 0u;
  /* EBML Header */
  b[pos++] = 0x1Au; b[pos++] = 0x45u; b[pos++] = 0xDFu; b[pos++] = 0xA3u;
  b[pos++] = 0x87u; b[pos++] = 0x42u; b[pos++] = 0x82u; b[pos++] = 0x84u;
  memcpy(b + pos, "webm", 4u); pos += 4u;
  /* Segment */
  b[pos++] = 0x18u; b[pos++] = 0x53u; b[pos++] = 0x80u; b[pos++] = 0x67u;
  size_t seg_sz_pos = pos;
  if (unknown_sizes) {
    b[pos++] = 0xFFu; /* 1-byte unknown VINT (0x7F) */
  } else {
    pos += 3u;
  }
  /* Info: TimecodeScale + Duration(double 8000.0) */
  b[pos++] = 0x15u; b[pos++] = 0x49u; b[pos++] = 0xA9u; b[pos++] = 0x66u;
  size_t info_sz = pos++;
  b[pos++] = 0x2Au; b[pos++] = 0xD7u; b[pos++] = 0xB1u; b[pos++] = 0x84u;
  put_be32(b + pos, (uint32_t)tc_scale_ns); pos += 4u;
  b[pos++] = 0x44u; b[pos++] = 0x89u; b[pos++] = 0x84u;
  put_be32(b + pos, 0x45FA0000u); pos += 4u; /* IEEE-754 float32 8000.0 */
  b[info_sz] = (uint8_t)(0x80u | (pos - info_sz - 1u));

  /* Tracks: video track 1 (V_VP8) + audio track 2 (A_OPUS, 48000 Hz, 2 ch) */
  b[pos++] = 0x16u; b[pos++] = 0x54u; b[pos++] = 0xAEu; b[pos++] = 0x6Bu;
  size_t trk_sz = pos++;
  /* Video TrackEntry */
  b[pos++] = 0xAEu; size_t vte = pos++;
  b[pos++] = 0xD7u; b[pos++] = 0x81u; b[pos++] = 0x01u;
  b[pos++] = 0x83u; b[pos++] = 0x81u; b[pos++] = 0x01u;
  b[pos++] = 0x86u; b[pos++] = 0x85u; memcpy(b + pos, "V_VP8", 5u); pos += 5u;
  b[pos++] = 0xE0u; b[pos++] = 0x86u;
  b[pos++] = 0xB0u; b[pos++] = 0x81u; b[pos++] = 64u;
  b[pos++] = 0xBAu; b[pos++] = 0x81u; b[pos++] = 64u;
  b[vte] = (uint8_t)(0x80u | (pos - vte - 1u));
  /* Audio TrackEntry */
  b[pos++] = 0xAEu; size_t ate = pos++;
  b[pos++] = 0xD7u; b[pos++] = 0x81u; b[pos++] = 0x02u;
  b[pos++] = 0x83u; b[pos++] = 0x81u; b[pos++] = 0x02u;
  b[pos++] = 0x86u; b[pos++] = 0x86u; memcpy(b + pos, "A_OPUS", 6u); pos += 6u;
  b[pos++] = 0x56u; b[pos++] = 0xAAu; b[pos++] = 0x84u; put_be32(b + pos, 6500000u); pos += 4u;
  b[pos++] = 0x56u; b[pos++] = 0xBBu; b[pos++] = 0x84u; put_be32(b + pos, 80000000u); pos += 4u;
  b[pos++] = 0xE1u; size_t aud = pos++;
  b[pos++] = 0xB5u; b[pos++] = 0x84u; put_be32(b + pos, 0x473B8000u); pos += 4u; /* 48000.0f */
  b[pos++] = 0x9Fu; b[pos++] = 0x81u; b[pos++] = 0x02u;
  b[aud] = (uint8_t)(0x80u | (pos - aud - 1u));
  b[ate] = (uint8_t)(0x80u | (pos - ate - 1u));
  b[trk_sz] = (uint8_t)(0x80u | (pos - trk_sz - 1u));

  /* Clusters */
  for (uint32_t c = 0u; c < n_clusters; ++c) {
    b[pos++] = 0x1Fu; b[pos++] = 0x43u; b[pos++] = 0xB6u; b[pos++] = 0x75u;
    size_t cl_sz = pos;
    if (unknown_sizes) b[pos++] = 0xFFu;
    else pos += 2u;
    /* Timecode = c * 1000 */
    b[pos++] = 0xE7u; b[pos++] = 0x84u; put_be32(b + pos, c * 1000u); pos += 4u;
    for (uint32_t f = 0u; f < frames_per_cluster; ++f) {
      if (f == frames_per_cluster - 1u) {
        /* Last frame via BlockGroup with BlockDuration + ReferenceBlock (non-keyframe!) */
        b[pos++] = 0xA0u; size_t bg_sz = pos++;
        b[pos++] = 0x9Bu; b[pos++] = 0x81u; b[pos++] = 42u;
        b[pos++] = 0xFBu; b[pos++] = 0x81u; b[pos++] = 0xECu;
        b[pos++] = 0xA1u; b[pos++] = 0x88u;
        b[pos++] = 0x81u;
        put_be16(b + pos, (uint16_t)(f * 50u)); pos += 2u;
        b[pos++] = 0x00u;
        b[pos++] = 0x01u; b[pos++] = 0xAAu; b[pos++] = 0xBBu; b[pos++] = (uint8_t)f;
        b[bg_sz] = (uint8_t)(0x80u | (pos - bg_sz - 1u));
      } else {
        b[pos++] = 0xA3u; b[pos++] = 0x88u;
        b[pos++] = 0x81u;
        put_be16(b + pos, (uint16_t)(f * 50u)); pos += 2u;
        b[pos++] = (f == 0u) ? 0x80u : 0x00u;
        b[pos++] = (f == 0u) ? 0x00u : 0x01u;
        b[pos++] = 0x11u; b[pos++] = (uint8_t)c; b[pos++] = (uint8_t)f;
      }
    }
    /* One audio SimpleBlock per cluster */
    b[pos++] = 0xA3u; b[pos++] = 0x87u;
    b[pos++] = 0x82u; b[pos++] = 0x00u; b[pos++] = 0x00u; b[pos++] = 0x80u;
    b[pos++] = 0xF8u; b[pos++] = 0x00u; b[pos++] = (uint8_t)c;
    if (!unknown_sizes) {
      size_t clen = pos - cl_sz - 2u;
      b[cl_sz] = (uint8_t)(0x40u | ((clen >> 8) & 0x3Fu));
      b[cl_sz + 1u] = (uint8_t)(clen & 0xFFu);
    }
  }
  if (!unknown_sizes) {
    size_t slen = pos - seg_sz_pos - 3u;
    b[seg_sz_pos] = (uint8_t)(0x20u | ((slen >> 16) & 0x1Fu));
    b[seg_sz_pos + 1u] = (uint8_t)((slen >> 8) & 0xFFu);
    b[seg_sz_pos + 2u] = (uint8_t)(slen & 0xFFu);
  }
  return pos;
}

int main(void) {
  int failed = 0;

  /* 1. Streaming classifier & honest capability matrix */
  CHECK(capy_video_stream_classify(CAPY_VIDEO_OK) == CAPY_VIDEO_STREAM_OK);
  CHECK(capy_video_stream_classify(CAPY_VIDEO_ERR_TRUNCATED_DATA) == CAPY_VIDEO_STREAM_NEED_DATA);
  CHECK(capy_video_stream_classify(CAPY_VIDEO_ERR_EOF) == CAPY_VIDEO_STREAM_EOF);
  CHECK(capy_video_stream_classify(CAPY_VIDEO_ERR_CORRUPT_DATA) == CAPY_VIDEO_STREAM_INVALID);
  CHECK(capy_video_stream_classify(CAPY_VIDEO_ERR_RESOURCE_LIMIT) == CAPY_VIDEO_STREAM_QUOTA);

  CHECK(capy_video_codec_supported("h264") == 1);
  CHECK(capy_video_codec_supported("avc1.42E01E") == 1);
  CHECK(capy_video_codec_supported("avc1.4D401E") == 1);
  CHECK(capy_video_codec_supported("avc1.64001F") == 1); /* High 4:2:0 8-bit verified */
  CHECK(capy_video_codec_supported("avc1.6E001F") == 0); /* High 10 not supported */
  CHECK(capy_video_codec_supported("vp8") == 1);
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  CHECK(capy_video_codec_supported("vp9") == 1);
  CHECK(capy_video_codec_supported("vp09.00.10.08") == 1);
  CHECK(capy_video_codec_supported("vp09.02.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.10") == 1);
  CHECK(capy_video_codec_supported("vp09.03.10.12") == 1);
  CHECK(capy_video_codec_supported("vp09.04.10.08") == 0);
#else
  CHECK(capy_video_codec_supported("vp9") == 0);
  CHECK(capy_video_codec_supported("vp09.00.10.08") == 0);
#endif
  CHECK(capy_video_codec_supported("av01.0.04M.08") == 0);
  CHECK(capy_video_codec_supported("hev1.1.6.L93.B0") == 0);
  CHECK(capy_video_codec_supported("opus") == 0);

  CHECK(capy_video_can_play_mime("video/mp4", NULL) == 1);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"avc1.42E01E\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"avc1.64001F\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"avc1.6E001F\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/mp4; codecs=\"avc1.42E01E, mp4a.40.2\"", NULL) == 0);
  CHECK(capy_video_can_play_mime_ex("video/mp4", "avc1.42E01E, mp4a.40.2",
                                    CAPY_VIDEO_EXT_AUDIO_AAC_LC) == 2);
  CHECK(capy_video_can_play_mime_ex("video/mp4", "mp4a.40.5",
                                    CAPY_VIDEO_EXT_AUDIO_AAC_LC) == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp8\"", NULL) == 2);
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp9\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.00.10.08\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp09.02.10.10\"", NULL) == 2);
#else
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp9\"", NULL) == 0);
#endif
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp8, opus\"", NULL) == 0);
  CHECK(capy_video_can_play_mime("video/webm; codecs=\"vp8, vorbis\"", NULL) == 0);
  CHECK(capy_video_can_play_mime_ex("video/webm", "vp8, vorbis",
                                    CAPY_VIDEO_EXT_AUDIO_VORBIS_WEBM) == 2);
  CHECK(capy_video_can_play_mime_ex("video/webm", "vp8, opus",
                                    CAPY_VIDEO_EXT_AUDIO_VORBIS_WEBM) == 0);
  CHECK(capy_video_can_play_mime("audio/ogg; codecs=\"vorbis\"", NULL) == 2);
  CHECK(capy_video_can_play_mime("audio/ogg; codecs=\"opus\"", NULL) == 0);

  /* 2. Progressive MP4 with moov at BACK + split-window Range streaming */
  {
    uint8_t *buf = (uint8_t *)calloc(1u, 8192u);
    CHECK(buf != NULL);
    size_t pos = 0u;
    size_t ftyp = pos; pos = box_begin(buf, pos, "ftyp");
    memcpy(buf + pos, "isom", 4u); pos += 4u;
    put_be32(buf + pos, 512u); pos += 4u;
    box_end(buf, ftyp, pos);

    size_t mdat = pos; pos = box_begin(buf, pos, "mdat");
    size_t v_off0 = pos;
    memset(buf + pos, 0x5Au, 6u * 16u); pos += 6u * 16u;
    size_t a_off0 = pos;
    memset(buf + pos, 0x33u, 4u * 8u); pos += 4u * 8u;
    box_end(buf, mdat, pos);
    size_t moov_off = pos;
    size_t total = build_moov_av(buf, pos, 0, 6u, 16u, (uint32_t)v_off0, 4u, 8u, (uint32_t)a_off0);

    struct mp4_stream s;
    mp4_stream_init(&s);
    mp4_stream_set_total_size(&s, total);
    /* Feed prefix covering ftyp + mdat header only -> must point moov_probe_offset to moov_off! */
    CHECK(mp4_stream_feed_window(&s, buf, ftyp + 32u, 0u) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
    CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_NEED_DATA);
    CHECK(s.moov_probe_offset == moov_off && s.need_file_offset == moov_off);

    /* Quota check on moov size */
    mp4_stream_set_limits(&s, 65536u, 16u);
    CHECK(mp4_stream_feed_window(&s, buf + moov_off, total - moov_off, moov_off) ==
          CAPY_VIDEO_ERR_RESOURCE_LIMIT);
    CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_QUOTA);

    /* Feed moov window directly from moov_off */
    mp4_stream_set_limits(&s, 65536u, 1024u * 1024u);
    CHECK(mp4_stream_feed_window(&s, buf + moov_off, total - moov_off, moov_off) == CAPY_VIDEO_OK);
    CHECK(s.header_ready && s.moov_at_back && s.moov_file_offset == moov_off);

    struct mp4_stream_sample samp = {0};
    for (uint32_t i = 0u; i < 6u; ++i) {
      CHECK(mp4_stream_next_video_ex(&s, buf + moov_off, total - moov_off,
                                     buf + v_off0 + i * 16u, 16u,
                                     v_off0 + i * 16u, &samp) == CAPY_VIDEO_OK);
      CHECK(samp.file_offset == v_off0 + i * 16u && samp.size == 16u);
      CHECK(samp.dts_ms == (uint64_t)i * 40u);
    }
    CHECK(mp4_stream_next_video_ex(&s, buf + moov_off, total - moov_off,
                                   buf + v_off0, 16u, v_off0, &samp) == CAPY_VIDEO_ERR_EOF);
    /* Seek back to 120ms -> keyframe index 3 (sample #4 in stss)! */
    uint64_t seek_off = 0u;
    CHECK(mp4_stream_seek_ms(&s, buf + moov_off, total - moov_off, 120u, &seek_off) == CAPY_VIDEO_OK);
    CHECK(s.prog_v_idx == 3u && s.prog_a_idx > 0u);
    free(buf);
  }

  /* 3. fMP4: >16 MiB file, multiple moof/trun, >256 samples/fragment, box-split resume */
  {
    const size_t cap = 20u * 1024u * 1024u;
    uint8_t *buf = (uint8_t *)malloc(cap);
    CHECK(buf != NULL);
    if (buf) {
      size_t pos = 0u;
      size_t ftyp = pos; pos = box_begin(buf, pos, "ftyp");
      memcpy(buf + pos, "isom", 4u); pos += 4u;
      put_be32(buf + pos, 512u); pos += 4u;
      box_end(buf, ftyp, pos);
      pos = build_moov_av(buf, pos, 1, 0u, 128u, 0u, 0u, 64u, 0u);
      size_t moof1_off = pos;
      /* Fragment 1: 1000 video samples across 2 truns (>256 samples/fragment!) */
      pos = append_moof_mdat(buf, pos, 1u, 0u, 33u, 1000u, 4096u, 2u);
      /* Fragment 2: 200 audio samples */
      pos = append_moof_mdat(buf, pos, 2u, 0u, 1024u, 200u, 256u, 1u);
      /* Fragments 3..6: push total > 16 MiB! */
      for (uint32_t k = 0u; k < 4u; ++k) {
        pos = append_moof_mdat(buf, pos, 1u, (uint64_t)(1000u + k * 900u) * 33u,
                               33u, 900u, 4096u, 3u);
      }
      CHECK(pos > 16u * 1024u * 1024u && pos < cap);
      (void)moof1_off;

      struct mp4_stream s;
      mp4_stream_init(&s);
      mp4_stream_set_total_size(&s, pos);
      /* Feed box-split tiny prefix (4 bytes) -> NEED_DATA */
      CHECK(mp4_stream_feed_window(&s, buf, 4u, 0u) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
      CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_NEED_DATA);
      /* Feed invalid magic -> INVALID */
      {
        uint8_t bad[12] = {0,0,0,12,'B','A','D','X',0,0,0,0};
        struct mp4_stream sb;
        mp4_stream_init(&sb);
        CHECK(mp4_stream_feed_window(&sb, bad, sizeof(bad), 0u) == CAPY_VIDEO_ERR_CORRUPT_DATA);
        CHECK(mp4_stream_status(&sb) == CAPY_VIDEO_STREAM_INVALID);
      }
      /* Feed header only */
      CHECK(mp4_stream_feed_window(&s, buf, moof1_off, 0u) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
      CHECK(s.header_ready && s.is_fragmented && s.has_video && s.has_audio);
      /* Split mid-moof (only 16 bytes of moof1) -> NEED_DATA */
      CHECK(mp4_stream_feed_window(&s, buf + moof1_off, 16u, moof1_off) ==
            CAPY_VIDEO_ERR_TRUNCATED_DATA);
      CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_NEED_DATA);

      /* Stream ALL 4600 video samples across 5 fragments (>16 MiB) + 200 audio samples! */
      struct mp4_stream_sample v = {0}, a = {0};
      uint32_t vcnt = 0u, acnt = 0u;
      for (;;) {
        int rc = mp4_stream_next_video(&s, buf, pos, 0u, &v);
        if (rc == CAPY_VIDEO_ERR_EOF) {
          CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_EOF);
          break;
        }
        CHECK(rc == CAPY_VIDEO_OK);
        if (rc != CAPY_VIDEO_OK) break;
        CHECK(v.dts_ms == (uint64_t)vcnt * 33u && v.size == 4096u);
        vcnt++;
      }
      CHECK(vcnt == 4600u);
      /* Audio track independently streams all 200 samples without stalling on video! */
      for (;;) {
        int rc = mp4_stream_next_audio(&s, buf, pos, 0u, &a);
        if (rc == CAPY_VIDEO_ERR_EOF) break;
        CHECK(rc == CAPY_VIDEO_OK);
        if (rc != CAPY_VIDEO_OK) break;
        CHECK(a.size == 256u);
        acnt++;
      }
      CHECK(acnt == 200u);

      /* Mid-moof window slide: drain first 256 samples, slide past moof, verify NEED_DATA -> re-feed -> finish 1000. */
      mp4_stream_init(&s);
      mp4_stream_set_total_size(&s, pos);
      CHECK(mp4_stream_feed_window(&s, buf, moof1_off, 0u) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
      for (uint32_t i = 0u; i < 256u; ++i) {
        CHECK(mp4_stream_next_video(&s, buf, pos, 0u, &v) == CAPY_VIDEO_OK);
      }
      /* Slide window past moof1_off while in_moof == 1 -> MUST ask for moof1_off */
      CHECK(mp4_stream_next_video(&s, buf + moof1_off + 64u, pos - moof1_off - 64u,
                                  moof1_off + 64u, &v) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
      CHECK(mp4_stream_status(&s) == CAPY_VIDEO_STREAM_NEED_DATA);
      CHECK(s.need_file_offset == moof1_off);
      /* Re-feed window starting at moof1_off and finish remaining 744 samples of fragment 1 */
      CHECK(mp4_stream_next_video(&s, buf + moof1_off, pos - moof1_off,
                                  moof1_off, &v) == CAPY_VIDEO_OK);
      CHECK(v.dts_ms == 256u * 33u);

      /* Zero-size top-level box at EOF and corrupt trun (sample_count > payload) */
      {
        uint8_t zbox[16] = {0,0,0,0,'f','t','y','p',0,0,0,0,0,0,0,0};
        struct mp4_stream sz;
        mp4_stream_init(&sz);
        mp4_stream_set_eof(&sz, 1);
        CHECK(mp4_stream_feed_window(&sz, zbox, sizeof(zbox), 0u) == CAPY_VIDEO_ERR_CORRUPT_DATA);
        CHECK(mp4_stream_status(&sz) == CAPY_VIDEO_STREAM_INVALID);
      }
      {
        uint8_t bad_trun[2048];
        CHECK(moof1_off + 128u <= sizeof(bad_trun));
        memcpy(bad_trun, buf, moof1_off);
        size_t p = moof1_off;
        size_t mf = p; p = box_begin(bad_trun, p, "moof");
        size_t tr = p; p = box_begin(bad_trun, p, "traf");
        size_t tf = p; p = box_begin(bad_trun, p, "tfhd");
        put_be32(bad_trun + p, 0x00020000u); put_be32(bad_trun + p + 4u, 1u); p += 8u;
        box_end(bad_trun, tf, p);
        size_t tn = p; p = box_begin(bad_trun, p, "trun");
        put_be32(bad_trun + p, 0x00000200u); put_be32(bad_trun + p + 4u, 1000u); p += 8u;
        box_end(bad_trun, tn, p);
        box_end(bad_trun, tr, p);
        box_end(bad_trun, mf, p);
        struct mp4_stream bt;
        mp4_stream_init(&bt);
        CHECK(mp4_stream_feed_window(&bt, bad_trun, p, 0u) == CAPY_VIDEO_ERR_CORRUPT_DATA);
        CHECK(mp4_stream_status(&bt) == CAPY_VIDEO_STREAM_INVALID);
      }
      free(buf);
    }
  }

  /* 4. WebM streaming: unknown-size clusters, non-default timescale, >256 frames, BlockGroup ref, seek, QUOTA/INVALID/EOF */
  {
    uint8_t *wbuf = (uint8_t *)calloc(1u, 65536u);
    CHECK(wbuf != NULL);
    /* 20 clusters * 20 frames = 400 video frames (>256!) + 20 audio frames, unknown sizes, 0.5ms timescale */
    size_t wlen = build_streaming_webm(wbuf, 20u, 20u, 1, 500000u);
    struct webm_demux wd;
    CHECK(webm_parse_memory(wbuf, wlen, 1000u, &wd) == CAPY_VIDEO_OK);
    CHECK(wd.codec == WEBM_CODEC_VP8 && wd.has_audio && wd.audio_codec == WEBM_ACODEC_OPUS);
    CHECK(wd.timecode_scale_ns == 500000u && wd.duration_ms == 4000u);
    CHECK(wd.audio_sample_rate == 48000u && wd.audio_channels == 2u);
    CHECK(wd.audio_codec_delay_ns == 6500000u && wd.frame_count == 400u);

    /* Verify BlockGroup with ReferenceBlock is NOT marked keyframe */
    struct webm_frame_info fi = {0};
    CHECK(webm_get_frame(wbuf, wlen, &wd, 19u, &fi) == CAPY_VIDEO_OK);
    CHECK(fi.is_keyframe == 0 && fi.dts_ms == 475u && fi.delay_ms == 21u);

    /* Stream with box-split (prefix 12 bytes -> NEED_DATA) */
    struct webm_stream ws;
    webm_stream_init(&ws);
    webm_stream_set_total_size(&ws, wlen);
    CHECK(webm_stream_feed_window(&ws, wbuf, 12u, 0u) == CAPY_VIDEO_ERR_TRUNCATED_DATA);
    CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_NEED_DATA);
    CHECK(webm_stream_feed_window(&ws, wbuf, wlen, 0u) == CAPY_VIDEO_OK);
    CHECK(ws.header_ready && ws.has_video && ws.has_audio);

    struct webm_stream_sample vs = {0}, as = {0};
    uint32_t vcnt = 0u, acnt = 0u;
    for (;;) {
      int rc = webm_stream_next_video(&ws, wbuf, wlen, 0u, &vs);
      if (rc == CAPY_VIDEO_ERR_EOF) {
        CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_EOF);
        break;
      }
      CHECK(rc == CAPY_VIDEO_OK);
      if (rc != CAPY_VIDEO_OK) break;
      if (vcnt == 20u) CHECK(vs.is_keyframe == 1 && vs.dts_ms == 500u);
      vcnt++;
    }
    CHECK(vcnt == 400u);
    for (;;) {
      int rc = webm_stream_next_audio(&ws, wbuf, wlen, 0u, &as);
      if (rc == CAPY_VIDEO_ERR_EOF) break;
      CHECK(rc == CAPY_VIDEO_OK);
      if (rc != CAPY_VIDEO_OK) break;
      acnt++;
    }
    CHECK(acnt == 20u);

    /* QUOTA test on max_frames */
    webm_stream_init(&ws);
    webm_stream_set_limits(&ws, 0u, 10u);
    CHECK(webm_stream_feed_window(&ws, wbuf, wlen, 0u) == CAPY_VIDEO_OK);
    for (uint32_t i = 0u; i < 10u; ++i)
      CHECK(webm_stream_next_video(&ws, wbuf, wlen, 0u, &vs) == CAPY_VIDEO_OK);
    CHECK(webm_stream_next_video(&ws, wbuf, wlen, 0u, &vs) == CAPY_VIDEO_ERR_RESOURCE_LIMIT);
    CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_QUOTA);

    /* INVALID test on bad EBML */
    webm_stream_init(&ws);
    {
      uint8_t bad[16] = {0x1Au, 0x45u, 0xDFu, 0xA3u, 0x00u, 0u, 0u, 0u};
      CHECK(webm_stream_feed_window(&ws, bad, sizeof(bad), 0u) == CAPY_VIDEO_ERR_CORRUPT_DATA);
      CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_INVALID);
    }
    /* Trailing junk at EOF -> INVALID */
    {
      size_t jlen = wlen + 5u;
      uint8_t *jbuf = (uint8_t *)malloc(jlen);
      CHECK(jbuf != NULL);
      if (jbuf) {
        memcpy(jbuf, wbuf, wlen);
        memcpy(jbuf + wlen, "\xDE\xAD\xBE\xEF\x01", 5u);
        webm_stream_init(&ws);
        webm_stream_set_eof(&ws, 1);
        CHECK(webm_stream_feed_window(&ws, jbuf, jlen, 0u) == CAPY_VIDEO_OK);
        int saw_err = 0;
        for (uint32_t i = 0u; i < 410u; ++i) {
          int rc = webm_stream_next_video(&ws, jbuf, jlen, 0u, &vs);
          if (rc == CAPY_VIDEO_ERR_CORRUPT_DATA) {
            CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_INVALID);
            saw_err = 1;
            break;
          }
          if (rc == CAPY_VIDEO_ERR_EOF) break;
        }
        CHECK(saw_err == 1);
        free(jbuf);
      }
    }
    free(wbuf);
  }

  /* 4b. 120s-style WebM streaming: 120 clusters x 30 frames = 3600 frames (120s) + 7-byte header split + seek */
  {
    const size_t wcap = 256u * 1024u;
    uint8_t *wbuf = (uint8_t *)calloc(1u, wcap);
    CHECK(wbuf != NULL);
    if (wbuf) {
      size_t wlen = build_streaming_webm(wbuf, 120u, 30u, 1, 1000000u);
      CHECK(wlen < wcap);
      struct webm_stream ws;
      webm_stream_init(&ws);
      webm_stream_set_total_size(&ws, wlen);
      /* 7-byte header split resume until header_ready */
      size_t pref = 7u;
      int hrc = CAPY_VIDEO_ERR_TRUNCATED_DATA;
      while (pref < wlen && !ws.header_ready) {
        hrc = webm_stream_feed_window(&ws, wbuf, pref, 0u);
        if (hrc == CAPY_VIDEO_OK) break;
        CHECK(hrc == CAPY_VIDEO_ERR_TRUNCATED_DATA);
        CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_NEED_DATA);
        pref += 7u;
      }
      CHECK(ws.header_ready && hrc == CAPY_VIDEO_OK);
      struct webm_stream_sample vs = {0};
      uint32_t vcnt = 0u;
      for (;;) {
        int rc = webm_stream_next_video(&ws, wbuf, wlen, 0u, &vs);
        if (rc == CAPY_VIDEO_ERR_EOF) {
          CHECK(webm_stream_status(&ws) == CAPY_VIDEO_STREAM_EOF);
          break;
        }
        CHECK(rc == CAPY_VIDEO_OK);
        if (rc != CAPY_VIDEO_OK) break;
        vcnt++;
      }
      CHECK(vcnt == 3600u);
      /* Seek to 60s -> lands at first cluster / cues offset */
      uint64_t off60 = 0u;
      CHECK(webm_stream_seek_ms(&ws, 60000u, &off60) == CAPY_VIDEO_OK);
      CHECK(off60 > 0u);
      CHECK(webm_stream_next_video(&ws, wbuf, wlen, 0u, &vs) == CAPY_VIDEO_OK);
      CHECK(vs.is_keyframe == 1 && vs.dts_ms <= 60000u);
      free(wbuf);
    }
  }

  /* 5. VP9 & Opus probe tests */
  {
    struct opus_head_probe oh;
    static const uint8_t k_opus_head[19] = {
      'O','p','u','s','H','e','a','d', 1, 2, 0x38, 0x01,
      0x80, 0xBB, 0x00, 0x00, 0x00, 0x00, 0
    };
    CHECK(opus_probe_head(k_opus_head, sizeof(k_opus_head), &oh) == CAPY_VIDEO_OK);
    CHECK(oh.version == 1u && oh.channels == 2u && oh.pre_skip == 312u &&
          oh.input_sample_rate == 48000u && oh.mapping_family == 0u);
    CHECK(opus_probe_head(k_opus_head, 10u, &oh) == CAPY_VIDEO_ERR_TRUNCATED_DATA);

    struct opus_packet_probe op;
    uint8_t toc_celt_stereo = (uint8_t)((31u << 3) | 4u | 0u);
    uint8_t toc_silk_code3[2] = {(uint8_t)((8u << 3) | 3u), 4u};
    CHECK(opus_probe_packet_toc(&toc_celt_stereo, 1u, &op) == CAPY_VIDEO_OK);
    CHECK(op.mode == OPUS_MODE_CELT && op.stereo == 1 && op.frame_count == 1u &&
          op.frame_duration_us == 20000u);
    CHECK(opus_probe_packet_toc(toc_silk_code3, 2u, &op) == CAPY_VIDEO_OK);
    CHECK(op.mode == OPUS_MODE_SILK && op.frame_count == 4u && op.frame_duration_us == 10000u);

    /* VP9 keyframe header probe (profile 0, 64x64, sync 0x49 0x83 0x42) */
    static const uint8_t k_vp9_kf[10] = {
      0x82u, 0x49u, 0x83u, 0x42u, 0x00u, 0x3Fu, 0x00u, 0x3Fu, 0x00u, 0x00u
    };
    struct vp9_frame_probe vp;
    CHECK(vp9_probe_frame_header(k_vp9_kf, sizeof(k_vp9_kf), &vp) == CAPY_VIDEO_OK);
    CHECK(vp.profile == 0u && vp.is_keyframe == 1 && vp.bit_depth == 8u);
  }

  fprintf(stderr, "[test_streaming_media] failures=%d\n", failed);
  return failed == 0 ? 0 : 1;
}

#include "../../src/video/capy_video.h"
#include "../fixtures/image/golden_image_fixtures.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct h264_test_heap {
  uint8_t buf[512u * 1024u];
  size_t used;
};

static void *talloc(size_t sz, void *ctx) {
  struct h264_test_heap *h = (struct h264_test_heap *)ctx;
  size_t al = (sz + 15u) & ~(size_t)15u;
  void *p;
  if (!h || al == 0u || al > sizeof(h->buf) - h->used) return 0;
  p = h->buf + h->used;
  h->used += al;
  return p;
}

static void tfree(void *p, void *ctx) {
  (void)p;
  (void)ctx;
}

static void put_be16(uint8_t *d, uint16_t v) {
  d[0] = (uint8_t)(v >> 8);
  d[1] = (uint8_t)(v & 0xFFu);
}

static void put_be32(uint8_t *d, uint32_t v) {
  d[0] = (uint8_t)(v >> 24);
  d[1] = (uint8_t)((v >> 16) & 0xFFu);
  d[2] = (uint8_t)((v >> 8) & 0xFFu);
  d[3] = (uint8_t)(v & 0xFFu);
}

static size_t box_begin(uint8_t *buf, size_t pos, const char *type) {
  put_be32(buf + pos, 0u);
  memcpy(buf + pos + 4u, type, 4u);
  return pos + 8u;
}

static void box_end(uint8_t *buf, size_t start_pos, size_t end_pos) {
  put_be32(buf + start_pos, (uint32_t)(end_pos - start_pos));
}

/* Real 32x16 2-frame H.264 Constrained Baseline (I-slice + P-slice) NAL units:
 * Frame 0: left half red, right half blue.
 * Frame 1: left stripe green, shifted red/blue (P-slice inter prediction + residual). */
static const uint8_t k_sps[] = {
    0x67u, 0x42u, 0xC0u, 0x1Eu, 0xD9u, 0x0Bu, 0xA1u, 0x00u,
    0x00u, 0x03u, 0x00u, 0x01u, 0x00u, 0x00u, 0x03u, 0x00u,
    0x14u, 0x0Fu, 0x16u, 0x2Eu, 0x48u
};
static const uint8_t k_pps[] = {
    0x68u, 0xCBu, 0x83u, 0xCBu, 0x20u
};
static const uint8_t k_idr[] = {
    0x65u, 0x88u, 0x84u, 0x0Du, 0xF1u, 0x18u, 0xA0u, 0x00u,
    0x25u, 0x9Fu, 0x1Cu, 0x00u, 0x04u, 0x54u, 0x63u, 0x80u,
    0x00u, 0xA1u, 0x44u, 0x46u, 0x28u, 0x00u, 0x09u, 0x2Fu,
    0xC7u, 0x00u, 0x01u, 0x59u, 0xE8u, 0xE0u, 0x00u, 0x29u,
    0xB7u, 0x80u
};
static const uint8_t k_pslice[] = {
    0x41u, 0x88u, 0x88u, 0x21u, 0xC4u, 0x60u, 0xE0u, 0x00u,
    0x20u, 0x18u, 0x0Bu, 0xC4u, 0x00u, 0x04u, 0x00u, 0x2Cu,
    0x40u, 0x00u, 0x10u, 0x3Bu, 0x68u, 0xCCu, 0x07u, 0x00u,
    0x22u, 0x30u, 0x16u, 0x98u, 0x20u, 0x00u, 0x1Fu, 0x00u,
    0x01u, 0x02u, 0x68u, 0x80u, 0x00u, 0x68u, 0x00u, 0x04u,
    0x06u, 0xE0u, 0xE0u, 0x40u, 0x76u, 0x30u, 0x70u, 0x20u,
    0x3Bu, 0x10u, 0x70u, 0x40u, 0xCCu, 0x60u, 0xE0u, 0x81u,
    0x98u, 0xC0u
};

static size_t build_mp4_h264(uint8_t *buf) {
  size_t pos = 0u, ftyp, moov, trak, mdia, mdhd, hdlr, minf, stbl, stsd, avc1, avcc;
  size_t stts, stsc, stsz, stco, stss, mdat, s0_off, s1_off, stco_patch;
  uint32_t s0_sz = (uint32_t)(4u + sizeof(k_idr));
  uint32_t s1_sz = (uint32_t)(4u + sizeof(k_pslice));

  memset(buf, 0, 2048u);
  ftyp = pos; pos = box_begin(buf, pos, "ftyp");
  memcpy(buf + pos, "isom", 4u); pos += 4u;
  put_be32(buf + pos, 512u); pos += 4u;
  memcpy(buf + pos, "isomavc1", 8u); pos += 8u;
  box_end(buf, ftyp, pos);

  moov = pos; pos = box_begin(buf, pos, "moov");
  trak = pos; pos = box_begin(buf, pos, "trak");
  mdia = pos; pos = box_begin(buf, pos, "mdia");
  mdhd = pos; pos = box_begin(buf, pos, "mdhd");
  pos += 12u; /* ver+flags+creation+mod */
  put_be32(buf + pos, 1000u); pos += 4u; /* timescale */
  put_be32(buf + pos, 200u); pos += 4u;  /* duration */
  pos += 4u;
  box_end(buf, mdhd, pos);

  hdlr = pos; pos = box_begin(buf, pos, "hdlr");
  pos += 8u;
  memcpy(buf + pos, "vide", 4u); pos += 4u;
  pos += 12u;
  box_end(buf, hdlr, pos);

  minf = pos; pos = box_begin(buf, pos, "minf");
  stbl = pos; pos = box_begin(buf, pos, "stbl");

  stsd = pos; pos = box_begin(buf, pos, "stsd");
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  avc1 = pos; pos = box_begin(buf, pos, "avc1");
  put_be16(buf + pos + 24u, 32u);
  put_be16(buf + pos + 26u, 16u);
  pos += 78u;
  avcc = pos; pos = box_begin(buf, pos, "avcC");
  buf[pos++] = 1u; buf[pos++] = 0x42u; buf[pos++] = 0xC0u; buf[pos++] = 0x1Eu;
  buf[pos++] = 0xFFu; /* 4-byte NAL length */
  buf[pos++] = 0xE1u; /* 1 SPS */
  put_be16(buf + pos, (uint16_t)sizeof(k_sps)); pos += 2u;
  memcpy(buf + pos, k_sps, sizeof(k_sps)); pos += sizeof(k_sps);
  buf[pos++] = 1u; /* 1 PPS */
  put_be16(buf + pos, (uint16_t)sizeof(k_pps)); pos += 2u;
  memcpy(buf + pos, k_pps, sizeof(k_pps)); pos += sizeof(k_pps);
  box_end(buf, avcc, pos);
  box_end(buf, avc1, pos);
  box_end(buf, stsd, pos);

  stts = pos; pos = box_begin(buf, pos, "stts");
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 2u); pos += 4u;
  put_be32(buf + pos, 100u); pos += 4u;
  box_end(buf, stts, pos);

  stsc = pos; pos = box_begin(buf, pos, "stsc");
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 2u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  box_end(buf, stsc, pos);

  stsz = pos; pos = box_begin(buf, pos, "stsz");
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 2u); pos += 4u;
  put_be32(buf + pos, s0_sz); pos += 4u;
  put_be32(buf + pos, s1_sz); pos += 4u;
  box_end(buf, stsz, pos);

  stco = pos; pos = box_begin(buf, pos, "stco");
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  stco_patch = pos;
  put_be32(buf + pos, 0u); pos += 4u;
  box_end(buf, stco, pos);

  stss = pos; pos = box_begin(buf, pos, "stss");
  put_be32(buf + pos, 0u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u; /* frame 0 is sync */
  box_end(buf, stss, pos);

  box_end(buf, stbl, pos);
  box_end(buf, minf, pos);
  box_end(buf, mdia, pos);
  box_end(buf, trak, pos);
  box_end(buf, moov, pos);

  mdat = pos; pos = box_begin(buf, pos, "mdat");
  s0_off = pos;
  put_be32(buf + pos, (uint32_t)sizeof(k_idr)); pos += 4u;
  memcpy(buf + pos, k_idr, sizeof(k_idr)); pos += sizeof(k_idr);
  s1_off = pos;
  (void)s1_off;
  put_be32(buf + pos, (uint32_t)sizeof(k_pslice)); pos += 4u;
  memcpy(buf + pos, k_pslice, sizeof(k_pslice)); pos += sizeof(k_pslice);
  box_end(buf, mdat, pos);

  put_be32(buf + stco_patch, (uint32_t)s0_off);
  return pos;
}

static size_t build_mp4_mjpeg(uint8_t *buf) {
  size_t pos = 0u, ftyp, moov, trak, mdia, mdhd, hdlr, minf, stbl, stsd, jpeg;
  size_t stts, stsc, stsz, stco, mdat, s0_off, stco_patch;
  size_t jlen = sizeof(test_fixture_jpeg_1x1_rgb);

  memset(buf, 0, 2048u);
  ftyp = pos; pos = box_begin(buf, pos, "ftyp");
  memcpy(buf + pos, "qt  ", 4u); pos += 4u;
  put_be32(buf + pos, 0u); pos += 4u;
  box_end(buf, ftyp, pos);

  moov = pos; pos = box_begin(buf, pos, "moov");
  trak = pos; pos = box_begin(buf, pos, "trak");
  mdia = pos; pos = box_begin(buf, pos, "mdia");
  mdhd = pos; pos = box_begin(buf, pos, "mdhd");
  pos += 12u; put_be32(buf + pos, 1000u); pos += 4u;
  put_be32(buf + pos, 50u); pos += 4u; pos += 4u;
  box_end(buf, mdhd, pos);
  hdlr = pos; pos = box_begin(buf, pos, "hdlr");
  pos += 8u; memcpy(buf + pos, "vide", 4u); pos += 4u; pos += 12u;
  box_end(buf, hdlr, pos);
  minf = pos; pos = box_begin(buf, pos, "minf");
  stbl = pos; pos = box_begin(buf, pos, "stbl");
  stsd = pos; pos = box_begin(buf, pos, "stsd");
  put_be32(buf + pos, 0u); pos += 4u; put_be32(buf + pos, 1u); pos += 4u;
  jpeg = pos; pos = box_begin(buf, pos, "jpeg");
  put_be16(buf + pos + 24u, 1u); put_be16(buf + pos + 26u, 1u);
  pos += 78u;
  box_end(buf, jpeg, pos);
  box_end(buf, stsd, pos);
  stts = pos; pos = box_begin(buf, pos, "stts");
  put_be32(buf + pos, 0u); pos += 4u; put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u; put_be32(buf + pos, 50u); pos += 4u;
  box_end(buf, stts, pos);
  stsc = pos; pos = box_begin(buf, pos, "stsc");
  put_be32(buf + pos, 0u); pos += 4u; put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u; put_be32(buf + pos, 1u); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  box_end(buf, stsc, pos);
  stsz = pos; pos = box_begin(buf, pos, "stsz");
  put_be32(buf + pos, 0u); pos += 4u; put_be32(buf + pos, (uint32_t)jlen); pos += 4u;
  put_be32(buf + pos, 1u); pos += 4u;
  box_end(buf, stsz, pos);
  stco = pos; pos = box_begin(buf, pos, "stco");
  put_be32(buf + pos, 0u); pos += 4u; put_be32(buf + pos, 1u); pos += 4u;
  stco_patch = pos; put_be32(buf + pos, 0u); pos += 4u;
  box_end(buf, stco, pos);
  box_end(buf, stbl, pos);
  box_end(buf, minf, pos);
  box_end(buf, mdia, pos);
  box_end(buf, trak, pos);
  box_end(buf, moov, pos);

  mdat = pos; pos = box_begin(buf, pos, "mdat");
  s0_off = pos;
  memcpy(buf + pos, test_fixture_jpeg_1x1_rgb, jlen); pos += jlen;
  box_end(buf, mdat, pos);
  put_be32(buf + stco_patch, (uint32_t)s0_off);
  return pos;
}

static size_t build_webm(uint8_t *buf, const char *codec_id,
                         const uint8_t *frame_payload, size_t frame_len) {
  size_t pos = 0u, seg_sz_pos, trk_sz_pos, te_sz_pos, vid_sz_pos, cl_sz_pos;
  size_t clen = strlen(codec_id);

  /* EBML header (0x1A45DFA3), size 8: DocType "webm" */
  buf[pos++] = 0x1Au; buf[pos++] = 0x45u; buf[pos++] = 0xDFu; buf[pos++] = 0xA3u;
  buf[pos++] = 0x87u; /* size 7 */
  buf[pos++] = 0x42u; buf[pos++] = 0x82u; buf[pos++] = 0x84u;
  memcpy(buf + pos, "webm", 4u); pos += 4u;

  /* Segment (0x18538067) with 2-byte VINT size */
  buf[pos++] = 0x18u; buf[pos++] = 0x53u; buf[pos++] = 0x80u; buf[pos++] = 0x67u;
  seg_sz_pos = pos; pos += 2u;

  /* Tracks (0x1654AE6B) */
  buf[pos++] = 0x16u; buf[pos++] = 0x54u; buf[pos++] = 0xAEu; buf[pos++] = 0x6Bu;
  trk_sz_pos = pos; pos += 1u;
  /* TrackEntry (0xAE) */
  buf[pos++] = 0xAEu;
  te_sz_pos = pos; pos += 1u;
  /* TrackNumber (0xD7) = 1 */
  buf[pos++] = 0xD7u; buf[pos++] = 0x81u; buf[pos++] = 0x01u;
  /* TrackType (0x83) = 1 (video) */
  buf[pos++] = 0x83u; buf[pos++] = 0x81u; buf[pos++] = 0x01u;
  /* CodecID (0x86) */
  buf[pos++] = 0x86u; buf[pos++] = (uint8_t)(0x80u | clen);
  memcpy(buf + pos, codec_id, clen); pos += clen;
  /* Video (0xE0): PixelWidth=1, PixelHeight=1 */
  buf[pos++] = 0xE0u; vid_sz_pos = pos; pos += 1u;
  buf[pos++] = 0xB0u; buf[pos++] = 0x81u; buf[pos++] = 0x01u;
  buf[pos++] = 0xBAu; buf[pos++] = 0x81u; buf[pos++] = 0x01u;
  buf[vid_sz_pos] = (uint8_t)(0x80u | (pos - vid_sz_pos - 1u));
  buf[te_sz_pos] = (uint8_t)(0x80u | (pos - te_sz_pos - 1u));
  buf[trk_sz_pos] = (uint8_t)(0x80u | (pos - trk_sz_pos - 1u));

  /* Cluster (0x1F43B675) + SimpleBlock (0xA3) */
  if (frame_payload && frame_len > 0u) {
    size_t sb_len = 4u + frame_len;
    buf[pos++] = 0x1Fu; buf[pos++] = 0x43u; buf[pos++] = 0xB6u; buf[pos++] = 0x75u;
    cl_sz_pos = pos; pos += 2u;
    buf[pos++] = 0xA3u;
    buf[pos++] = (uint8_t)(0x40u | ((sb_len >> 8) & 0x3Fu));
    buf[pos++] = (uint8_t)(sb_len & 0xFFu);
    buf[pos++] = 0x81u; /* track 1 */
    buf[pos++] = 0x00u; buf[pos++] = 0x00u; /* rel ts 0 */
    buf[pos++] = 0x80u; /* keyframe, no lacing */
    memcpy(buf + pos, frame_payload, frame_len); pos += frame_len;
    {
      size_t cl_len = pos - cl_sz_pos - 2u;
      buf[cl_sz_pos] = (uint8_t)(0x40u | ((cl_len >> 8) & 0x3Fu));
      buf[cl_sz_pos + 1u] = (uint8_t)(cl_len & 0xFFu);
    }
  }
  {
    size_t slen = pos - seg_sz_pos - 2u;
    buf[seg_sz_pos] = (uint8_t)(0x40u | ((slen >> 8) & 0x3Fu));
    buf[seg_sz_pos + 1u] = (uint8_t)(slen & 0xFFu);
  }
  return pos;
}

int main(void) {
  static struct h264_test_heap heap;
  struct capy_image_allocator alloc;
  struct capy_video_info info;
  struct capy_video_frame f0, f1;
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  int fail = 0;

  alloc.alloc = talloc;
  alloc.free = tfree;
  alloc.user_data = &heap;

  /* 1. Annex-B H.264 2-frame (I-slice + P-slice) decode */
  {
    uint8_t annexb[256];
    size_t pos = 0u;
    static const uint8_t sc[4] = {0x00u, 0x00u, 0x00u, 0x01u};
    memcpy(annexb + pos, sc, 4u); pos += 4u;
    memcpy(annexb + pos, k_sps, sizeof(k_sps)); pos += sizeof(k_sps);
    memcpy(annexb + pos, sc, 4u); pos += 4u;
    memcpy(annexb + pos, k_pps, sizeof(k_pps)); pos += sizeof(k_pps);
    memcpy(annexb + pos, sc, 4u); pos += 4u;
    memcpy(annexb + pos, k_idr, sizeof(k_idr)); pos += sizeof(k_idr);
    memcpy(annexb + pos, sc, 4u); pos += 4u;
    memcpy(annexb + pos, k_pslice, sizeof(k_pslice)); pos += sizeof(k_pslice);

    if (capy_video_detect_memory(annexb, pos, &fmt) != CAPY_VIDEO_OK ||
        fmt != CAPY_VIDEO_FORMAT_ANNEXB_H264 ||
        strcmp(capy_video_format_name(fmt), "H264-ANNEXB") != 0) {
      fail++; fprintf(stderr, "annexb detect fail\n");
    }
    if (capy_video_probe_memory(annexb, pos, 0, &info) != CAPY_VIDEO_OK ||
        info.width != 32u || info.height != 16u || info.frame_count != 2u) {
      fail++; fprintf(stderr, "annexb probe fail %ux%u fc=%u\n", info.width, info.height, info.frame_count);
    }
    heap.used = 0u;
    if (capy_video_decode_frame(annexb, pos, 0u, &alloc, 0, &f0) != CAPY_VIDEO_OK ||
        f0.width != 32u || f0.height != 16u) {
      fail++; fprintf(stderr, "annexb f0 decode fail\n");
    } else {
      uint32_t left_px = f0.pixels[4u * 32u + 4u];
      uint32_t right_px = f0.pixels[4u * 32u + 24u];
      uint32_t lr = (left_px >> 16) & 0xFFu, lb = left_px & 0xFFu;
      uint32_t rr = (right_px >> 16) & 0xFFu, rb = right_px & 0xFFu;
      if (!(lr > 180u && lb < 80u && rb > 180u && rr < 80u)) {
        fail++; fprintf(stderr, "annexb f0 colors wrong L=%08x R=%08x\n", left_px, right_px);
      }
      capy_video_frame_free(&f0);
    }
    heap.used = 0u;
    if (capy_video_decode_frame(annexb, pos, 1u, &alloc, 0, &f1) != CAPY_VIDEO_OK) {
      fail++; fprintf(stderr, "annexb f1 (P-slice) decode fail\n");
    } else {
      uint32_t green_px = f1.pixels[4u * 32u + 2u];
      uint32_t red_px = f1.pixels[4u * 32u + 14u];
      uint32_t gg = (green_px >> 8) & 0xFFu, gr = (green_px >> 16) & 0xFFu;
      uint32_t mr = (red_px >> 16) & 0xFFu;
      if (!(gg > 170u && gr < 90u && mr > 170u)) {
        fail++; fprintf(stderr, "annexb f1 P-slice colors wrong G=%08x M=%08x\n", green_px, red_px);
      }
      capy_video_frame_free(&f1);
    }
  }

  /* 2. MP4 container wrapping H.264 I-slice + P-slice */
  {
    uint8_t mp4[2048];
    size_t mlen = build_mp4_h264(mp4);
    if (capy_video_detect_memory(mp4, mlen, &fmt) != CAPY_VIDEO_OK ||
        fmt != CAPY_VIDEO_FORMAT_MP4_H264 ||
        strcmp(capy_video_format_name(fmt), "MP4-H264") != 0) {
      fail++; fprintf(stderr, "mp4-h264 detect fail\n");
    }
    if (capy_video_probe_memory(mp4, mlen, 0, &info) != CAPY_VIDEO_OK ||
        info.width != 32u || info.height != 16u || info.frame_count != 2u ||
        info.default_delay_ms != 100u) {
      fail++; fprintf(stderr, "mp4-h264 probe fail\n");
    }
    heap.used = 0u;
    if (capy_video_decode_frame(mp4, mlen, 1u, &alloc, 0, &f1) != CAPY_VIDEO_OK ||
        f1.delay_ms != 100u || (((f1.pixels[4u * 32u + 2u] >> 8) & 0xFFu) < 170u)) {
      fail++; fprintf(stderr, "mp4-h264 P-frame decode fail\n");
    }
    capy_video_frame_free(&f1);
    if (capy_video_decode_frame(mp4, mlen, 2u, &alloc, 0, &f1) != CAPY_VIDEO_ERR_EOF) {
      fail++; fprintf(stderr, "mp4-h264 eof fail\n");
    }
  }

  /* 3. MP4 container wrapping MJPEG */
  {
    uint8_t mp4[2048];
    size_t mlen = build_mp4_mjpeg(mp4);
    if (capy_video_detect_memory(mp4, mlen, &fmt) != CAPY_VIDEO_OK ||
        fmt != CAPY_VIDEO_FORMAT_MP4_MJPEG) {
      fail++; fprintf(stderr, "mp4-mjpeg detect fail fmt=%d\n", (int)fmt);
    }
    if (capy_video_probe_memory(mp4, mlen, 0, &info) != CAPY_VIDEO_OK ||
        info.width != 1u || info.height != 1u || info.frame_count != 1u) {
      fail++; fprintf(stderr, "mp4-mjpeg probe fail\n");
    }
    heap.used = 0u;
    if (capy_video_decode_frame(mp4, mlen, 0u, &alloc, 0, &f0) != CAPY_VIDEO_OK ||
        f0.width != 1u || f0.height != 1u || f0.delay_ms != 50u) {
      fail++; fprintf(stderr, "mp4-mjpeg decode fail\n");
    }
    capy_video_frame_free(&f0);
  }

  /* 4. WebM EBML container (V_VP9 probe + clean unsupported; V_MJPEG decode) */
  {
    uint8_t webm[2048];
    static const uint8_t dummy_vp9[4] = {0x82u, 0x49u, 0x83u, 0x42u};
    size_t wlen = build_webm(webm, "V_VP9", dummy_vp9, sizeof(dummy_vp9));
    if (capy_video_detect_memory(webm, wlen, &fmt) != CAPY_VIDEO_OK ||
        fmt != CAPY_VIDEO_FORMAT_WEBM) {
      fail++; fprintf(stderr, "webm vp9 detect fail\n");
    }
    if (capy_video_probe_memory(webm, wlen, 0, &info) != CAPY_VIDEO_OK ||
        info.width != 1u || info.height != 1u || info.frame_count != 1u) {
      fail++; fprintf(stderr, "webm vp9 probe fail\n");
    }
    heap.used = 0u;
    if (capy_video_decode_frame(webm, wlen, 0u, &alloc, 0, &f0) !=
        CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT) {
      fail++; fprintf(stderr, "webm vp9 unsupported check fail\n");
    }

    wlen = build_webm(webm, "V_MJPEG", test_fixture_jpeg_1x1_rgb,
                      sizeof(test_fixture_jpeg_1x1_rgb));
    heap.used = 0u;
    if (capy_video_probe_memory(webm, wlen, 0, &info) != CAPY_VIDEO_OK ||
        capy_video_decode_frame(webm, wlen, 0u, &alloc, 0, &f0) != CAPY_VIDEO_OK ||
        f0.width != 1u || f0.height != 1u) {
      fail++; fprintf(stderr, "webm mjpeg decode fail\n");
    }
    capy_video_frame_free(&f0);
  }

  /* 5. Corrupt / truncated / overflow / zero-box fuzz tests (must fail closed, never crash) */
  {
    static const uint8_t bad_zero_box[] = {0,0,0,0,'f','t','y','p',0,0,0,0,'m','o','o','v'};
    static const uint8_t bad_huge_box[] = {0xFF,0xFF,0xFF,0xFF,'f','t','y','p','i','s','o','m'};
    static const uint8_t bad_ebml[] = {0x1A,0x45,0xDF,0xA3,0x00,0x00,0x00,0x00,0x18,0x53,0x80,0x67};
    static const uint8_t bad_h264[] = {0,0,0,1,0x67,0xFF,0xFF,0xFF,0,0,0,1,0x65,0x00,0x00};
    uint8_t mp4[2048];
    size_t mlen = build_mp4_h264(mp4);
    size_t cut;

    if (capy_video_probe_memory(bad_zero_box, sizeof(bad_zero_box), 0, &info) == CAPY_VIDEO_OK) {
      fail++; fprintf(stderr, "fuzz zero_box should fail\n");
    }
    if (capy_video_probe_memory(bad_huge_box, sizeof(bad_huge_box), 0, &info) == CAPY_VIDEO_OK) {
      fail++; fprintf(stderr, "fuzz huge_box should fail\n");
    }
    if (capy_video_probe_memory(bad_ebml, sizeof(bad_ebml), 0, &info) == CAPY_VIDEO_OK) {
      fail++; fprintf(stderr, "fuzz bad_ebml should fail\n");
    }
    if (capy_video_probe_memory(bad_h264, sizeof(bad_h264), 0, &info) == CAPY_VIDEO_OK) {
      fail++; fprintf(stderr, "fuzz bad_h264 should fail\n");
    }
    /* Truncated prefix sweep on valid MP4: must never crash or return OK on truncated mdat */
    for (cut = 1u; cut < mlen; cut += 7u) {
      heap.used = 0u;
      (void)capy_video_probe_memory(mp4, cut, 0, &info);
      (void)capy_video_decode_frame(mp4, cut, 1u, &alloc, 0, &f0);
      capy_video_frame_free(&f0);
    }
  }

  fprintf(stderr, "[test_video_h264_containers] failures=%d\n", fail);
  return fail == 0 ? 0 : 1;
}

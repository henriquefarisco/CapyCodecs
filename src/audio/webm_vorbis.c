/*
 * src/audio/webm_vorbis.c — Decoupled WebM/Matroska A_VORBIS audio decoder.
 * Parses EBML Segment/Tracks/Cluster, Xiph-laced CodecPrivate (3 Vorbis
 * headers), and laced SimpleBlock/Block audio frames strictly inside src/audio/.
 */
#include "webm_vorbis.h"
#include "internal/vorbis_audio_packet.h"
#include "internal/vorbis_headers.h"
#include "internal/vorbis_synthesis.h"

#define WV_PACKET_CAP (1u << 20)
#define WV_NODE_CAP 524288u
#define WV_WORK_CAP (16u << 20)
#define WV_PACKETS_CAP 65536u
#define WV_VECTORS_CAP UINT64_C(16000000)

struct wv_scratch {
  const struct capy_audio_allocator *alloc;
  void *items[24];
  unsigned count;
  size_t rem;
  int err;
};

static void *wv_reserve(struct wv_scratch *s, size_t bytes) {
  void *p;
  size_t i;
  if (!bytes || bytes > s->rem || s->count >= 24u) {
    s->err = CAPY_AUDIO_ERR_RESOURCE_LIMIT;
    return 0;
  }
  p = s->alloc->alloc(bytes, s->alloc->user_data);
  if (!p) { s->err = CAPY_AUDIO_ERR_OUT_OF_MEMORY; return 0; }
  s->items[s->count++] = p;
  s->rem -= bytes;
  for (i = 0u; i < bytes; ++i) ((uint8_t *)p)[i] = 0u;
  return p;
}

static int wv_read_id(const uint8_t *d, size_t sz, size_t *pos, uint32_t *out_id) {
  uint8_t b;
  int len = 1, i;
  uint32_t v;
  if (*pos >= sz) return 0;
  b = d[*pos];
  if (b == 0u) return 0;
  while (len <= 4 && (b & (0x80u >> (len - 1))) == 0u) len++;
  if (len > 4 || (size_t)len > sz - *pos) return 0;
  v = b;
  for (i = 1; i < len; ++i) v = (v << 8) | d[*pos + (size_t)i];
  *pos += (size_t)len;
  *out_id = v;
  return 1;
}

static int wv_read_vint(const uint8_t *d, size_t sz, size_t *pos,
                        uint64_t *out_val, int *out_unknown) {
  uint8_t b;
  int len = 1, i;
  uint64_t mask, val, unk;
  if (*pos >= sz) return 0;
  b = d[*pos];
  if (b == 0u) return 0;
  while (len <= 8 && (b & (0x80u >> (len - 1))) == 0u) len++;
  if (len > 8 || (size_t)len > sz - *pos) return 0;
  mask = (len == 8) ? 0u : (((uint64_t)1u << (8 - len)) - 1u);
  val = (uint64_t)(b & mask);
  unk = mask;
  for (i = 1; i < len; ++i) {
    val = (val << 8) | d[*pos + (size_t)i];
    unk = (unk << 8) | 0xFFu;
  }
  *pos += (size_t)len;
  *out_val = val;
  if (out_unknown) *out_unknown = (val == unk);
  return 1;
}

static int wv_eq_ascii(const uint8_t *d, size_t len, const char *lit) {
  size_t i = 0u;
  while (lit[i] != '\0') {
    if (i >= len || d[i] != (uint8_t)lit[i]) return 0;
    i++;
  }
  return i == len;
}

struct wv_track {
  int found;
  uint64_t track_num;
  const uint8_t *codec_priv;
  size_t codec_priv_len;
  const uint8_t *hdr[3];
  size_t hdr_len[3];
};

static int wv_split_codec_private(const uint8_t *cp, size_t len,
                                  const uint8_t *hdr[3], size_t hlen[3]) {
  size_t pos = 1u, sz0 = 0u, sz1 = 0u;
  if (!cp || len < 10u || cp[0] != 2u) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  while (pos < len) {
    uint8_t b = cp[pos++];
    sz0 += b;
    if (b != 255u) break;
    if (sz0 > len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  while (pos < len) {
    uint8_t b = cp[pos++];
    sz1 += b;
    if (b != 255u) break;
    if (sz1 > len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  if (sz0 > len - pos || sz1 > len - pos - sz0) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  hdr[0] = cp + pos; hlen[0] = sz0; pos += sz0;
  hdr[1] = cp + pos; hlen[1] = sz1; pos += sz1;
  hdr[2] = cp + pos; hlen[2] = len - pos;
  if (hlen[0] < 7u || hlen[1] < 7u || hlen[2] < 7u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  return CAPY_AUDIO_OK;
}

static int wv_parse_tracks(const uint8_t *d, size_t start, size_t end,
                           struct wv_track *trk) {
  size_t pos = start;
  while (pos < end) {
    uint32_t id = 0u;
    uint64_t sz = 0u;
    int unk = 0;
    size_t sub_end;
    if (!wv_read_id(d, end, &pos, &id) || !wv_read_vint(d, end, &pos, &sz, &unk)) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    if (unk || sz > end - pos) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    sub_end = pos + (size_t)sz;
    if (id == 0xAEu) { /* TrackEntry */
      uint64_t tnum = 0u, ttype = 0u;
      int is_vorbis = 0;
      const uint8_t *cp = 0;
      size_t cp_len = 0u, p2 = pos;
      while (p2 < sub_end) {
        uint32_t eid = 0u;
        uint64_t esz = 0u;
        int eunk = 0;
        if (!wv_read_id(d, sub_end, &p2, &eid) ||
            !wv_read_vint(d, sub_end, &p2, &esz, &eunk)) {
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        }
        if (eunk || esz > sub_end - p2) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
        if (eid == 0xD7u && esz <= 8u) { /* TrackNumber */
          size_t k;
          tnum = 0u;
          for (k = 0u; k < (size_t)esz; ++k) tnum = (tnum << 8) | d[p2 + k];
        } else if (eid == 0x83u && esz <= 8u) { /* TrackType */
          size_t k;
          ttype = 0u;
          for (k = 0u; k < (size_t)esz; ++k) ttype = (ttype << 8) | d[p2 + k];
        } else if (eid == 0x86u) { /* CodecID */
          is_vorbis = wv_eq_ascii(d + p2, (size_t)esz, "A_VORBIS");
        } else if (eid == 0x63A2u) { /* CodecPrivate */
          cp = d + p2;
          cp_len = (size_t)esz;
        }
        p2 += (size_t)esz;
      }
      if (!trk->found && ttype == 2u && is_vorbis && tnum != 0u && cp && cp_len > 0u) {
        trk->found = 1;
        trk->track_num = tnum;
        trk->codec_priv = cp;
        trk->codec_priv_len = cp_len;
      }
    }
    pos = sub_end;
  }
  return CAPY_AUDIO_OK;
}

static int wv_locate_segment(const uint8_t *d, size_t sz, size_t *seg_pos,
                             size_t *seg_end, struct wv_track *trk) {
  size_t pos = 0u;
  uint32_t id = 0u;
  uint64_t esz = 0u;
  int unk = 0;
  *trk = (struct wv_track){0};
  if (!d || sz < 12u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (!wv_read_id(d, sz, &pos, &id) || id != 0x1A45DFA3u ||
      !wv_read_vint(d, sz, &pos, &esz, &unk) || unk || esz > sz - pos) {
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  }
  pos += (size_t)esz;
  while (pos < sz) {
    if (!wv_read_id(d, sz, &pos, &id) || !wv_read_vint(d, sz, &pos, &esz, &unk)) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    if (id == 0x18538067u) { /* Segment */
      size_t end = (unk || esz > sz - pos) ? sz : (pos + (size_t)esz);
      size_t p = pos;
      *seg_pos = pos;
      *seg_end = end;
      while (p < end) {
        uint32_t cid = 0u;
        uint64_t csz = 0u;
        int cunk = 0;
        size_t cend;
        if (!wv_read_id(d, end, &p, &cid) ||
            !wv_read_vint(d, end, &p, &csz, &cunk)) {
          break;
        }
        cend = (cunk || csz > end - p) ? end : (p + (size_t)csz);
        if (cid == 0x1654AE6Bu) { /* Tracks */
          int rc = wv_parse_tracks(d, p, cend, trk);
          if (rc != CAPY_AUDIO_OK) return rc;
          break;
        }
        if (cid == 0x1F43B675u) break; /* Clusters reached without Tracks */
        p = cend;
      }
      if (!trk->found) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
      return wv_split_codec_private(trk->codec_priv, trk->codec_priv_len,
                                    trk->hdr, trk->hdr_len);
    }
    if (unk || esz > sz - pos) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    pos += (size_t)esz;
  }
  return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
}

typedef int (*wv_pkt_cb)(const uint8_t *pkt, size_t len, void *ctx);

static int wv_dispatch_block(const uint8_t *blk, size_t len, uint64_t want_trk,
                             wv_pkt_cb cb, void *ctx) {
  size_t pos = 0u;
  uint64_t tnum = 0u;
  int unk = 0;
  uint8_t flags, lacing;
  if (!wv_read_vint(blk, len, &pos, &tnum, &unk) || unk) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  if (len - pos < 3u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  flags = blk[pos + 2u];
  pos += 3u;
  if (tnum != want_trk) return CAPY_AUDIO_OK;
  lacing = (uint8_t)((flags >> 1) & 3u);
  if (lacing == 0u) {
    return (pos < len) ? cb(blk + pos, len - pos, ctx) : CAPY_AUDIO_OK;
  }
  if (pos >= len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  {
    uint32_t nframes = (uint32_t)blk[pos++] + 1u;
    uint32_t i;
    if (lacing == 2u) { /* Fixed-size lacing */
      size_t rem = len - pos, fsz;
      if ((rem % nframes) != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      fsz = rem / nframes;
      for (i = 0u; i < nframes; ++i) {
        int rc = cb(blk + pos + (size_t)i * fsz, fsz, ctx);
        if (rc != CAPY_AUDIO_OK) return rc;
      }
      return CAPY_AUDIO_OK;
    }
    if (lacing == 1u) { /* Xiph lacing */
      size_t sizes[256], sum = 0u, data_pos;
      for (i = 0u; i + 1u < nframes; ++i) {
        size_t s = 0u;
        while (pos < len) {
          uint8_t b = blk[pos++];
          s += b;
          if (b != 255u) break;
          if (s > len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
        }
        sizes[i] = s;
        if (s > len - sum) return CAPY_AUDIO_ERR_CORRUPT_DATA;
        sum += s;
      }
      if (sum > len - pos) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      sizes[nframes - 1u] = (len - pos) - sum;
      data_pos = pos;
      for (i = 0u; i < nframes; ++i) {
        int rc = cb(blk + data_pos, sizes[i], ctx);
        if (rc != CAPY_AUDIO_OK) return rc;
        data_pos += sizes[i];
      }
      return CAPY_AUDIO_OK;
    }
    /* EBML lacing (lacing == 3) */
    {
      size_t sizes[256], sum = 0u, data_pos;
      uint64_t f0 = 0u;
      int u0 = 0;
      int64_t cur;
      if (!wv_read_vint(blk, len, &pos, &f0, &u0) || u0 || f0 > len) {
        return CAPY_AUDIO_ERR_CORRUPT_DATA;
      }
      sizes[0] = (size_t)f0;
      sum = sizes[0];
      cur = (int64_t)f0;
      for (i = 1u; i + 1u < nframes; ++i) {
        size_t vstart = pos;
        uint64_t raw = 0u;
        int ru = 0, vlen;
        int64_t bias, delta;
        if (!wv_read_vint(blk, len, &pos, &raw, &ru) || ru) {
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        }
        vlen = (int)(pos - vstart);
        bias = (int64_t)(((uint64_t)1u << (7 * vlen - 1)) - 1u);
        delta = (int64_t)raw - bias;
        cur += delta;
        if (cur < 0 || (uint64_t)cur > len - sum) return CAPY_AUDIO_ERR_CORRUPT_DATA;
        sizes[i] = (size_t)cur;
        sum += sizes[i];
      }
      if (sum > len - pos) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      sizes[nframes - 1u] = (len - pos) - sum;
      data_pos = pos;
      for (i = 0u; i < nframes; ++i) {
        int rc = cb(blk + data_pos, sizes[i], ctx);
        if (rc != CAPY_AUDIO_OK) return rc;
        data_pos += sizes[i];
      }
      return CAPY_AUDIO_OK;
    }
  }
}

static int wv_iter_packets(const uint8_t *d, size_t seg_pos, size_t seg_end,
                           uint64_t want_trk, wv_pkt_cb cb, void *ctx) {
  size_t pos = seg_pos;
  while (pos < seg_end) {
    uint32_t cid = 0u;
    uint64_t csz = 0u;
    int cunk = 0;
    size_t cend;
    if (!wv_read_id(d, seg_end, &pos, &cid) ||
        !wv_read_vint(d, seg_end, &pos, &csz, &cunk)) {
      break;
    }
    cend = (cunk || csz > seg_end - pos) ? seg_end : (pos + (size_t)csz);
    if (cid == 0x1F43B675u) { /* Cluster */
      size_t p = pos;
      while (p < cend) {
        uint32_t bid = 0u;
        uint64_t bsz = 0u;
        int bunk = 0;
        size_t bend;
        if (!wv_read_id(d, cend, &p, &bid) ||
            !wv_read_vint(d, cend, &p, &bsz, &bunk)) {
          break;
        }
        if (bunk || bsz > cend - p) break;
        bend = p + (size_t)bsz;
        if (bid == 0xA3u) { /* SimpleBlock */
          int rc = wv_dispatch_block(d + p, (size_t)bsz, want_trk, cb, ctx);
          if (rc != CAPY_AUDIO_OK) return rc;
        } else if (bid == 0xA0u) { /* BlockGroup */
          size_t g = p;
          while (g < bend) {
            uint32_t gid = 0u;
            uint64_t gsz = 0u;
            int gunk = 0;
            if (!wv_read_id(d, bend, &g, &gid) ||
                !wv_read_vint(d, bend, &g, &gsz, &gunk) ||
                gunk || gsz > bend - g) {
              break;
            }
            if (gid == 0xA1u) { /* Block */
              int rc = wv_dispatch_block(d + g, (size_t)gsz, want_trk, cb, ctx);
              if (rc != CAPY_AUDIO_OK) return rc;
            }
            g += (size_t)gsz;
          }
        }
        p = bend;
      }
    }
    pos = cend;
  }
  return CAPY_AUDIO_OK;
}

struct wv_dec_ctx {
  const struct capy_audio_allocator *alloc;
  const struct capy_audio_limits *limits;
  const struct wv_track *trk;
  struct capy_vorbis_identification id;
  struct capy_vorbis_setup_summary summary;
  struct capy_vorbis_setup_workspace *setup;
  struct capy_vorbis_huffman *trees;
  struct capy_vorbis_mdct_plan plans[2];
  struct capy_vorbis_synthesis_state state;
  float *spectrum, *packet_work, *previous, *pcm, *pcm_scratch, *synth_work;
  uint8_t *classes, *curve;
  struct capy_vorbis_floor1_values *floors, *floor_scratch;
  size_t total;
  unsigned n;
  uint32_t packets;
  uint64_t vectors;
  uint64_t produced;
  uint8_t *out_buf;
  size_t out_cap;
};

static int wv_decode_cb(const uint8_t *pkt, size_t len, void *vctx) {
  struct wv_dec_ctx *c = (struct wv_dec_ctx *)vctx;
  struct capy_vorbis_audio_packet_result decoded;
  struct capy_vorbis_synthesis_result made;
  uint32_t pkt_vecs;
  uint64_t need_bytes;
  size_t i;
  int rc;

  if (!len || len > WV_PACKET_CAP) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  if (++c->packets > WV_PACKETS_CAP || c->packets > c->limits->max_chunks) {
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  }
  if (!c->vectors) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  pkt_vecs = c->vectors > 1000000u ? 1000000u : (uint32_t)c->vectors;
  rc = capy_vorbis_audio_packet_decode(pkt, len, WV_PACKET_CAP,
      c->trk->hdr[2], c->trk->hdr_len[2], &c->summary, c->setup, c->trees,
      c->summary.books, c->id.channels, c->id.blocksize_small, c->n, pkt_vecs,
      65536.0f, c->spectrum, c->total, c->floors, c->floor_scratch,
      c->packet_work, 5u * c->total, c->classes, c->total, &decoded);
  if (rc != CAPY_AUDIO_OK) return rc;
  if (decoded.vectors > c->vectors) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  c->vectors -= decoded.vectors;
  rc = capy_vorbis_synthesis_finish(&c->summary, c->setup, &decoded.window,
      &c->plans[decoded.window.blockflag], c->floors, c->id.channels, 65536.0f,
      c->spectrum, c->total, c->previous,
      (size_t)c->id.channels * CAPY_VORBIS_BLOCK_SAMPLES,
      c->pcm, (size_t)c->id.channels * c->n,
      c->pcm_scratch, (size_t)c->id.channels * c->n,
      c->synth_work, ((size_t)c->id.channels + 3u) * c->n,
      c->curve, c->n / 2u, &c->state, &made);
  if (rc != CAPY_AUDIO_OK) return rc;
  if (made.frames == 0u) return CAPY_AUDIO_OK;
  if (c->produced > c->limits->max_frames ||
      made.frames > c->limits->max_frames - c->produced) {
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  }
  need_bytes = (c->produced + made.frames) * (uint64_t)c->id.channels * 2u;
  if (need_bytes > c->limits->max_output_bytes ||
      need_bytes > CAPY_AUDIO_MAX_OUTPUT_BYTES) {
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  }
  if (need_bytes > c->out_cap) {
    size_t ncap = c->out_cap ? c->out_cap : 65536u;
    uint8_t *nb;
    size_t copy_n = (size_t)c->produced * c->id.channels * 2u;
    while (ncap < (size_t)need_bytes) {
      ncap = (ncap > c->limits->max_output_bytes / 2u)
                 ? c->limits->max_output_bytes : ncap * 2u;
    }
    nb = (uint8_t *)c->alloc->alloc(ncap, c->alloc->user_data);
    if (!nb) return CAPY_AUDIO_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < copy_n; ++i) nb[i] = c->out_buf[i];
    if (c->out_buf) c->alloc->free(c->out_buf, c->alloc->user_data);
    c->out_buf = nb;
    c->out_cap = ncap;
  }
  for (i = 0u; i < made.frames * c->id.channels; ++i) {
    float val = c->pcm[i];
    int32_t s = val >= 1.0f ? 32767 : val <= -1.0f ? -32768
                            : (int32_t)(val * 32768.0f);
    size_t at = ((size_t)c->produced * c->id.channels + i) * 2u;
    c->out_buf[at] = (uint8_t)(s & 0xFF);
    c->out_buf[at + 1u] = (uint8_t)(((uint32_t)s >> 8) & 0xFFu);
  }
  c->produced += made.frames;
  return CAPY_AUDIO_OK;
}

int capy_webm_vorbis_codec_supported(void) { return 1; }

int capy_webm_vorbis_query_memory(const uint8_t *data, size_t size,
                                  const struct capy_audio_limits *limits,
                                  struct capy_audio_metadata *out_metadata) {
  struct capy_audio_limits defs;
  struct wv_track trk;
  struct capy_vorbis_identification id;
  struct capy_vorbis_comments comments;
  size_t seg_pos = 0u, seg_end = 0u;
  int rc;
  if (!data || !out_metadata) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  *out_metadata = (struct capy_audio_metadata){0};
  if (!limits) { capy_audio_default_limits(&defs); limits = &defs; }
  if (size > limits->max_input_bytes) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  rc = wv_locate_segment(data, size, &seg_pos, &seg_end, &trk);
  if (rc != CAPY_AUDIO_OK) return rc;
  rc = capy_vorbis_parse_identification(trk.hdr[0], trk.hdr_len[0], limits, &id);
  if (rc != CAPY_AUDIO_OK) return rc;
  rc = capy_vorbis_parse_comments(trk.hdr[1], trk.hdr_len[1], limits, &comments);
  if (rc != CAPY_AUDIO_OK) return rc;
  out_metadata->container = CAPY_AUDIO_CONTAINER_WEBM_VORBIS;
  out_metadata->sample_format = CAPY_AUDIO_SAMPLE_S16_LE;
  out_metadata->sample_rate = id.sample_rate;
  out_metadata->channels = id.channels;
  out_metadata->bits_per_sample = 16u;
  out_metadata->block_align = (uint16_t)(id.channels * 2u);
  out_metadata->frame_count = 0u;
  out_metadata->pcm_bytes = 0u;
  return CAPY_AUDIO_OK;
}

int capy_webm_vorbis_decode_memory(const uint8_t *data, size_t size,
                                   const struct capy_audio_allocator *allocator,
                                   const struct capy_audio_limits *limits,
                                   struct capy_audio_pcm *out) {
  struct capy_audio_limits defs;
  struct wv_scratch s;
  struct wv_track trk;
  struct wv_dec_ctx c = {0};
  struct capy_vorbis_comments comments;
  struct capy_vorbis_huffman_node *nodes;
  uint8_t *lengths;
  float *small_trig, *large_trig;
  int32_t *small_bitrev, *large_bitrev;
  size_t seg_pos = 0u, seg_end = 0u, node_count = 0u;
  const struct capy_vorbis_setup_limits setup_limits = {
    WV_PACKET_CAP, 256u, 262144u, 1048576u, {65536u, 64u, 1048576u}
  };
  int rc;

  if (!out) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  *out = (struct capy_audio_pcm){0};
  if (!data || !allocator || !allocator->alloc || !allocator->free) {
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  }
  if (!limits) { capy_audio_default_limits(&defs); limits = &defs; }
  if (size > limits->max_input_bytes) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;

  s = (struct wv_scratch){.alloc = allocator, .rem = WV_WORK_CAP};
  rc = wv_locate_segment(data, size, &seg_pos, &seg_end, &trk);
  if (rc != CAPY_AUDIO_OK) return rc;
  rc = capy_vorbis_parse_identification(trk.hdr[0], trk.hdr_len[0], limits, &c.id);
  if (rc != CAPY_AUDIO_OK) return rc;
  rc = capy_vorbis_parse_comments(trk.hdr[1], trk.hdr_len[1], limits, &comments);
  if (rc != CAPY_AUDIO_OK) return rc;

#define WV_ALLOC(T, var, cnt) \
  var = (T *)wv_reserve(&s, (size_t)(cnt) * sizeof(T)); \
  if (!var) { rc = s.err; goto done; }

  WV_ALLOC(struct capy_vorbis_setup_workspace, c.setup, 1u);
  WV_ALLOC(struct capy_vorbis_huffman, c.trees, 256u);
  WV_ALLOC(struct capy_vorbis_huffman_node, nodes, WV_NODE_CAP);
  WV_ALLOC(uint8_t, lengths, 65536u);
  rc = capy_vorbis_setup_prepare(trk.hdr[2], trk.hdr_len[2], c.id.channels,
      &setup_limits, c.setup, lengths, 65536u, c.trees, 256u, nodes,
      WV_NODE_CAP, &node_count, &c.summary);
  if (rc != CAPY_AUDIO_OK) goto done;

  c.n = c.id.blocksize_large;
  c.total = (size_t)c.id.channels * c.n / 2u;
  WV_ALLOC(float, small_trig, c.id.blocksize_small + c.id.blocksize_small / 4u);
  WV_ALLOC(int32_t, small_bitrev, c.id.blocksize_small / 4u);
  WV_ALLOC(float, large_trig, c.n + c.n / 4u);
  WV_ALLOC(int32_t, large_bitrev, c.n / 4u);
  rc = capy_vorbis_mdct_plan_init(c.id.blocksize_small, small_trig,
      c.id.blocksize_small + c.id.blocksize_small / 4u, small_bitrev,
      c.id.blocksize_small / 4u, &c.plans[0]);
  if (rc != CAPY_AUDIO_OK) goto done;
  rc = capy_vorbis_mdct_plan_init(c.n, large_trig, c.n + c.n / 4u,
      large_bitrev, c.n / 4u, &c.plans[1]);
  if (rc != CAPY_AUDIO_OK) goto done;

  WV_ALLOC(float, c.spectrum, c.total);
  WV_ALLOC(float, c.packet_work, 5u * c.total);
  WV_ALLOC(uint8_t, c.classes, c.total);
  WV_ALLOC(struct capy_vorbis_floor1_values, c.floors, c.id.channels);
  WV_ALLOC(struct capy_vorbis_floor1_values, c.floor_scratch, c.id.channels);
  WV_ALLOC(float, c.previous, (size_t)c.id.channels * CAPY_VORBIS_BLOCK_SAMPLES);
  WV_ALLOC(float, c.pcm, (size_t)c.id.channels * c.n);
  WV_ALLOC(float, c.pcm_scratch, (size_t)c.id.channels * c.n);
  WV_ALLOC(float, c.synth_work, ((size_t)c.id.channels + 3u) * c.n);
  WV_ALLOC(uint8_t, c.curve, c.n / 2u);
#undef WV_ALLOC

  c.alloc = allocator;
  c.limits = limits;
  c.trk = &trk;
  c.vectors = WV_VECTORS_CAP;
  rc = wv_iter_packets(data, seg_pos, seg_end, trk.track_num, wv_decode_cb, &c);
  if (rc != CAPY_AUDIO_OK) goto done;
  if (c.produced == 0u) { rc = CAPY_AUDIO_ERR_TRUNCATED_DATA; goto done; }

  out->metadata = (struct capy_audio_metadata){
    .container = CAPY_AUDIO_CONTAINER_WEBM_VORBIS,
    .sample_format = CAPY_AUDIO_SAMPLE_S16_LE,
    .sample_rate = c.id.sample_rate,
    .channels = c.id.channels,
    .bits_per_sample = 16u,
    .block_align = (uint16_t)(c.id.channels * 2u),
    .frame_count = c.produced,
    .pcm_bytes = (size_t)c.produced * c.id.channels * 2u
  };
  out->samples = c.out_buf;
  out->allocator = *allocator;
  c.out_buf = 0;
  rc = CAPY_AUDIO_OK;

done:
  if (c.out_buf) allocator->free(c.out_buf, allocator->user_data);
  while (s.count) allocator->free(s.items[--s.count], allocator->user_data);
  return rc;
}

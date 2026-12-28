/*
 * src/audio/opus_frame.c — RFC 6716 §3 TOC/framing, RFC 7845 OpusHead,
 * Ogg-Opus (via ogg_reader.c) and WebM A_OPUS (pure EBML) extractors.
 */
#include "opus_frame.h"
#include "internal/opus_math.h"

#define OPUS_MAX_PACKET_BYTES 65536u
#define OPUS_OGG_MAX_PAGES 65536u

static uint16_t rd_le16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int eq_bytes(const uint8_t *p, size_t len, const char *lit, size_t n) {
  size_t i;
  if (len != n) return 0;
  for (i = 0u; i < n; ++i) {
    if (p[i] != (uint8_t)lit[i]) return 0;
  }
  return 1;
}

int capy_opus_parse_toc(uint8_t toc_byte, struct capy_opus_toc *out) {
  uint8_t cfg;
  static const uint32_t silk_fs[4] = { 480u, 960u, 1920u, 2880u };
  static const uint32_t hyb_fs[2] = { 480u, 960u };
  static const uint32_t celt_fs[4] = { 120u, 240u, 480u, 960u };
  if (!out) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  cfg = (uint8_t)(toc_byte >> 3);
  out->raw = toc_byte;
  out->config = cfg;
  out->stereo = (uint8_t)((toc_byte >> 2) & 1u);
  out->code = (uint8_t)(toc_byte & 3u);
  if (cfg <= 11u) {
    out->mode = CAPY_OPUS_MODE_SILK;
    out->bw = (enum capy_opus_bandwidth)(cfg / 4u);
    out->frame_samples = silk_fs[cfg & 3u];
  } else if (cfg <= 15u) {
    out->mode = CAPY_OPUS_MODE_HYBRID;
    out->bw = (cfg <= 13u) ? CAPY_OPUS_BW_SWB : CAPY_OPUS_BW_FB;
    out->frame_samples = hyb_fs[cfg & 1u];
  } else {
    static const enum capy_opus_bandwidth celt_bw[4] = {
      CAPY_OPUS_BW_NB, CAPY_OPUS_BW_WB, CAPY_OPUS_BW_SWB, CAPY_OPUS_BW_FB
    };
    out->mode = CAPY_OPUS_MODE_CELT;
    out->bw = celt_bw[(cfg - 16u) / 4u];
    out->frame_samples = celt_fs[cfg & 3u];
  }
  return CAPY_AUDIO_OK;
}

static int read_frame_len(const uint8_t *d, size_t end, size_t *pos,
                          uint32_t *out_len) {
  uint8_t b0;
  if (*pos >= end) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  b0 = d[(*pos)++];
  if (b0 < 252u) {
    *out_len = (uint32_t)b0;
  } else {
    if (*pos >= end) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    *out_len = (uint32_t)b0 + (uint32_t)d[(*pos)++] * 4u;
  }
  return CAPY_AUDIO_OK;
}

int capy_opus_parse_packet(const uint8_t *data, size_t size,
                           struct capy_opus_packet *out) {
  size_t pos = 1u, end = size;
  uint32_t i;
  if (!out || (!data && size > 0u)) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  capy_opus_memset(out, 0u, sizeof(*out));
  if (size == 0u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  capy_opus_parse_toc(data[0], &out->toc);

  switch (out->toc.code) {
  case 0u:
    out->frame_count = 1u;
    out->frames[0] = data + 1u;
    out->frame_lens[0] = (uint32_t)(size - 1u);
    break;
  case 1u:
    if (((size - 1u) & 1u) != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    out->frame_count = 2u;
    out->frame_lens[0] = (uint32_t)((size - 1u) / 2u);
    out->frame_lens[1] = out->frame_lens[0];
    out->frames[0] = data + 1u;
    out->frames[1] = data + 1u + out->frame_lens[0];
    break;
  case 2u: {
    uint32_t len0 = 0u;
    int rc = read_frame_len(data, end, &pos, &len0);
    if (rc != CAPY_AUDIO_OK) return rc;
    if (len0 > end - pos) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    out->vbr = 1u;
    out->frame_count = 2u;
    out->frames[0] = data + pos;
    out->frame_lens[0] = len0;
    pos += len0;
    out->frames[1] = data + pos;
    out->frame_lens[1] = (uint32_t)(end - pos);
    break;
  }
  case 3u: {
    uint8_t fb, m;
    if (pos >= end) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    fb = data[pos++];
    out->vbr = (uint8_t)((fb >> 7) & 1u);
    out->has_padding = (uint8_t)((fb >> 6) & 1u);
    m = (uint8_t)(fb & 0x3Fu);
    if (m == 0u || m > CAPY_OPUS_MAX_FRAMES_PER_PKT)
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    out->frame_count = (uint32_t)m;
    if ((uint64_t)m * (uint64_t)out->toc.frame_samples > CAPY_OPUS_MAX_PKT_SAMPLES)
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    if (out->has_padding) {
      uint32_t pad = 0u;
      for (;;) {
        uint8_t pb;
        uint32_t add;
        if (pos >= end) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
        pb = data[pos++];
        add = (pb == 255u) ? 254u : (uint32_t)pb;
        if (pad > UINT32_MAX - add || add > end - pos)
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        pad += add;
        end -= add;
        if (pb < 255u) break;
      }
      out->padding_bytes = pad;
    }
    if (out->vbr) {
      size_t pay_start, rem;
      for (i = 0u; i + 1u < out->frame_count; ++i) {
        uint32_t flen = 0u;
        int rc = read_frame_len(data, end, &pos, &flen);
        if (rc != CAPY_AUDIO_OK) return rc;
        out->frame_lens[i] = flen;
      }
      pay_start = pos;
      rem = end - pay_start;
      for (i = 0u; i + 1u < out->frame_count; ++i) {
        if (out->frame_lens[i] > rem) return CAPY_AUDIO_ERR_CORRUPT_DATA;
        out->frames[i] = data + pay_start;
        pay_start += out->frame_lens[i];
        rem -= out->frame_lens[i];
      }
      out->frames[out->frame_count - 1u] = data + pay_start;
      out->frame_lens[out->frame_count - 1u] = (uint32_t)rem;
    } else {
      size_t rem = end - pos;
      uint32_t flen;
      if ((rem % out->frame_count) != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      flen = (uint32_t)(rem / out->frame_count);
      for (i = 0u; i < out->frame_count; ++i) {
        out->frames[i] = data + pos;
        out->frame_lens[i] = flen;
        pos += flen;
      }
    }
    break;
  }
  default:
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }

  if ((uint64_t)out->frame_count * (uint64_t)out->toc.frame_samples >
      CAPY_OPUS_MAX_PKT_SAMPLES) {
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  for (i = 0u; i < out->frame_count; ++i) {
    if (out->frame_lens[i] > 1275u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  }
  out->total_samples = out->frame_count * out->toc.frame_samples;
  return CAPY_AUDIO_OK;
}

int capy_opus_parse_head(const uint8_t *data, size_t size,
                         struct capy_opus_head *out) {
  uint8_t i;
  if (!out || !data) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  capy_opus_memset(out, 0u, sizeof(*out));
  if (size < 19u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (!eq_bytes(data, 8u, "OpusHead", 8u))
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  if (data[8] != 1u) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  out->version = data[8];
  out->channels = data[9];
  if (out->channels == 0u || out->channels > CAPY_OPUS_MAX_CHANNELS)
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  out->pre_skip = rd_le16(data + 10u);
  out->input_sample_rate = rd_le32(data + 12u);
  out->output_gain = (int16_t)rd_le16(data + 16u);
  out->mapping_family = data[18];

  if (out->mapping_family == 0u) {
    if (size < 19u || out->channels > 2u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
    out->stream_count = 1u;
    out->coupled_count = (out->channels == 2u) ? 1u : 0u;
    out->mapping[0] = 0u;
    if (out->channels == 2u) out->mapping[1] = 1u;
    return CAPY_AUDIO_OK;
  }
  if (out->mapping_family == 1u) {
    if (size < (size_t)21u + (size_t)out->channels)
      return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    out->stream_count = data[19];
    out->coupled_count = data[20];
    if (out->stream_count == 0u ||
        out->coupled_count > out->stream_count ||
        (unsigned)out->stream_count + (unsigned)out->coupled_count > 255u) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    for (i = 0u; i < out->channels; ++i) {
      uint8_t m = data[21u + i];
      if (m != 255u &&
          m >= (unsigned)out->stream_count + (unsigned)out->coupled_count) {
        return CAPY_AUDIO_ERR_CORRUPT_DATA;
      }
      out->mapping[i] = m;
    }
    return CAPY_AUDIO_OK;
  }
  return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
}

int capy_opus_ogg_init(struct capy_opus_ogg *r, const uint8_t *data, size_t size,
                       const struct capy_audio_limits *limits,
                       uint8_t *scratch, size_t scratch_cap) {
  size_t max_in, pkt_len = 0u;
  int rc;
  if (!r || !data || !scratch || scratch_cap < 19u)
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  capy_opus_memset(r, 0u, sizeof(*r));
  max_in = limits ? limits->max_input_bytes : (size_t)CAPY_AUDIO_MAX_OUTPUT_BYTES;
  rc = capy_ogg_reader_init(&r->ogg, data, size, max_in,
                            scratch_cap < OPUS_MAX_PACKET_BYTES
                                ? scratch_cap
                                : OPUS_MAX_PACKET_BYTES,
                            OPUS_OGG_MAX_PAGES);
  if (rc != CAPY_AUDIO_OK) return rc;
  rc = capy_ogg_reader_next(&r->ogg, scratch, scratch_cap, &pkt_len);
  if (rc <= 0) return rc < 0 ? rc : CAPY_AUDIO_ERR_TRUNCATED_DATA;
  rc = capy_opus_parse_head(scratch, pkt_len, &r->head);
  if (rc != CAPY_AUDIO_OK) return rc;
  if (limits && r->head.channels > limits->max_channels)
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  rc = capy_ogg_reader_next(&r->ogg, scratch, scratch_cap, &pkt_len);
  if (rc <= 0) return rc < 0 ? rc : CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (pkt_len < 8u || !eq_bytes(scratch, 8u, "OpusTags", 8u))
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  r->headers_done = 1;
  return CAPY_AUDIO_OK;
}

int capy_opus_ogg_next(struct capy_opus_ogg *r, uint8_t *scratch,
                       size_t scratch_cap, size_t *pkt_len,
                       uint64_t *out_granule, int *out_has_granule) {
  int rc;
  if (!r || !scratch || !pkt_len) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  *pkt_len = 0u;
  if (out_granule) *out_granule = 0u;
  if (out_has_granule) *out_has_granule = 0;
  if (!r->headers_done) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  if (r->ended) return 0;
  rc = capy_ogg_reader_next(&r->ogg, scratch, scratch_cap, pkt_len);
  if (rc == 0) {
    r->ended = 1;
    return 0;
  }
  if (rc < 0) return rc;
  if (r->ogg.packet_has_granule) {
    if (out_granule) *out_granule = r->ogg.packet_granule;
    if (out_has_granule) *out_has_granule = 1;
    if (r->ogg.flags & 4u) {
      r->end_granule = r->ogg.packet_granule;
      r->has_end_granule = 1;
    }
  }
  return 1;
}

/* ---- Pure src/audio/ EBML WebM A_OPUS reader (mirrors webm_vorbis.c) ---- */

static int ebml_read_id(const uint8_t *d, size_t sz, size_t *pos, uint32_t *out) {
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
  *out = v;
  return 1;
}

static int ebml_read_vint(const uint8_t *d, size_t sz, size_t *pos,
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

static uint64_t ebml_read_uint(const uint8_t *d, size_t len) {
  uint64_t v = 0u;
  size_t i;
  for (i = 0u; i < len; ++i) v = (v << 8) | d[i];
  return v;
}

static int64_t ebml_read_sint(const uint8_t *d, size_t len) {
  uint64_t v;
  if (len == 0u || len > 8u) return 0;
  v = (d[0] & 0x80u) ? UINT64_MAX : 0u;
  for (size_t i = 0u; i < len; ++i) v = (v << 8) | d[i];
  return (int64_t)v;
}

static int webm_parse_tracks(const uint8_t *d, size_t start, size_t end,
                             struct capy_opus_webm_info *info, int *found) {
  size_t pos = start;
  while (pos < end) {
    uint32_t id = 0u;
    uint64_t sz = 0u;
    int unk = 0;
    size_t sub_end;
    if (!ebml_read_id(d, end, &pos, &id) ||
        !ebml_read_vint(d, end, &pos, &sz, &unk)) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    if (unk || sz > end - pos) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    sub_end = pos + (size_t)sz;
    if (id == 0xAEu) { /* TrackEntry */
      uint64_t tnum = 0u, ttype = 0u, cdelay = 0u, spreroll = 0u;
      int is_opus = 0;
      const uint8_t *cp = 0;
      size_t cp_len = 0u, p2 = pos;
      while (p2 < sub_end) {
        uint32_t eid = 0u;
        uint64_t esz = 0u;
        int eunk = 0;
        if (!ebml_read_id(d, sub_end, &p2, &eid) ||
            !ebml_read_vint(d, sub_end, &p2, &esz, &eunk)) {
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        }
        if (eunk || esz > sub_end - p2) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
        if (eid == 0xD7u && esz <= 8u) tnum = ebml_read_uint(d + p2, (size_t)esz);
        else if (eid == 0x83u && esz <= 8u) ttype = ebml_read_uint(d + p2, (size_t)esz);
        else if (eid == 0x86u) is_opus = eq_bytes(d + p2, (size_t)esz, "A_OPUS", 6u);
        else if (eid == 0x63A2u) { cp = d + p2; cp_len = (size_t)esz; }
        else if (eid == 0x56AAu && esz <= 8u) cdelay = ebml_read_uint(d + p2, (size_t)esz);
        else if (eid == 0x56BBu && esz <= 8u) spreroll = ebml_read_uint(d + p2, (size_t)esz);
        p2 += (size_t)esz;
      }
      if (!*found && ttype == 2u && is_opus && tnum != 0u && cp && cp_len > 0u) {
        int rc = capy_opus_parse_head(cp, cp_len, &info->head);
        if (rc != CAPY_AUDIO_OK) return rc;
        info->track_num = tnum;
        info->codec_delay_ns = cdelay;
        info->seek_preroll_ns = spreroll;
        info->pre_skip_48k = cdelay
            ? (uint32_t)((cdelay * 48u + 500000u) / 1000000u)
            : (uint32_t)info->head.pre_skip;
        info->seek_preroll_48k = spreroll
            ? (uint32_t)((spreroll * 48u + 500000u) / 1000000u)
            : 0u;
        *found = 1;
      }
    }
    pos = sub_end;
  }
  return CAPY_AUDIO_OK;
}

int capy_opus_webm_parse(const uint8_t *data, size_t size,
                         const struct capy_audio_limits *limits,
                         struct capy_opus_webm_info *out) {
  size_t pos = 0u;
  uint32_t id = 0u;
  uint64_t esz = 0u;
  int unk = 0, found = 0;
  if (!data || !out) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  capy_opus_memset(out, 0u, sizeof(*out));
  if (limits && size > limits->max_input_bytes)
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  if (size < 12u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  if (!ebml_read_id(data, size, &pos, &id) || id != 0x1A45DFA3u ||
      !ebml_read_vint(data, size, &pos, &esz, &unk) || unk || esz > size - pos) {
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  }
  pos += (size_t)esz;
  while (pos < size) {
    if (!ebml_read_id(data, size, &pos, &id) ||
        !ebml_read_vint(data, size, &pos, &esz, &unk)) {
      return CAPY_AUDIO_ERR_CORRUPT_DATA;
    }
    if (id == 0x18538067u) { /* Segment */
      size_t end = (unk || esz > size - pos) ? size : (pos + (size_t)esz);
      size_t p = pos;
      out->seg_pos = pos;
      out->seg_end = end;
      while (p < end) {
        uint32_t cid = 0u;
        uint64_t csz = 0u;
        int cunk = 0;
        size_t cend;
        if (!ebml_read_id(data, end, &p, &cid) ||
            !ebml_read_vint(data, end, &p, &csz, &cunk)) {
          break;
        }
        cend = (cunk || csz > end - p) ? end : (p + (size_t)csz);
        if (cid == 0x1654AE6Bu) {
          int rc = webm_parse_tracks(data, p, cend, out, &found);
          if (rc != CAPY_AUDIO_OK) return rc;
          break;
        }
        if (cid == 0x1F43B675u) break;
        p = cend;
      }
      if (!found) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
      if (limits && out->head.channels > limits->max_channels)
        return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
      return CAPY_AUDIO_OK;
    }
    if (unk || esz > size - pos) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
    pos += (size_t)esz;
  }
  return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
}

static int webm_dispatch_block(const uint8_t *blk, size_t len,
                               uint64_t want_trk, int64_t discard_ns,
                               uint32_t *emitted, uint32_t max_packets,
                               capy_opus_packet_cb cb, void *ctx) {
  size_t pos = 0u;
  uint64_t tnum = 0u;
  int unk = 0;
  uint8_t flags, lacing;
  if (!ebml_read_vint(blk, len, &pos, &tnum, &unk) || unk)
    return CAPY_AUDIO_ERR_CORRUPT_DATA;
  if (len - pos < 3u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  flags = blk[pos + 2u];
  pos += 3u;
  if (tnum != want_trk) return CAPY_AUDIO_OK;
  lacing = (uint8_t)((flags >> 1) & 3u);
  if (lacing == 0u) {
    if (pos >= len) return CAPY_AUDIO_OK;
    if (*emitted >= max_packets) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
    (*emitted)++;
    return cb(blk + pos, len - pos, discard_ns, ctx);
  }
  if (pos >= len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
  {
    uint32_t nframes = (uint32_t)blk[pos++] + 1u;
    uint32_t i;
    if (lacing == 2u) { /* Fixed */
      size_t rem = len - pos, fsz;
      if ((rem % nframes) != 0u) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      fsz = rem / nframes;
      for (i = 0u; i < nframes; ++i) {
        if (*emitted >= max_packets) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
        (*emitted)++;
        int rc = cb(blk + pos, fsz, (i + 1u == nframes) ? discard_ns : 0, ctx);
        if (rc != CAPY_AUDIO_OK) return rc;
        pos += fsz;
      }
      return CAPY_AUDIO_OK;
    }
    if (lacing == 1u) { /* Xiph */
      size_t fsz[256], data_pos, total = 0u;
      for (i = 0u; i + 1u < nframes; ++i) {
        size_t s = 0u;
        for (;;) {
          uint8_t b;
          if (pos >= len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
          b = blk[pos++];
          s += b;
          if (s > len) return CAPY_AUDIO_ERR_CORRUPT_DATA;
          if (b != 255u) break;
        }
        fsz[i] = s;
        total += s;
      }
      if (total > len - pos) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      fsz[nframes - 1u] = (len - pos) - total;
      data_pos = pos;
      for (i = 0u; i < nframes; ++i) {
        if (*emitted >= max_packets) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
        (*emitted)++;
        int rc = cb(blk + data_pos, fsz[i],
                    (i + 1u == nframes) ? discard_ns : 0, ctx);
        if (rc != CAPY_AUDIO_OK) return rc;
        data_pos += fsz[i];
      }
      return CAPY_AUDIO_OK;
    }
    if (lacing == 3u) { /* EBML lacing */
      size_t fsz[256], total = 0u, data_pos;
      uint64_t first = 0u;
      int eunk = 0;
      if (!ebml_read_vint(blk, len, &pos, &first, &eunk) || eunk || first > len)
        return CAPY_AUDIO_ERR_CORRUPT_DATA;
      fsz[0] = (size_t)first;
      total = fsz[0];
      for (i = 1u; i + 1u < nframes; ++i) {
        uint64_t raw = 0u;
        size_t before = pos;
        int64_t bias, delta;
        if (!ebml_read_vint(blk, len, &pos, &raw, &eunk) || eunk)
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        bias = ((int64_t)1 << (7 * (int)(pos - before) - 1)) - 1;
        delta = (int64_t)raw - bias;
        if ((int64_t)fsz[i - 1u] + delta < 0 ||
            (uint64_t)((int64_t)fsz[i - 1u] + delta) > len) {
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        }
        fsz[i] = (size_t)((int64_t)fsz[i - 1u] + delta);
        total += fsz[i];
      }
      if (total > len - pos) return CAPY_AUDIO_ERR_CORRUPT_DATA;
      fsz[nframes - 1u] = (len - pos) - total;
      data_pos = pos;
      for (i = 0u; i < nframes; ++i) {
        if (*emitted >= max_packets) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
        (*emitted)++;
        int rc = cb(blk + data_pos, fsz[i],
                    (i + 1u == nframes) ? discard_ns : 0, ctx);
        if (rc != CAPY_AUDIO_OK) return rc;
        data_pos += fsz[i];
      }
      return CAPY_AUDIO_OK;
    }
  }
  return CAPY_AUDIO_ERR_CORRUPT_DATA;
}

int capy_opus_webm_iterate(const uint8_t *data, size_t size,
                           const struct capy_opus_webm_info *info,
                           uint32_t max_packets,
                           capy_opus_packet_cb cb, void *ctx) {
  size_t pos;
  uint32_t emitted = 0u;
  if (!data || !info || !cb || info->seg_end > size ||
      info->seg_pos > info->seg_end) {
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  }
  pos = info->seg_pos;
  while (pos < info->seg_end) {
    uint32_t cid = 0u;
    uint64_t csz = 0u;
    int cunk = 0;
    size_t cend;
    if (!ebml_read_id(data, info->seg_end, &pos, &cid) ||
        !ebml_read_vint(data, info->seg_end, &pos, &csz, &cunk)) {
      break;
    }
    cend = (cunk || csz > info->seg_end - pos) ? info->seg_end : (pos + (size_t)csz);
    if (cid == 0x1F43B675u) { /* Cluster */
      size_t p = pos;
      while (p < cend) {
        uint32_t bid = 0u;
        uint64_t bsz = 0u;
        int bunk = 0;
        size_t bend;
        if (!ebml_read_id(data, cend, &p, &bid) ||
            !ebml_read_vint(data, cend, &p, &bsz, &bunk)) {
          return CAPY_AUDIO_ERR_CORRUPT_DATA;
        }
        if (bunk || bsz > cend - p) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
        bend = p + (size_t)bsz;
        if (bid == 0xA3u) { /* SimpleBlock */
          int rc = webm_dispatch_block(data + p, (size_t)bsz, info->track_num,
                                       0, &emitted, max_packets, cb, ctx);
          if (rc != CAPY_AUDIO_OK) return rc;
        } else if (bid == 0xA0u) { /* BlockGroup */
          size_t gp = p;
          const uint8_t *blk = 0;
          size_t blk_len = 0u;
          int64_t discard_ns = 0;
          while (gp < bend) {
            uint32_t gid = 0u;
            uint64_t gsz = 0u;
            int gunk = 0;
            if (!ebml_read_id(data, bend, &gp, &gid) ||
                !ebml_read_vint(data, bend, &gp, &gsz, &gunk)) {
              return CAPY_AUDIO_ERR_CORRUPT_DATA;
            }
            if (gunk || gsz > bend - gp) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
            if (gid == 0xA1u) { blk = data + gp; blk_len = (size_t)gsz; }
            else if (gid == 0x75A2u && gsz <= 8u)
              discard_ns = ebml_read_sint(data + gp, (size_t)gsz);
            gp += (size_t)gsz;
          }
          if (blk && blk_len > 0u) {
            int rc = webm_dispatch_block(blk, blk_len, info->track_num,
                                         discard_ns, &emitted, max_packets, cb, ctx);
            if (rc != CAPY_AUDIO_OK) return rc;
          }
        }
        p = bend;
      }
    }
    pos = cend;
  }
  return CAPY_AUDIO_OK;
}

int capy_opus_probe_container(const uint8_t *data, size_t size) {
  if (!data || size < 4u) return 0;
  if (data[0] == 'O' && data[1] == 'g' && data[2] == 'g' && data[3] == 'S') {
    if (size >= 36u) {
      size_t nseg = data[26];
      if (27u + nseg + 8u <= size &&
          eq_bytes(data + 27u + nseg, 8u, "OpusHead", 8u)) {
        return 1;
      }
    }
    return 0;
  }
  if (data[0] == 0x1Au && data[1] == 0x45u && data[2] == 0xDFu && data[3] == 0xA3u) {
    struct capy_opus_webm_info info;
    if (capy_opus_webm_parse(data, size, 0, &info) == CAPY_AUDIO_OK) return 2;
  }
  return 0;
}

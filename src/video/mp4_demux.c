#include "mp4_demux.h"
#include "capy_video.h"

static uint16_t mp4_u16be(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t mp4_u32be(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t mp4_u64be(const uint8_t *p) {
  return ((uint64_t)mp4_u32be(p) << 32) | (uint64_t)mp4_u32be(p + 4u);
}

static int mp4_eq4(const uint8_t *p, const char *s) {
  return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
         p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

struct mp4_box {
  size_t box_off;
  size_t payload_off;
  size_t payload_len;
  size_t next_off;
  uint8_t type[4];
};

static int mp4_read_box(const uint8_t *data, size_t pos, size_t end,
                        struct mp4_box *out) {
  uint64_t bsz;
  size_t hdr = 8u;
  if (pos > end || end - pos < 8u) return 0;
  bsz = (uint64_t)mp4_u32be(data + pos);
  out->type[0] = data[pos + 4u];
  out->type[1] = data[pos + 5u];
  out->type[2] = data[pos + 6u];
  out->type[3] = data[pos + 7u];
  if (bsz == 0u) {
    bsz = (uint64_t)(end - pos);
  } else if (bsz == 1u) {
    if (end - pos < 16u) return 0;
    bsz = mp4_u64be(data + pos + 8u);
    hdr = 16u;
    if (bsz < 16u) return 0;
  } else if (bsz < 8u) {
    return 0;
  }
  if (bsz > (uint64_t)(end - pos)) return 0;
  out->box_off = pos;
  out->payload_off = pos + hdr;
  out->payload_len = (size_t)bsz - hdr;
  out->next_off = pos + (size_t)bsz;
  return 1;
}

static void mp4_reset(struct mp4_demux *m) {
  size_t i;
  m->codec = MP4_CODEC_NONE;
  m->track_id = 0u;
  m->width = 0u;
  m->height = 0u;
  m->timescale = 0u;
  m->duration_ts = 0u;
  m->sample_count = 0u;
  m->moov_sample_count = 0u;
  m->fps_num = 25u;
  m->fps_den = 1u;
  m->default_delay_ms = 40u;
  m->nal_length_size = 4u;
  m->sps_count = 0u;
  m->pps_count = 0u;
  for (i = 0u; i < MP4_MAX_PARAM_SETS; ++i) {
    m->sps[i].offset = 0u;
    m->sps[i].size = 0u;
    m->pps[i].offset = 0u;
    m->pps[i].size = 0u;
  }
  m->stts_off = 0u;
  m->stts_len = 0u;
  m->stsc_off = 0u;
  m->stsc_len = 0u;
  m->stsz_off = 0u;
  m->stsz_len = 0u;
  m->stsz_is_stz2 = 0;
  m->stco_off = 0u;
  m->stco_len = 0u;
  m->stco_is_64 = 0;
  m->stss_off = 0u;
  m->stss_len = 0u;
  m->has_stss = 0;
  m->trex_default_dur = 0u;
  m->trex_default_size = 0u;
  m->trex_default_flags = 0u;
  m->has_fragments = 0;
}

static int mp4_parse_avcc(const uint8_t *data, size_t off, size_t len,
                          struct mp4_demux *m) {
  size_t pos = 0u;
  uint8_t n_sps, n_pps, i;
  if (len < 7u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (data[off] != 1u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  m->nal_length_size = (uint8_t)((data[off + 4u] & 0x03u) + 1u);
  n_sps = (uint8_t)(data[off + 5u] & 0x1Fu);
  pos = 6u;
  m->sps_count = 0u;
  for (i = 0u; i < n_sps; ++i) {
    uint16_t slen;
    if (len - pos < 2u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    slen = mp4_u16be(data + off + pos);
    pos += 2u;
    if ((size_t)slen > len - pos) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (slen > 0u && m->sps_count < MP4_MAX_PARAM_SETS) {
      m->sps[m->sps_count].offset = off + pos;
      m->sps[m->sps_count].size = (size_t)slen;
      m->sps_count++;
    }
    pos += (size_t)slen;
  }
  if (pos >= len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  n_pps = data[off + pos++];
  m->pps_count = 0u;
  for (i = 0u; i < n_pps; ++i) {
    uint16_t plen;
    if (len - pos < 2u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    plen = mp4_u16be(data + off + pos);
    pos += 2u;
    if ((size_t)plen > len - pos) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (plen > 0u && m->pps_count < MP4_MAX_PARAM_SETS) {
      m->pps[m->pps_count].offset = off + pos;
      m->pps[m->pps_count].size = (size_t)plen;
      m->pps_count++;
    }
    pos += (size_t)plen;
  }
  return CAPY_VIDEO_OK;
}

static int mp4_esds_is_jpeg(const uint8_t *data, size_t off, size_t len) {
  size_t pos = 4u; /* FullBox version+flags */
  while (pos + 2u < len) {
    uint8_t tag = data[off + pos++];
    uint32_t dlen = 0u;
    int k;
    for (k = 0; k < 4 && pos < len; ++k) {
      uint8_t b = data[off + pos++];
      dlen = (dlen << 7) | (uint32_t)(b & 0x7Fu);
      if ((b & 0x80u) == 0u) break;
    }
    if (tag == 0x03u) {
      /* ES_Descriptor: ES_ID(2) + flags(1) + optional fields */
      uint8_t flags;
      if (len - pos < 3u) return 0;
      flags = data[off + pos + 2u];
      pos += 3u;
      if (flags & 0x80u) pos += 2u;
      if (flags & 0x40u) {
        if (pos >= len) return 0;
        pos += 1u + (size_t)data[off + pos];
      }
      if (flags & 0x20u) pos += 2u;
      continue;
    }
    if (tag == 0x04u) {
      /* DecoderConfigDescriptor: objectTypeIndication is first byte */
      if (pos >= len) return 0;
      return data[off + pos] == 0x6Cu ? 1 : 0;
    }
    if ((size_t)dlen > len - pos) break;
    pos += (size_t)dlen;
  }
  return 0;
}

static void mp4_parse_stsd(const uint8_t *data, size_t off, size_t len,
                           struct mp4_demux *m) {
  struct mp4_box entry;
  uint32_t count;
  if (len < 16u) return;
  count = mp4_u32be(data + off + 4u);
  if (count == 0u) return;
  if (!mp4_read_box(data, off + 8u, off + len, &entry)) return;
  if (entry.payload_len < 78u) return;
  m->width = mp4_u16be(data + entry.payload_off + 24u);
  m->height = mp4_u16be(data + entry.payload_off + 26u);
  if (mp4_eq4(entry.type, "avc1") || mp4_eq4(entry.type, "avc3")) {
    size_t cpos = entry.payload_off + 78u;
    size_t cend = entry.payload_off + entry.payload_len;
    struct mp4_box child;
    m->codec = MP4_CODEC_H264;
    while (mp4_read_box(data, cpos, cend, &child)) {
      if (mp4_eq4(child.type, "avcC")) {
        (void)mp4_parse_avcc(data, child.payload_off, child.payload_len, m);
        break;
      }
      if (child.next_off <= cpos) break;
      cpos = child.next_off;
    }
  } else if (mp4_eq4(entry.type, "jpeg") || mp4_eq4(entry.type, "mjpa") ||
             mp4_eq4(entry.type, "mjpb") || mp4_eq4(entry.type, "MJPG")) {
    m->codec = MP4_CODEC_MJPEG;
  } else if (mp4_eq4(entry.type, "mp4v")) {
    size_t cpos = entry.payload_off + 78u;
    size_t cend = entry.payload_off + entry.payload_len;
    struct mp4_box child;
    int saw_esds = 0;
    m->codec = MP4_CODEC_UNSUPPORTED;
    while (mp4_read_box(data, cpos, cend, &child)) {
      if (mp4_eq4(child.type, "esds")) {
        saw_esds = 1;
        if (mp4_esds_is_jpeg(data, child.payload_off, child.payload_len)) {
          m->codec = MP4_CODEC_MJPEG;
        }
        break;
      }
      if (child.next_off <= cpos) break;
      cpos = child.next_off;
    }
    if (!saw_esds) m->codec = MP4_CODEC_MJPEG;
  } else {
    m->codec = MP4_CODEC_UNSUPPORTED;
  }
}

static void mp4_parse_stbl(const uint8_t *data, size_t off, size_t len,
                           struct mp4_demux *m) {
  size_t pos = off;
  size_t end = off + len;
  struct mp4_box b;
  while (mp4_read_box(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "stsd")) {
      mp4_parse_stsd(data, b.payload_off, b.payload_len, m);
    } else if (mp4_eq4(b.type, "stts") && b.payload_len >= 8u) {
      m->stts_off = b.payload_off;
      m->stts_len = b.payload_len;
    } else if (mp4_eq4(b.type, "stsc") && b.payload_len >= 8u) {
      m->stsc_off = b.payload_off;
      m->stsc_len = b.payload_len;
    } else if (mp4_eq4(b.type, "stsz") && b.payload_len >= 12u) {
      m->stsz_off = b.payload_off;
      m->stsz_len = b.payload_len;
      m->stsz_is_stz2 = 0;
      m->moov_sample_count = mp4_u32be(data + b.payload_off + 8u);
    } else if (mp4_eq4(b.type, "stz2") && b.payload_len >= 12u) {
      m->stsz_off = b.payload_off;
      m->stsz_len = b.payload_len;
      m->stsz_is_stz2 = 1;
      m->moov_sample_count = mp4_u32be(data + b.payload_off + 8u);
    } else if (mp4_eq4(b.type, "stco") && b.payload_len >= 8u) {
      m->stco_off = b.payload_off;
      m->stco_len = b.payload_len;
      m->stco_is_64 = 0;
    } else if (mp4_eq4(b.type, "co64") && b.payload_len >= 8u) {
      m->stco_off = b.payload_off;
      m->stco_len = b.payload_len;
      m->stco_is_64 = 1;
    } else if (mp4_eq4(b.type, "stss") && b.payload_len >= 8u) {
      m->stss_off = b.payload_off;
      m->stss_len = b.payload_len;
      m->has_stss = 1;
    }
    if (b.next_off <= pos) break;
    pos = b.next_off;
  }
}

static int mp4_parse_trak(const uint8_t *data, size_t off, size_t len,
                          unsigned int depth, struct mp4_demux *cand) {
  size_t pos = off;
  size_t end = off + len;
  struct mp4_box b;
  int is_video = 0;
  int saw_hdlr = 0;
  if (depth >= MP4_MAX_DEPTH) return 0;
  mp4_reset(cand);
  while (mp4_read_box(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "tkhd") && b.payload_len >= 20u) {
      uint8_t ver = data[b.payload_off];
      if (ver == 0u && b.payload_len >= 20u) {
        cand->track_id = mp4_u32be(data + b.payload_off + 12u);
      } else if (ver == 1u && b.payload_len >= 28u) {
        cand->track_id = mp4_u32be(data + b.payload_off + 20u);
      }
    } else if (mp4_eq4(b.type, "mdia")) {
      size_t mpos = b.payload_off;
      size_t mend = b.payload_off + b.payload_len;
      struct mp4_box mb;
      while (mp4_read_box(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "mdhd") && mb.payload_len >= 20u) {
          uint8_t ver = data[mb.payload_off];
          if (ver == 0u && mb.payload_len >= 20u) {
            cand->timescale = mp4_u32be(data + mb.payload_off + 12u);
            cand->duration_ts = (uint64_t)mp4_u32be(data + mb.payload_off + 16u);
          } else if (ver == 1u && mb.payload_len >= 32u) {
            cand->timescale = mp4_u32be(data + mb.payload_off + 20u);
            cand->duration_ts = mp4_u64be(data + mb.payload_off + 24u);
          }
        } else if (mp4_eq4(mb.type, "hdlr") && mb.payload_len >= 12u) {
          saw_hdlr = 1;
          if (mp4_eq4(data + mb.payload_off + 8u, "vide")) is_video = 1;
        } else if (mp4_eq4(mb.type, "minf")) {
          size_t npos = mb.payload_off;
          size_t nend = mb.payload_off + mb.payload_len;
          struct mp4_box nb;
          while (mp4_read_box(data, npos, nend, &nb)) {
            if (mp4_eq4(nb.type, "stbl")) {
              mp4_parse_stbl(data, nb.payload_off, nb.payload_len, cand);
            }
            if (nb.next_off <= npos) break;
            npos = nb.next_off;
          }
        }
        if (mb.next_off <= mpos) break;
        mpos = mb.next_off;
      }
    }
    if (b.next_off <= pos) break;
    pos = b.next_off;
  }
  if (saw_hdlr && !is_video) return 0;
  return cand->codec != MP4_CODEC_NONE;
}

static void mp4_parse_mvex(const uint8_t *data, size_t off, size_t len,
                           struct mp4_demux *m) {
  size_t pos = off;
  size_t end = off + len;
  struct mp4_box b;
  while (mp4_read_box(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "trex") && b.payload_len >= 24u) {
      uint32_t tid = mp4_u32be(data + b.payload_off + 4u);
      if (m->track_id == 0u || tid == m->track_id) {
        m->trex_default_dur = mp4_u32be(data + b.payload_off + 12u);
        m->trex_default_size = mp4_u32be(data + b.payload_off + 16u);
        m->trex_default_flags = mp4_u32be(data + b.payload_off + 20u);
      }
    }
    if (b.next_off <= pos) break;
    pos = b.next_off;
  }
}

static uint32_t mp4_stsz_size(const uint8_t *data, const struct mp4_demux *m,
                              uint32_t idx, int *ok) {
  uint32_t count;
  *ok = 0;
  if (m->stsz_len < 12u) return 0u;
  count = mp4_u32be(data + m->stsz_off + 8u);
  if (idx >= count) return 0u;
  if (!m->stsz_is_stz2) {
    uint32_t uniform = mp4_u32be(data + m->stsz_off + 4u);
    if (uniform != 0u) {
      *ok = 1;
      return uniform;
    }
    if ((m->stsz_len - 12u) / 4u <= (size_t)idx) return 0u;
    *ok = 1;
    return mp4_u32be(data + m->stsz_off + 12u + (size_t)idx * 4u);
  } else {
    uint8_t fsz = data[m->stsz_off + 7u];
    size_t table_len = m->stsz_len - 12u;
    const uint8_t *tb = data + m->stsz_off + 12u;
    if (fsz == 4u) {
      size_t byte_i = (size_t)idx / 2u;
      if (byte_i >= table_len) return 0u;
      *ok = 1;
      return (idx & 1u) ? (uint32_t)(tb[byte_i] & 0x0Fu)
                        : (uint32_t)((tb[byte_i] >> 4) & 0x0Fu);
    } else if (fsz == 8u) {
      if ((size_t)idx >= table_len) return 0u;
      *ok = 1;
      return (uint32_t)tb[idx];
    } else if (fsz == 16u) {
      if ((size_t)idx >= table_len / 2u) return 0u;
      *ok = 1;
      return (uint32_t)mp4_u16be(tb + (size_t)idx * 2u);
    }
  }
  return 0u;
}

static uint32_t mp4_stts_duration_ts(const uint8_t *data,
                                     const struct mp4_demux *m, uint32_t idx) {
  uint32_t entries, i;
  uint64_t acc = 0u;
  if (m->stts_len < 8u) return 0u;
  entries = mp4_u32be(data + m->stts_off + 4u);
  if ((size_t)entries > (m->stts_len - 8u) / 8u) {
    entries = (uint32_t)((m->stts_len - 8u) / 8u);
  }
  for (i = 0u; i < entries; ++i) {
    const uint8_t *e = data + m->stts_off + 8u + (size_t)i * 8u;
    uint32_t cnt = mp4_u32be(e);
    uint32_t delta = mp4_u32be(e + 4u);
    if ((uint64_t)idx < acc + (uint64_t)cnt) return delta;
    acc += (uint64_t)cnt;
  }
  return 0u;
}

static int mp4_is_stss_sync(const uint8_t *data, const struct mp4_demux *m,
                            uint32_t idx) {
  uint32_t entries, lo, hi;
  uint32_t target = idx + 1u;
  if (!m->has_stss) return 1;
  if (m->stss_len < 8u) return 0;
  entries = mp4_u32be(data + m->stss_off + 4u);
  if ((size_t)entries > (m->stss_len - 8u) / 4u) {
    entries = (uint32_t)((m->stss_len - 8u) / 4u);
  }
  lo = 0u;
  hi = entries;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2u;
    uint32_t val = mp4_u32be(data + m->stss_off + 8u + (size_t)mid * 4u);
    if (val == target) return 1;
    if (val < target) lo = mid + 1u;
    else hi = mid;
  }
  return 0;
}

static uint32_t mp4_ts_to_ms(uint32_t ts_delta, uint32_t timescale,
                             uint32_t fallback_ms) {
  if (ts_delta == 0u || timescale == 0u) return fallback_ms;
  {
    uint64_t ms = ((uint64_t)ts_delta * 1000u) / (uint64_t)timescale;
    if (ms == 0u) ms = 1u;
    if (ms > 60000u) ms = 60000u;
    return (uint32_t)ms;
  }
}

static int mp4_walk_fragments(const uint8_t *data, size_t size,
                              const struct mp4_demux *m, uint32_t max_frames,
                              int want_sample, uint32_t target_frag_idx,
                              uint32_t *out_frag_count,
                              struct mp4_sample_info *out_sample,
                              uint32_t *out_last_kf) {
  size_t pos = 0u;
  struct mp4_box top;
  uint32_t total = 0u;
  uint32_t last_kf = 0u;
  while (mp4_read_box(data, pos, size, &top)) {
    if (mp4_eq4(top.type, "moof")) {
      size_t mpos = top.payload_off;
      size_t mend = top.payload_off + top.payload_len;
      struct mp4_box mb;
      while (mp4_read_box(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "traf")) {
          size_t tpos = mb.payload_off;
          size_t tend = mb.payload_off + mb.payload_len;
          struct mp4_box tb;
          uint32_t tid = 0u;
          uint64_t base_off = (uint64_t)top.box_off;
          uint32_t def_dur = m->trex_default_dur;
          uint32_t def_sz = m->trex_default_size;
          uint32_t def_fl = m->trex_default_flags;
          int tid_ok = 1;
          while (mp4_read_box(data, tpos, tend, &tb)) {
            if (mp4_eq4(tb.type, "tfhd") && tb.payload_len >= 8u) {
              uint32_t fl = mp4_u32be(data + tb.payload_off) & 0x00FFFFFFu;
              size_t p = 8u;
              tid = mp4_u32be(data + tb.payload_off + 4u);
              if (m->track_id != 0u && tid != m->track_id) {
                tid_ok = 0;
              }
              if ((fl & 0x000001u) && tb.payload_len - p >= 8u) {
                base_off = mp4_u64be(data + tb.payload_off + p);
                p += 8u;
              }
              if ((fl & 0x000002u) && tb.payload_len - p >= 4u) p += 4u;
              if ((fl & 0x000008u) && tb.payload_len - p >= 4u) {
                def_dur = mp4_u32be(data + tb.payload_off + p);
                p += 4u;
              }
              if ((fl & 0x000010u) && tb.payload_len - p >= 4u) {
                def_sz = mp4_u32be(data + tb.payload_off + p);
                p += 4u;
              }
              if ((fl & 0x000020u) && tb.payload_len - p >= 4u) {
                def_fl = mp4_u32be(data + tb.payload_off + p);
              }
            } else if (tid_ok && mp4_eq4(tb.type, "trun") &&
                       tb.payload_len >= 8u) {
              uint32_t fl = mp4_u32be(data + tb.payload_off) & 0x00FFFFFFu;
              uint32_t scnt = mp4_u32be(data + tb.payload_off + 4u);
              size_t p = 8u;
              int64_t data_off = 0;
              uint32_t first_fl = def_fl;
              uint64_t cur_off;
              uint32_t si;
              if (fl & 0x000001u) {
                if (tb.payload_len - p < 4u) break;
                data_off = (int32_t)mp4_u32be(data + tb.payload_off + p);
                p += 4u;
              }
              if (fl & 0x000004u) {
                if (tb.payload_len - p < 4u) break;
                first_fl = mp4_u32be(data + tb.payload_off + p);
                p += 4u;
              }
              if (data_off < 0) {
                uint64_t neg = (uint64_t)(-(int64_t)data_off);
                if (neg > base_off) break;
                cur_off = base_off - neg;
              } else {
                if (base_off > (uint64_t)size ||
                    (uint64_t)data_off > (uint64_t)size - base_off) {
                  break;
                }
                cur_off = base_off + (uint64_t)data_off;
              }
              for (si = 0u; si < scnt && total < max_frames; ++si) {
                uint32_t sdur = def_dur;
                uint32_t ssz = def_sz;
                uint32_t sfl = (si == 0u && (fl & 0x000004u)) ? first_fl : def_fl;
                int is_kf;
                if (fl & 0x000100u) {
                  if (tb.payload_len - p < 4u) break;
                  sdur = mp4_u32be(data + tb.payload_off + p);
                  p += 4u;
                }
                if (fl & 0x000200u) {
                  if (tb.payload_len - p < 4u) break;
                  ssz = mp4_u32be(data + tb.payload_off + p);
                  p += 4u;
                }
                if (fl & 0x000400u) {
                  if (tb.payload_len - p < 4u) break;
                  sfl = mp4_u32be(data + tb.payload_off + p);
                  p += 4u;
                }
                if (fl & 0x000800u) {
                  if (tb.payload_len - p < 4u) break;
                  p += 4u;
                }
                is_kf = ((sfl & 0x00010000u) == 0u) ? 1 : 0;
                if (is_kf && total <= target_frag_idx) last_kf = total;
                if (want_sample && total == target_frag_idx) {
                  if (cur_off > (uint64_t)size ||
                      (uint64_t)ssz > (uint64_t)size - cur_off || ssz == 0u) {
                    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
                  }
                  out_sample->offset = (size_t)cur_off;
                  out_sample->size = (size_t)ssz;
                  out_sample->duration_ms =
                      mp4_ts_to_ms(sdur, m->timescale, m->default_delay_ms);
                  out_sample->is_keyframe = is_kf;
                  return CAPY_VIDEO_OK;
                }
                if (cur_off > (uint64_t)size ||
                    (uint64_t)ssz > (uint64_t)size - cur_off) {
                  break;
                }
                cur_off += (uint64_t)ssz;
                total++;
              }
            }
            if (tb.next_off <= tpos) break;
            tpos = tb.next_off;
          }
        }
        if (mb.next_off <= mpos) break;
        mpos = mb.next_off;
      }
    }
    if (top.next_off <= pos) break;
    pos = top.next_off;
  }
  if (out_frag_count) *out_frag_count = total;
  if (out_last_kf) *out_last_kf = last_kf;
  return want_sample ? CAPY_VIDEO_ERR_EOF : CAPY_VIDEO_OK;
}

int mp4_detect_memory(const uint8_t *data, size_t size,
                      enum mp4_video_codec *out_codec) {
  struct mp4_box b;
  struct mp4_demux m;
  size_t pos = 0u;
  int saw_ftyp = 0;
  int boxes = 0;
  if (!data || size < 12u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (out_codec) *out_codec = MP4_CODEC_NONE;
  while (boxes < 32 && mp4_read_box(data, pos, size, &b)) {
    if (mp4_eq4(b.type, "ftyp") || mp4_eq4(b.type, "styp")) {
      saw_ftyp = 1;
      break;
    }
    if (mp4_eq4(b.type, "moov")) {
      saw_ftyp = 1;
      break;
    }
    if (!mp4_eq4(b.type, "free") && !mp4_eq4(b.type, "skip") &&
        !mp4_eq4(b.type, "wide") && !mp4_eq4(b.type, "mdat")) {
      break;
    }
    if (b.next_off <= pos) break;
    pos = b.next_off;
    boxes++;
  }
  if (!saw_ftyp) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (mp4_parse_memory(data, size, CAPY_VIDEO_MAX_FRAMES, &m) == CAPY_VIDEO_OK) {
    if (out_codec) *out_codec = m.codec;
    return CAPY_VIDEO_OK;
  }
  if (out_codec) *out_codec = MP4_CODEC_UNSUPPORTED;
  return CAPY_VIDEO_OK;
}

int mp4_parse_memory(const uint8_t *data, size_t size, uint32_t max_frames,
                     struct mp4_demux *out) {
  size_t pos = 0u;
  struct mp4_box top;
  int found_video = 0;
  int boxes = 0;
  size_t mvex_off = 0u, mvex_len = 0u;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  mp4_reset(out);
  while (boxes < 256 && mp4_read_box(data, pos, size, &top)) {
    if (mp4_eq4(top.type, "moov")) {
      size_t mpos = top.payload_off;
      size_t mend = top.payload_off + top.payload_len;
      struct mp4_box mb;
      while (mp4_read_box(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "trak")) {
          struct mp4_demux cand;
          if (mp4_parse_trak(data, mb.payload_off, mb.payload_len, 1u, &cand)) {
            if (!found_video ||
                (out->codec == MP4_CODEC_UNSUPPORTED &&
                 cand.codec != MP4_CODEC_UNSUPPORTED)) {
              *out = cand;
              found_video = 1;
            }
          }
        } else if (mp4_eq4(mb.type, "mvex")) {
          mvex_off = mb.payload_off;
          mvex_len = mb.payload_len;
        }
        if (mb.next_off <= mpos) break;
        mpos = mb.next_off;
      }
    } else if (mp4_eq4(top.type, "moof")) {
      out->has_fragments = 1;
    }
    if (top.next_off <= pos) break;
    pos = top.next_off;
    boxes++;
  }
  if (!found_video) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (mvex_len > 0u) mp4_parse_mvex(data, mvex_off, mvex_len, out);
  out->sample_count = out->moov_sample_count;
  if (out->has_fragments && out->sample_count < max_frames) {
    uint32_t fcnt = 0u;
    (void)mp4_walk_fragments(data, size, out, max_frames - out->sample_count, 0,
                             0u, &fcnt, 0, 0);
    out->sample_count += fcnt;
  }
  if (out->sample_count > max_frames) out->sample_count = max_frames;
  if (out->sample_count == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  {
    uint32_t d0 = mp4_stts_duration_ts(data, out, 0u);
    if (d0 == 0u) d0 = out->trex_default_dur;
    if (out->timescale > 0u && d0 > 0u) {
      out->fps_num = out->timescale;
      out->fps_den = d0;
      out->default_delay_ms = mp4_ts_to_ms(d0, out->timescale, 40u);
    } else if (out->timescale > 0u && out->duration_ts > 0u) {
      uint64_t avg = out->duration_ts / (uint64_t)out->sample_count;
      if (avg > 0u) {
        out->fps_num = out->timescale;
        out->fps_den = (uint32_t)(avg > 0xFFFFFFFFu ? 0xFFFFFFFFu : avg);
        out->default_delay_ms = mp4_ts_to_ms(out->fps_den, out->timescale, 40u);
      }
    }
  }
  if (out->codec == MP4_CODEC_MJPEG) {
    struct mp4_sample_info s0;
    if (mp4_get_sample(data, size, out, 0u, &s0) == CAPY_VIDEO_OK) {
      if (s0.size < 2u || data[s0.offset] != 0xFFu ||
          data[s0.offset + 1u] != 0xD8u) {
        out->codec = MP4_CODEC_UNSUPPORTED;
      }
    }
  }
  return CAPY_VIDEO_OK;
}

int mp4_get_sample(const uint8_t *data, size_t size, const struct mp4_demux *m,
                   uint32_t index, struct mp4_sample_info *out) {
  uint32_t stsc_cnt, chunk_cnt, i;
  uint64_t rem;
  uint32_t chunk_idx = 0u;
  uint32_t chunk_first_sample = 0u;
  int found_chunk = 0;
  uint64_t off64;
  uint32_t ssz;
  int ok = 0;

  if (!data || !m || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (index >= m->sample_count) return CAPY_VIDEO_ERR_EOF;
  if (index >= m->moov_sample_count) {
    return mp4_walk_fragments(data, size, m, m->sample_count, 1,
                              index - m->moov_sample_count, 0, out, 0);
  }
  if (m->stsc_len < 8u || m->stco_len < 8u || m->stsz_len < 12u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  stsc_cnt = mp4_u32be(data + m->stsc_off + 4u);
  if (stsc_cnt == 0u || (size_t)stsc_cnt > (m->stsc_len - 8u) / 12u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  chunk_cnt = mp4_u32be(data + m->stco_off + 4u);
  if (chunk_cnt == 0u ||
      (size_t)chunk_cnt > (m->stco_len - 8u) / (m->stco_is_64 ? 8u : 4u)) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }

  rem = (uint64_t)index;
  for (i = 0u; i < stsc_cnt; ++i) {
    const uint8_t *e = data + m->stsc_off + 8u + (size_t)i * 12u;
    uint32_t fc = mp4_u32be(e);
    uint32_t spc = mp4_u32be(e + 4u);
    uint32_t next_fc =
        (i + 1u < stsc_cnt) ? mp4_u32be(e + 12u) : (chunk_cnt + 1u);
    uint64_t nchunks, span;
    if (fc == 0u || spc == 0u || next_fc < fc) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    nchunks = (uint64_t)(next_fc - fc);
    if (nchunks > 0xFFFFFFFFu / (uint64_t)spc) {
      span = 0xFFFFFFFFULL;
    } else {
      span = nchunks * (uint64_t)spc;
    }
    if (rem < span) {
      uint32_t c_rel = (uint32_t)(rem / (uint64_t)spc);
      uint32_t s_rel = (uint32_t)(rem % (uint64_t)spc);
      chunk_idx = (fc - 1u) + c_rel;
      chunk_first_sample = index - s_rel;
      found_chunk = 1;
      break;
    }
    rem -= span;
  }
  if (!found_chunk || chunk_idx >= chunk_cnt) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  if (m->stco_is_64) {
    off64 = mp4_u64be(data + m->stco_off + 8u + (size_t)chunk_idx * 8u);
  } else {
    off64 = (uint64_t)mp4_u32be(data + m->stco_off + 8u + (size_t)chunk_idx * 4u);
  }
  for (i = chunk_first_sample; i < index; ++i) {
    uint32_t prev_sz = mp4_stsz_size(data, m, i, &ok);
    if (!ok) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (off64 > (uint64_t)size || (uint64_t)prev_sz > (uint64_t)size - off64) {
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    off64 += (uint64_t)prev_sz;
  }
  ssz = mp4_stsz_size(data, m, index, &ok);
  if (!ok || ssz == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (off64 > (uint64_t)size || (uint64_t)ssz > (uint64_t)size - off64) {
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  out->offset = (size_t)off64;
  out->size = (size_t)ssz;
  out->duration_ms = mp4_ts_to_ms(mp4_stts_duration_ts(data, m, index),
                                  m->timescale, m->default_delay_ms);
  out->is_keyframe = mp4_is_stss_sync(data, m, index);
  return CAPY_VIDEO_OK;
}

uint32_t mp4_find_keyframe(const uint8_t *data, size_t size,
                           const struct mp4_demux *m, uint32_t target_index) {
  uint32_t entries, i, best = 0u;
  if (!data || !m || target_index == 0u) return 0u;
  if (target_index >= m->moov_sample_count) {
    uint32_t fkf = 0u;
    (void)mp4_walk_fragments(data, size, m, m->sample_count, 0,
                             target_index - m->moov_sample_count, 0, 0, &fkf);
    return m->moov_sample_count + fkf;
  }
  if (!m->has_stss) return target_index;
  if (m->stss_len < 8u) return 0u;
  entries = mp4_u32be(data + m->stss_off + 4u);
  if ((size_t)entries > (m->stss_len - 8u) / 4u) {
    entries = (uint32_t)((m->stss_len - 8u) / 4u);
  }
  for (i = 0u; i < entries; ++i) {
    uint32_t s = mp4_u32be(data + m->stss_off + 8u + (size_t)i * 4u);
    if (s == 0u) continue;
    if (s - 1u <= target_index) best = s - 1u;
    else break;
  }
  return best;
}

/* ---- Audio (mp4a / AAC-LC) demux ---------------------------------------- */

static const uint32_t k_aac_sr_table[13] = {
    96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u,
    22050u, 16000u, 12000u, 11025u, 8000u, 7350u};

static void mp4_parse_esds_asc(const uint8_t *data, size_t off, size_t len,
                               struct mp4_audio_demux *a) {
  size_t pos = 4u; /* FullBox version + flags */
  while (pos + 2u < len) {
    uint8_t tag = data[off + pos++];
    uint32_t dlen = 0u;
    int k;
    for (k = 0; k < 4 && pos < len; ++k) {
      uint8_t b = data[off + pos++];
      dlen = (dlen << 7) | (uint32_t)(b & 0x7Fu);
      if ((b & 0x80u) == 0u) break;
    }
    if (tag == 0x03u) {
      uint8_t flags;
      if (len - pos < 3u) return;
      flags = data[off + pos + 2u];
      pos += 3u;
      if (flags & 0x80u) pos += 2u;
      if (flags & 0x40u) {
        if (pos >= len) return;
        pos += 1u + (size_t)data[off + pos];
      }
      if (flags & 0x20u) pos += 2u;
      continue;
    }
    if (tag == 0x04u) {
      if (len - pos < 13u) return;
      pos += 13u; /* DecoderConfigDescriptor fixed header */
      continue;
    }
    if (tag == 0x05u) {
      if (len - pos >= 2u) {
        uint16_t asc = mp4_u16be(data + off + pos);
        uint8_t aot = (uint8_t)((asc >> 11) & 0x1Fu);
        uint8_t sfi = (uint8_t)((asc >> 7) & 0x0Fu);
        uint8_t cc = (uint8_t)((asc >> 3) & 0x0Fu);
        a->object_type = aot;
        a->sfreq_idx = sfi;
        a->chan_cfg = cc;
        if (sfi < 13u) a->sample_rate = k_aac_sr_table[sfi];
        if (cc >= 1u && cc <= 6u) a->channels = (uint16_t)cc;
      }
      return;
    }
    if ((size_t)dlen > len - pos) break;
    pos += (size_t)dlen;
  }
}

static void mp4_audio_to_demux(const struct mp4_audio_demux *a,
                               struct mp4_demux *m) {
  mp4_reset(m);
  m->codec = MP4_CODEC_H264;
  m->track_id = a->track_id;
  m->timescale = a->timescale;
  m->duration_ts = a->duration_ts;
  m->sample_count = a->sample_count;
  m->moov_sample_count = a->moov_sample_count;
  m->default_delay_ms = 23u;
  m->stts_off = a->stts_off;
  m->stts_len = a->stts_len;
  m->stsc_off = a->stsc_off;
  m->stsc_len = a->stsc_len;
  m->stsz_off = a->stsz_off;
  m->stsz_len = a->stsz_len;
  m->stsz_is_stz2 = a->stsz_is_stz2;
  m->stco_off = a->stco_off;
  m->stco_len = a->stco_len;
  m->stco_is_64 = a->stco_is_64;
  m->trex_default_dur = a->trex_default_dur;
  m->trex_default_size = a->trex_default_size;
  m->trex_default_flags = a->trex_default_flags;
  m->has_fragments = a->has_fragments;
}

static int mp4_parse_audio_trak(const uint8_t *data, size_t off, size_t len,
                                struct mp4_audio_demux *out) {
  size_t pos = off, end = off + len;
  struct mp4_box b;
  int is_audio = 0, got_mp4a = 0;
  struct mp4_demux tmp;
  mp4_reset(&tmp);
  out->track_id = 0u;
  out->timescale = 0u;
  out->duration_ts = 0u;
  out->sample_rate = 0u;
  out->channels = 0u;
  out->object_type = 0u;
  out->sfreq_idx = 0u;
  out->chan_cfg = 0u;
  out->sample_count = 0u;
  out->moov_sample_count = 0u;
  out->stts_off = out->stts_len = 0u;
  out->stsc_off = out->stsc_len = 0u;
  out->stsz_off = out->stsz_len = 0u;
  out->stsz_is_stz2 = 0;
  out->stco_off = out->stco_len = 0u;
  out->stco_is_64 = 0;
  out->trex_default_dur = out->trex_default_size = out->trex_default_flags = 0u;
  out->has_fragments = 0;

  while (mp4_read_box(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "tkhd") && b.payload_len >= 20u) {
      uint8_t ver = data[b.payload_off];
      if (ver == 0u) out->track_id = mp4_u32be(data + b.payload_off + 12u);
      else if (ver == 1u && b.payload_len >= 28u)
        out->track_id = mp4_u32be(data + b.payload_off + 20u);
    } else if (mp4_eq4(b.type, "mdia")) {
      size_t mpos = b.payload_off, mend = b.payload_off + b.payload_len;
      struct mp4_box mb;
      while (mp4_read_box(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "mdhd") && mb.payload_len >= 20u) {
          uint8_t ver = data[mb.payload_off];
          if (ver == 0u) {
            out->timescale = mp4_u32be(data + mb.payload_off + 12u);
            out->duration_ts = (uint64_t)mp4_u32be(data + mb.payload_off + 16u);
          } else if (ver == 1u && mb.payload_len >= 32u) {
            out->timescale = mp4_u32be(data + mb.payload_off + 20u);
            out->duration_ts = mp4_u64be(data + mb.payload_off + 24u);
          }
        } else if (mp4_eq4(mb.type, "hdlr") && mb.payload_len >= 12u) {
          if (mp4_eq4(data + mb.payload_off + 8u, "soun")) is_audio = 1;
        } else if (mp4_eq4(mb.type, "minf")) {
          size_t npos = mb.payload_off, nend = mb.payload_off + mb.payload_len;
          struct mp4_box nb;
          while (mp4_read_box(data, npos, nend, &nb)) {
            if (mp4_eq4(nb.type, "stbl")) {
              size_t spos = nb.payload_off, send = nb.payload_off + nb.payload_len;
              struct mp4_box sb;
              while (mp4_read_box(data, spos, send, &sb)) {
                if (mp4_eq4(sb.type, "stsd") && sb.payload_len >= 16u) {
                  struct mp4_box entry;
                  if (mp4_read_box(data, sb.payload_off + 8u,
                                   sb.payload_off + sb.payload_len, &entry) &&
                      mp4_eq4(entry.type, "mp4a") && entry.payload_len >= 28u) {
                    size_t cpos = entry.payload_off + 28u;
                    size_t cend = entry.payload_off + entry.payload_len;
                    struct mp4_box cb;
                    got_mp4a = 1;
                    out->channels = mp4_u16be(data + entry.payload_off + 16u);
                    out->sample_rate =
                        mp4_u32be(data + entry.payload_off + 24u) >> 16;
                    while (mp4_read_box(data, cpos, cend, &cb)) {
                      if (mp4_eq4(cb.type, "esds")) {
                        mp4_parse_esds_asc(data, cb.payload_off, cb.payload_len,
                                           out);
                      } else if (mp4_eq4(cb.type, "wave")) {
                        size_t wpos = cb.payload_off, wend = cb.payload_off + cb.payload_len;
                        struct mp4_box wb;
                        while (mp4_read_box(data, wpos, wend, &wb)) {
                          if (mp4_eq4(wb.type, "esds")) {
                            mp4_parse_esds_asc(data, wb.payload_off,
                                               wb.payload_len, out);
                          }
                          if (wb.next_off <= wpos) break;
                          wpos = wb.next_off;
                        }
                      }
                      if (cb.next_off <= cpos) break;
                      cpos = cb.next_off;
                    }
                  }
                } else if (mp4_eq4(sb.type, "stts") && sb.payload_len >= 8u) {
                  out->stts_off = sb.payload_off; out->stts_len = sb.payload_len;
                } else if (mp4_eq4(sb.type, "stsc") && sb.payload_len >= 8u) {
                  out->stsc_off = sb.payload_off; out->stsc_len = sb.payload_len;
                } else if (mp4_eq4(sb.type, "stsz") && sb.payload_len >= 12u) {
                  out->stsz_off = sb.payload_off; out->stsz_len = sb.payload_len;
                  out->stsz_is_stz2 = 0;
                  out->moov_sample_count = mp4_u32be(data + sb.payload_off + 8u);
                } else if (mp4_eq4(sb.type, "stz2") && sb.payload_len >= 12u) {
                  out->stsz_off = sb.payload_off; out->stsz_len = sb.payload_len;
                  out->stsz_is_stz2 = 1;
                  out->moov_sample_count = mp4_u32be(data + sb.payload_off + 8u);
                } else if (mp4_eq4(sb.type, "stco") && sb.payload_len >= 8u) {
                  out->stco_off = sb.payload_off; out->stco_len = sb.payload_len;
                  out->stco_is_64 = 0;
                } else if (mp4_eq4(sb.type, "co64") && sb.payload_len >= 8u) {
                  out->stco_off = sb.payload_off; out->stco_len = sb.payload_len;
                  out->stco_is_64 = 1;
                }
                if (sb.next_off <= spos) break;
                spos = sb.next_off;
              }
            }
            if (nb.next_off <= npos) break;
            npos = nb.next_off;
          }
        }
        if (mb.next_off <= mpos) break;
        mpos = mb.next_off;
      }
    }
    if (b.next_off <= pos) break;
    pos = b.next_off;
  }
  (void)tmp;
  return is_audio && got_mp4a;
}

int mp4_parse_audio_memory(const uint8_t *data, size_t size,
                           uint32_t max_samples, struct mp4_audio_demux *out) {
  size_t pos = 0u, mvex_off = 0u, mvex_len = 0u;
  struct mp4_box top;
  int found = 0, boxes = 0;
  struct mp4_demux tmp;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  out->sample_count = 0u;
  out->has_fragments = 0;
  while (boxes < 256 && mp4_read_box(data, pos, size, &top)) {
    if (mp4_eq4(top.type, "moov")) {
      size_t mpos = top.payload_off, mend = top.payload_off + top.payload_len;
      struct mp4_box mb;
      while (mp4_read_box(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "trak") && !found) {
          if (mp4_parse_audio_trak(data, mb.payload_off, mb.payload_len, out))
            found = 1;
        } else if (mp4_eq4(mb.type, "mvex")) {
          mvex_off = mb.payload_off;
          mvex_len = mb.payload_len;
        }
        if (mb.next_off <= mpos) break;
        mpos = mb.next_off;
      }
    } else if (mp4_eq4(top.type, "moof")) {
      out->has_fragments = 1;
    }
    if (top.next_off <= pos) break;
    pos = top.next_off;
    boxes++;
  }
  if (!found) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (mvex_len > 0u) {
    mp4_audio_to_demux(out, &tmp);
    mp4_parse_mvex(data, mvex_off, mvex_len, &tmp);
    out->trex_default_dur = tmp.trex_default_dur;
    out->trex_default_size = tmp.trex_default_size;
    out->trex_default_flags = tmp.trex_default_flags;
  }
  out->sample_count = out->moov_sample_count;
  if (out->has_fragments && out->sample_count < max_samples) {
    uint32_t fcnt = 0u;
    mp4_audio_to_demux(out, &tmp);
    (void)mp4_walk_fragments(data, size, &tmp, max_samples - out->sample_count,
                             0, 0u, &fcnt, 0, 0);
    out->sample_count += fcnt;
  }
  if (out->sample_count > max_samples) out->sample_count = max_samples;
  if (out->sample_count == 0u || out->sample_rate == 0u || out->channels == 0u)
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  return CAPY_VIDEO_OK;
}

int mp4_get_audio_sample(const uint8_t *data, size_t size,
                         const struct mp4_audio_demux *a, uint32_t index,
                         struct mp4_sample_info *out) {
  struct mp4_demux tmp;
  if (!data || !a || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  mp4_audio_to_demux(a, &tmp);
  return mp4_get_sample(data, size, &tmp, index, out);
}

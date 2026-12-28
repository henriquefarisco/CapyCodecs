#include "internal/mp4_internal.h"

int mp4_read_box_status_internal(const uint8_t *data, size_t pos, size_t end,
                                 struct mp4_box *out,
                                 uint64_t *out_declared_size) {
  uint64_t bsz;
  size_t hdr = 8u;
  if (out_declared_size) *out_declared_size = 0u;
  if (pos > end || end - pos < 8u) return 0;
  bsz = (uint64_t)mp4_u32be(data + pos);
  out->type[0] = data[pos + 4u];
  out->type[1] = data[pos + 5u];
  out->type[2] = data[pos + 6u];
  out->type[3] = data[pos + 7u];
  if (bsz == 0u) {
    bsz = (uint64_t)(end - pos);
    if (out_declared_size) *out_declared_size = 0u;
  } else if (bsz == 1u) {
    if (end - pos < 16u) return 0;
    bsz = mp4_u64be(data + pos + 8u);
    hdr = 16u;
    if (bsz < 16u) return -1;
    if (out_declared_size) *out_declared_size = bsz;
  } else if (bsz < 8u) {
    return -1;
  } else if (out_declared_size) {
    *out_declared_size = bsz;
  }
  if (bsz > (uint64_t)(end - pos)) return 0;
  out->box_off = pos;
  out->payload_off = pos + hdr;
  out->payload_len = (size_t)bsz - hdr;
  out->next_off = pos + (size_t)bsz;
  return 1;
}

int mp4_read_box_internal(const uint8_t *data, size_t pos, size_t end,
                          struct mp4_box *out) {
  return mp4_read_box_status_internal(data, pos, end, out, 0) == 1;
}

int mp4_ms_to_ts_internal(uint64_t ms, uint32_t scale, uint64_t *out) {
  uint64_t sec, rem, frac;
  if (!out || scale == 0u) return 0;
  sec = ms / 1000u;
  rem = ms % 1000u;
  if (sec > UINT64_MAX / (uint64_t)scale) return 0;
  frac = (rem * (uint64_t)scale) / 1000u;
  if (sec * (uint64_t)scale > UINT64_MAX - frac) return 0;
  *out = sec * (uint64_t)scale + frac;
  return 1;
}

void mp4_reset_internal(struct mp4_demux *m) {
  size_t i;
  m->codec = MP4_CODEC_NONE;
  m->track_id = 0u;
  m->width = 0u;
  m->height = 0u;
  m->timescale = 0u;
  m->duration_ts = 0u;
  m->mvhd_timescale = 1000u;
  m->sample_count = 0u;
  m->moov_sample_count = 0u;
  m->fps_num = 25u;
  m->fps_den = 1u;
  m->default_delay_ms = 40u;
  m->nal_length_size = 4u;
  m->sps_count = 0u;
  m->pps_count = 0u;
  m->vp9_profile = 0u;
  m->vp9_level = 0u;
  m->vp9_bit_depth = 0u;
  m->vp9_chroma = 0u;
  m->vp9_full_range = 0u;
  m->av1_profile = 0u;
  m->av1_level = 0u;
  m->av1_bit_depth = 0u;
  m->av1_monochrome = 0u;
  m->av1_subsampling_x = 0u;
  m->av1_subsampling_y = 0u;
  m->av1_config_obus_off = 0u;
  m->av1_config_obus_len = 0u;
  for (i = 0u; i < MP4_MAX_PARAM_SETS; ++i) {
    m->sps[i].offset = 0u;
    m->sps[i].size = 0u;
    m->pps[i].offset = 0u;
    m->pps[i].size = 0u;
  }
  m->stts_off = m->stts_len = 0u;
  m->ctts_off = m->ctts_len = 0u;
  m->stsc_off = m->stsc_len = 0u;
  m->stsz_off = m->stsz_len = 0u;
  m->stsz_is_stz2 = 0;
  m->stco_off = m->stco_len = 0u;
  m->stco_is_64 = 0;
  m->stss_off = m->stss_len = 0u;
  m->has_stss = 0;
  m->elst_media_time = 0;
  m->elst_empty_ms = 0u;
  m->trex_default_dur = 0u;
  m->trex_default_size = 0u;
  m->trex_default_flags = 0u;
  m->has_fragments = 0;
}

void mp4_parse_elst_internal(const uint8_t *data, size_t off, size_t len,
                             uint32_t mvhd_ts, int64_t *media_time,
                             uint64_t *empty_ms) {
  uint8_t ver;
  uint32_t cnt, i;
  size_t pos;
  *media_time = 0;
  *empty_ms = 0u;
  if (len < 8u) return;
  ver = data[off];
  cnt = mp4_u32be(data + off + 4u);
  pos = off + 8u;
  for (i = 0u; i < cnt; ++i) {
    uint64_t seg_dur;
    int64_t mt;
    if (ver == 1u) {
      if (off + len - pos < 20u) break;
      seg_dur = mp4_u64be(data + pos);
      mt = (int64_t)mp4_u64be(data + pos + 8u);
      pos += 20u;
    } else {
      if (off + len - pos < 12u) break;
      seg_dur = (uint64_t)mp4_u32be(data + pos);
      mt = (int64_t)(int32_t)mp4_u32be(data + pos + 4u);
      pos += 12u;
    }
    if (mt < 0) {
      uint32_t ts = mvhd_ts ? mvhd_ts : 1000u;
      *empty_ms += (seg_dur * 1000u) / (uint64_t)ts;
    } else {
      *media_time = mt;
      break;
    }
  }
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

#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
static int mp4_parse_vpcc(const uint8_t *data, size_t off, size_t len,
                          struct mp4_demux *m) {
  uint8_t ver, profile, level, bit_depth, chroma, full_range;
  uint16_t init_sz;
  if (len < 12u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  ver = data[off];
  if (ver == 1u) {
    profile = data[off + 4u];
    level = data[off + 5u];
    bit_depth = (uint8_t)(data[off + 6u] >> 4);
    chroma = (uint8_t)((data[off + 6u] >> 1) & 0x07u);
    full_range = (uint8_t)(data[off + 6u] & 0x01u);
    init_sz = mp4_u16be(data + off + 10u);
  } else if (ver == 0u) {
    profile = data[off + 4u];
    level = data[off + 5u];
    bit_depth = data[off + 6u];
    chroma = data[off + 8u];
    full_range = 0u;
    init_sz = mp4_u16be(data + off + 10u);
  } else {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  m->vp9_profile = profile;
  m->vp9_level = level;
  m->vp9_bit_depth = bit_depth;
  m->vp9_chroma = chroma;
  m->vp9_full_range = full_range;
  if (init_sz != 0u ||
      !((profile == 0u && bit_depth == 8u && chroma <= 1u) ||
        (profile == 1u && bit_depth == 8u && chroma <= 3u) ||
        (profile == 2u && (bit_depth == 10u || bit_depth == 12u) && chroma <= 1u) ||
        (profile == 3u && (bit_depth == 10u || bit_depth == 12u) && chroma <= 3u))) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  return CAPY_VIDEO_OK;
}
#endif

static int mp4_parse_av1c(const uint8_t *data, size_t off, size_t len,
                          struct mp4_demux *m) {
  uint8_t b0, b1, b2, high_bd, twelve;
  if (len < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  b0 = data[off];
  if ((b0 & 0x80u) == 0u || (b0 & 0x7Fu) != 1u) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  b1 = data[off + 1u];
  b2 = data[off + 2u];
  high_bd = (uint8_t)((b2 >> 6) & 1u);
  twelve = (uint8_t)((b2 >> 5) & 1u);
  if (twelve && !high_bd) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  m->av1_profile = (uint8_t)((b1 >> 5) & 0x07u);
  m->av1_level = (uint8_t)(b1 & 0x1Fu);
  m->av1_bit_depth = high_bd ? (twelve ? 12u : 10u) : 8u;
  m->av1_monochrome = (uint8_t)((b2 >> 4) & 1u);
  m->av1_subsampling_x = (uint8_t)((b2 >> 3) & 1u);
  m->av1_subsampling_y = (uint8_t)((b2 >> 2) & 1u);
  m->av1_config_obus_off = (len > 4u) ? (off + 4u) : 0u;
  m->av1_config_obus_len = (len > 4u) ? (len - 4u) : 0u;
  return CAPY_VIDEO_OK;
}

static int mp4_esds_is_jpeg(const uint8_t *data, size_t off, size_t len) {
  size_t pos = 4u;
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
  if (!mp4_read_box_internal(data, off + 8u, off + len, &entry)) return;
  if (entry.payload_len < 78u) return;
  m->width = mp4_u16be(data + entry.payload_off + 24u);
  m->height = mp4_u16be(data + entry.payload_off + 26u);
  if (mp4_eq4(entry.type, "avc1") || mp4_eq4(entry.type, "avc3")) {
    size_t cpos = entry.payload_off + 78u;
    size_t cend = entry.payload_off + entry.payload_len;
    struct mp4_box child;
    m->codec = MP4_CODEC_H264;
    while (mp4_read_box_internal(data, cpos, cend, &child)) {
      if (mp4_eq4(child.type, "avcC")) {
        (void)mp4_parse_avcc(data, child.payload_off, child.payload_len, m);
        break;
      }
      if (child.next_off <= cpos) break;
      cpos = child.next_off;
    }
  } else if (mp4_eq4(entry.type, "vp09")) {
    m->codec = MP4_CODEC_UNSUPPORTED;
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
    {
      size_t cpos = entry.payload_off + 78u;
      size_t cend = entry.payload_off + entry.payload_len;
      struct mp4_box child;
      while (mp4_read_box_internal(data, cpos, cend, &child)) {
        if (mp4_eq4(child.type, "vpcC")) {
          if (mp4_parse_vpcc(data, child.payload_off, child.payload_len, m) ==
              CAPY_VIDEO_OK) {
            m->codec = MP4_CODEC_VP9;
          }
          break;
        }
        if (child.next_off <= cpos) break;
        cpos = child.next_off;
      }
    }
#endif
  } else if (mp4_eq4(entry.type, "av01")) {
    size_t cpos = entry.payload_off + 78u;
    size_t cend = entry.payload_off + entry.payload_len;
    struct mp4_box child;
    m->codec = MP4_CODEC_UNSUPPORTED;
    while (mp4_read_box_internal(data, cpos, cend, &child)) {
      if (mp4_eq4(child.type, "av1C")) {
        if (mp4_parse_av1c(data, child.payload_off, child.payload_len, m) ==
            CAPY_VIDEO_OK) {
          m->codec = MP4_CODEC_AV1;
        }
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
    while (mp4_read_box_internal(data, cpos, cend, &child)) {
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
  size_t pos = off, end = off + len;
  struct mp4_box b;
  while (mp4_read_box_internal(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "stsd")) {
      mp4_parse_stsd(data, b.payload_off, b.payload_len, m);
    } else if (mp4_eq4(b.type, "stts") && b.payload_len >= 8u) {
      m->stts_off = b.payload_off; m->stts_len = b.payload_len;
    } else if (mp4_eq4(b.type, "ctts") && b.payload_len >= 8u) {
      m->ctts_off = b.payload_off; m->ctts_len = b.payload_len;
    } else if (mp4_eq4(b.type, "stsc") && b.payload_len >= 8u) {
      m->stsc_off = b.payload_off; m->stsc_len = b.payload_len;
    } else if (mp4_eq4(b.type, "stsz") && b.payload_len >= 12u) {
      m->stsz_off = b.payload_off; m->stsz_len = b.payload_len;
      m->stsz_is_stz2 = 0;
      m->moov_sample_count = mp4_u32be(data + b.payload_off + 8u);
    } else if (mp4_eq4(b.type, "stz2") && b.payload_len >= 12u) {
      m->stsz_off = b.payload_off; m->stsz_len = b.payload_len;
      m->stsz_is_stz2 = 1;
      m->moov_sample_count = mp4_u32be(data + b.payload_off + 8u);
    } else if (mp4_eq4(b.type, "stco") && b.payload_len >= 8u) {
      m->stco_off = b.payload_off; m->stco_len = b.payload_len; m->stco_is_64 = 0;
    } else if (mp4_eq4(b.type, "co64") && b.payload_len >= 8u) {
      m->stco_off = b.payload_off; m->stco_len = b.payload_len; m->stco_is_64 = 1;
    } else if (mp4_eq4(b.type, "stss") && b.payload_len >= 8u) {
      m->stss_off = b.payload_off; m->stss_len = b.payload_len; m->has_stss = 1;
    }
    if (b.next_off <= pos) break;
    pos = b.next_off;
  }
}

int mp4_parse_trak_internal(const uint8_t *data, size_t off, size_t len,
                            unsigned int depth, struct mp4_demux *cand) {
  size_t pos = off, end = off + len;
  struct mp4_box b;
  int is_video = 0, saw_hdlr = 0;
  size_t elst_off = 0u, elst_len = 0u;
  uint32_t mvhd_ts = cand->mvhd_timescale;
  if (depth >= MP4_MAX_DEPTH) return 0;
  mp4_reset_internal(cand);
  cand->mvhd_timescale = mvhd_ts;
  while (mp4_read_box_internal(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "tkhd") && b.payload_len >= 20u) {
      uint8_t ver = data[b.payload_off];
      if (ver == 0u) cand->track_id = mp4_u32be(data + b.payload_off + 12u);
      else if (ver == 1u && b.payload_len >= 28u)
        cand->track_id = mp4_u32be(data + b.payload_off + 20u);
    } else if (mp4_eq4(b.type, "edts")) {
      size_t epos = b.payload_off, eend = b.payload_off + b.payload_len;
      struct mp4_box eb;
      while (mp4_read_box_internal(data, epos, eend, &eb)) {
        if (mp4_eq4(eb.type, "elst")) {
          elst_off = eb.payload_off;
          elst_len = eb.payload_len;
        }
        if (eb.next_off <= epos) break;
        epos = eb.next_off;
      }
    } else if (mp4_eq4(b.type, "mdia")) {
      size_t mpos = b.payload_off, mend = b.payload_off + b.payload_len;
      struct mp4_box mb;
      while (mp4_read_box_internal(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "mdhd") && mb.payload_len >= 20u) {
          uint8_t ver = data[mb.payload_off];
          if (ver == 0u) {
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
          size_t npos = mb.payload_off, nend = mb.payload_off + mb.payload_len;
          struct mp4_box nb;
          while (mp4_read_box_internal(data, npos, nend, &nb)) {
            if (mp4_eq4(nb.type, "stbl"))
              mp4_parse_stbl(data, nb.payload_off, nb.payload_len, cand);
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
  if (elst_len > 0u) {
    mp4_parse_elst_internal(data, elst_off, elst_len, cand->mvhd_timescale,
                            &cand->elst_media_time, &cand->elst_empty_ms);
  }
  if (saw_hdlr && !is_video) return 0;
  return cand->codec != MP4_CODEC_NONE;
}

void mp4_parse_mvex_internal(const uint8_t *data, size_t off, size_t len,
                             struct mp4_demux *m) {
  size_t pos = off, end = off + len;
  struct mp4_box b;
  while (mp4_read_box_internal(data, pos, end, &b)) {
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
    if (uniform != 0u) { *ok = 1; return uniform; }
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

static uint32_t mp4_stts_info(const uint8_t *data, const struct mp4_demux *m,
                              uint32_t idx, uint64_t *out_dts_ts) {
  uint32_t entries, i;
  uint64_t acc = 0u, dts_ts = 0u;
  if (out_dts_ts) *out_dts_ts = 0u;
  if (m->stts_len < 8u) return 0u;
  entries = mp4_u32be(data + m->stts_off + 4u);
  if ((size_t)entries > (m->stts_len - 8u) / 8u) {
    entries = (uint32_t)((m->stts_len - 8u) / 8u);
  }
  for (i = 0u; i < entries; ++i) {
    const uint8_t *e = data + m->stts_off + 8u + (size_t)i * 8u;
    uint32_t cnt = mp4_u32be(e);
    uint32_t delta = mp4_u32be(e + 4u);
    if ((uint64_t)idx < acc + (uint64_t)cnt) {
      if (out_dts_ts) *out_dts_ts = dts_ts + (uint64_t)(idx - acc) * delta;
      return delta;
    }
    acc += (uint64_t)cnt;
    dts_ts += (uint64_t)cnt * (uint64_t)delta;
  }
  if (out_dts_ts) *out_dts_ts = dts_ts;
  return 0u;
}

static int64_t mp4_ctts_offset(const uint8_t *data, const struct mp4_demux *m,
                               uint32_t idx) {
  uint32_t entries, i;
  uint8_t ver;
  uint64_t acc = 0u;
  if (m->ctts_len < 8u) return 0;
  ver = data[m->ctts_off];
  entries = mp4_u32be(data + m->ctts_off + 4u);
  if ((size_t)entries > (m->ctts_len - 8u) / 8u) {
    entries = (uint32_t)((m->ctts_len - 8u) / 8u);
  }
  for (i = 0u; i < entries; ++i) {
    const uint8_t *e = data + m->ctts_off + 8u + (size_t)i * 8u;
    uint32_t cnt = mp4_u32be(e);
    if ((uint64_t)idx < acc + (uint64_t)cnt) {
      return (ver == 1u) ? (int32_t)mp4_u32be(e + 4u)
                         : (int64_t)mp4_u32be(e + 4u);
    }
    acc += (uint64_t)cnt;
  }
  return 0;
}

/* Scale with a quotient and remainder so a 64-bit decode time is never
 * multiplied directly by 1000. Edit lists may shift the presentation origin. */
static int mp4_clock_ms(uint64_t ticks, uint32_t scale, uint64_t empty, uint64_t *out) {
  uint64_t seconds = ticks / scale;
  uint64_t fraction = (ticks % scale) * 1000u / scale;
  if (seconds > (UINT64_MAX - fraction) / 1000u) return 0;
  uint64_t ms = seconds * 1000u + fraction;
  if (ms > UINT64_MAX - empty) return 0;
  *out = ms + empty;
  return 1;
}

int mp4_timestamps_internal(const struct mp4_demux *m, uint64_t dts, int64_t cto,
                            uint64_t *dts_ms, int64_t *pts_ms) {
  uint32_t scale = m->timescale ? m->timescale : 1000u;
  uint64_t pts = dts, scaled;
  uint64_t start = m->elst_media_time > 0 ? (uint64_t)m->elst_media_time : 0u;
  if (cto < 0) {
    uint64_t delta = (uint64_t)(-cto); /* cto is at most 32 bits. */
    pts = pts > delta ? pts - delta : 0u;
  } else {
    if (pts > UINT64_MAX - (uint64_t)cto) return 0;
    pts += (uint64_t)cto;
  }
  pts = pts > start ? pts - start : 0u;
  if (!mp4_clock_ms(dts, scale, m->elst_empty_ms, dts_ms) ||
      !mp4_clock_ms(pts, scale, m->elst_empty_ms, &scaled) || scaled > INT64_MAX)
    return 0;
  *pts_ms = (int64_t)scaled;
  return 1;
}

static int mp4_is_stss_sync(const uint8_t *data, const struct mp4_demux *m,
                            uint32_t idx) {
  uint32_t entries, lo = 0u, hi;
  uint32_t target = idx + 1u;
  if (!m->has_stss) return 1;
  if (m->stss_len < 8u) return 0;
  entries = mp4_u32be(data + m->stss_off + 4u);
  if ((size_t)entries > (m->stss_len - 8u) / 4u) {
    entries = (uint32_t)((m->stss_len - 8u) / 4u);
  }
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

uint32_t mp4_ts_to_ms_internal(uint32_t ts_delta, uint32_t timescale,
                               uint32_t fallback_ms) {
  if (ts_delta == 0u || timescale == 0u) return fallback_ms;
  {
    uint64_t ms = ((uint64_t)ts_delta * 1000u) / (uint64_t)timescale;
    if (ms == 0u) ms = 1u;
    if (ms > 60000u) ms = 60000u;
    return (uint32_t)ms;
  }
}

int mp4_detect_memory(const uint8_t *data, size_t size,
                      enum mp4_video_codec *out_codec) {
  struct mp4_box b;
  struct mp4_demux m;
  size_t pos = 0u;
  int saw_ftyp = 0, boxes = 0;
  if (!data || size < 12u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (out_codec) *out_codec = MP4_CODEC_NONE;
  while (boxes < 64 && mp4_read_box_internal(data, pos, size, &b)) {
    if (mp4_eq4(b.type, "ftyp") || mp4_eq4(b.type, "styp") ||
        mp4_eq4(b.type, "moov")) {
      saw_ftyp = 1;
      break;
    }
    if (!mp4_eq4(b.type, "free") && !mp4_eq4(b.type, "skip") &&
        !mp4_eq4(b.type, "wide") && !mp4_eq4(b.type, "mdat") &&
        !mp4_eq4(b.type, "uuid") && !mp4_eq4(b.type, "pdin")) {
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
  size_t pos = 0u, mvex_off = 0u, mvex_len = 0u;
  struct mp4_box top;
  int found_video = 0;
  uint32_t boxes = 0u;
  uint32_t mvhd_ts = 1000u;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  mp4_reset_internal(out);
  while (boxes < MP4_MAX_TOP_BOXES && mp4_read_box_internal(data, pos, size, &top)) {
    if (mp4_eq4(top.type, "moov")) {
      size_t mpos = top.payload_off, mend = top.payload_off + top.payload_len;
      struct mp4_box mb;
      while (mp4_read_box_internal(data, mpos, mend, &mb)) {
        if (mp4_eq4(mb.type, "mvhd") && mb.payload_len >= 20u) {
          uint8_t ver = data[mb.payload_off];
          if (ver == 0u) mvhd_ts = mp4_u32be(data + mb.payload_off + 12u);
          else if (ver == 1u && mb.payload_len >= 28u)
            mvhd_ts = mp4_u32be(data + mb.payload_off + 20u);
        } else if (mp4_eq4(mb.type, "trak")) {
          struct mp4_demux cand;
          cand.mvhd_timescale = mvhd_ts;
          if (mp4_parse_trak_internal(data, mb.payload_off, mb.payload_len, 1u, &cand)) {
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
  if (mvex_len > 0u) mp4_parse_mvex_internal(data, mvex_off, mvex_len, out);
  out->sample_count = out->moov_sample_count;
  if (out->has_fragments && out->sample_count < max_frames) {
    uint32_t fcnt = 0u;
    int rc = mp4_walk_fragments_internal(data, size, out, max_frames - out->sample_count,
                                      0, 0u, &fcnt, 0, 0);
    if (rc != CAPY_VIDEO_OK) return rc;
    out->sample_count += fcnt;
  }
  if (out->sample_count > max_frames) out->sample_count = max_frames;
  if (out->sample_count == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  {
    uint32_t d0 = mp4_stts_info(data, out, 0u, 0);
    if (d0 == 0u) d0 = out->trex_default_dur;
    if (out->timescale > 0u && d0 > 0u) {
      out->fps_num = out->timescale;
      out->fps_den = d0;
      out->default_delay_ms = mp4_ts_to_ms_internal(d0, out->timescale, 40u);
    } else if (out->timescale > 0u && out->duration_ts > 0u) {
      uint64_t avg = out->duration_ts / (uint64_t)out->sample_count;
      if (avg > 0u) {
        out->fps_num = out->timescale;
        out->fps_den = (uint32_t)(avg > 0xFFFFFFFFu ? 0xFFFFFFFFu : avg);
        out->default_delay_ms = mp4_ts_to_ms_internal(out->fps_den, out->timescale, 40u);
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
  if (!data || !m || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (index >= m->sample_count) return CAPY_VIDEO_ERR_EOF;
  if (index >= m->moov_sample_count) {
    return mp4_walk_fragments_internal(data, size, m, m->sample_count, 1,
                                       index - m->moov_sample_count, 0, out, 0);
  }
  int rc = mp4_progressive_sample_internal(data, size, m, index, out);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (out->offset > size || out->size > size - out->offset)
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  return CAPY_VIDEO_OK;
}

static int mp4_table_present(size_t size, size_t off, size_t len) {
  return len == 0u || (off <= size && len <= size - off);
}

int mp4_progressive_sample_internal(const uint8_t *data, size_t size,
                                     const struct mp4_demux *m, uint32_t index,
                                     struct mp4_sample_info *out) {
  uint32_t stsc_cnt, chunk_cnt, i, chunk_idx = 0u, chunk_first_sample = 0u, ssz;
  uint64_t rem, off64, dts_ts = 0u;
  int found_chunk = 0, ok = 0;

  if (!mp4_table_present(size, m->stsc_off, m->stsc_len) ||
      !mp4_table_present(size, m->stco_off, m->stco_len) ||
      !mp4_table_present(size, m->stsz_off, m->stsz_len) ||
      !mp4_table_present(size, m->stts_off, m->stts_len) ||
      !mp4_table_present(size, m->ctts_off, m->ctts_len) ||
      !mp4_table_present(size, m->stss_off, m->stss_len))
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  if (m->stsc_len < 8u || m->stco_len < 8u || m->stsz_len < 12u)
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  stsc_cnt = mp4_u32be(data + m->stsc_off + 4u);
  if (stsc_cnt == 0u || (size_t)stsc_cnt > (m->stsc_len - 8u) / 12u)
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  chunk_cnt = mp4_u32be(data + m->stco_off + 4u);
  if (chunk_cnt == 0u ||
      (size_t)chunk_cnt > (m->stco_len - 8u) / (m->stco_is_64 ? 8u : 4u)) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }

  rem = (uint64_t)index;
  for (i = 0u; i < stsc_cnt; ++i) {
    const uint8_t *e = data + m->stsc_off + 8u + (size_t)i * 12u;
    uint32_t fc = mp4_u32be(e), spc = mp4_u32be(e + 4u);
    uint32_t next_fc = (i + 1u < stsc_cnt) ? mp4_u32be(e + 12u) : (chunk_cnt + 1u);
    uint64_t nchunks, span;
    if (fc == 0u || spc == 0u || next_fc < fc) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    nchunks = (uint64_t)(next_fc - fc);
    span = (nchunks > 0xFFFFFFFFu / (uint64_t)spc) ? 0xFFFFFFFFULL
                                                   : (nchunks * (uint64_t)spc);
    if (rem < span) {
      chunk_idx = (fc - 1u) + (uint32_t)(rem / (uint64_t)spc);
      chunk_first_sample = index - (uint32_t)(rem % (uint64_t)spc);
      found_chunk = 1;
      break;
    }
    rem -= span;
  }
  if (!found_chunk || chunk_idx >= chunk_cnt) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  off64 = m->stco_is_64
              ? mp4_u64be(data + m->stco_off + 8u + (size_t)chunk_idx * 8u)
              : (uint64_t)mp4_u32be(data + m->stco_off + 8u + (size_t)chunk_idx * 4u);
  for (i = chunk_first_sample; i < index; ++i) {
    uint32_t prev_sz = mp4_stsz_size(data, m, i, &ok);
    if (!ok) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (off64 > UINT64_MAX - prev_sz) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    off64 += (uint64_t)prev_sz;
  }
  ssz = mp4_stsz_size(data, m, index, &ok);
  if (!ok || ssz == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (off64 > SIZE_MAX || off64 > UINT64_MAX - ssz) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;

  {
    uint32_t dur_ts = mp4_stts_info(data, m, index, &dts_ts);
    int64_t cto = mp4_ctts_offset(data, m, index);
    out->offset = (size_t)off64;
    out->size = (size_t)ssz;
    out->duration_ms = mp4_ts_to_ms_internal(dur_ts, m->timescale, m->default_delay_ms);
    out->is_keyframe = mp4_is_stss_sync(data, m, index);
    if (!mp4_timestamps_internal(m, dts_ts, cto, &out->dts_ms, &out->pts_ms))
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  return CAPY_VIDEO_OK;
}

uint32_t mp4_find_keyframe(const uint8_t *data, size_t size,
                           const struct mp4_demux *m, uint32_t target_index) {
  uint32_t entries, i, best = 0u;
  if (!data || !m || target_index == 0u) return 0u;
  if (target_index >= m->moov_sample_count) {
    uint32_t fkf = 0u;
    (void)mp4_walk_fragments_internal(data, size, m, m->sample_count, 0,
                                      target_index - m->moov_sample_count, 0, 0, &fkf);
    return m->moov_sample_count + fkf;
  }
  if (!m->has_stss) return target_index;
  if (m->stss_len < 8u || !mp4_table_present(size, m->stss_off, m->stss_len)) return 0u;
  entries = mp4_u32be(data + m->stss_off + 4u);
  if ((size_t)entries > (m->stss_len - 8u) / 4u)
    entries = (uint32_t)((m->stss_len - 8u) / 4u);
  for (i = 0u; i < entries; ++i) {
    uint32_t s = mp4_u32be(data + m->stss_off + 8u + (size_t)i * 4u);
    if (s == 0u) continue;
    if (s - 1u <= target_index) best = s - 1u;
    else break;
  }
  return best;
}

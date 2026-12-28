#include "internal/mp4_internal.h"

static const uint32_t k_aac_sr_table[13] = {
    96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u,
    22050u, 16000u, 12000u, 11025u, 8000u, 7350u};

static void mp4_parse_esds_asc(const uint8_t *data, size_t off, size_t len,
                               struct mp4_audio_demux *a) {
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
      pos += 13u;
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

void mp4_audio_to_demux_internal(const struct mp4_audio_demux *a,
                                 struct mp4_demux *m) {
  mp4_reset_internal(m);
  m->codec = MP4_CODEC_H264;
  m->track_id = a->track_id;
  m->timescale = a->timescale;
  m->duration_ts = a->duration_ts;
  m->mvhd_timescale = a->mvhd_timescale;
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
  m->elst_media_time = a->elst_media_time;
  m->elst_empty_ms = a->elst_empty_ms;
  m->trex_default_dur = a->trex_default_dur;
  m->trex_default_size = a->trex_default_size;
  m->trex_default_flags = a->trex_default_flags;
  m->has_fragments = a->has_fragments;
}

int mp4_parse_audio_trak_internal(const uint8_t *data, size_t off, size_t len,
                                  struct mp4_audio_demux *out) {
  size_t pos = off, end = off + len, elst_off = 0u, elst_len = 0u;
  struct mp4_box b;
  int is_audio = 0, got_mp4a = 0;
  uint32_t mvhd_ts = out->mvhd_timescale ? out->mvhd_timescale : 1000u;

  out->track_id = 0u;
  out->timescale = 0u;
  out->duration_ts = 0u;
  out->mvhd_timescale = mvhd_ts;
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
  out->elst_media_time = 0;
  out->elst_empty_ms = 0u;
  out->trex_default_dur = out->trex_default_size = out->trex_default_flags = 0u;
  out->has_fragments = 0;

  while (mp4_read_box_internal(data, pos, end, &b)) {
    if (mp4_eq4(b.type, "tkhd") && b.payload_len >= 20u) {
      uint8_t ver = data[b.payload_off];
      if (ver == 0u) out->track_id = mp4_u32be(data + b.payload_off + 12u);
      else if (ver == 1u && b.payload_len >= 28u)
        out->track_id = mp4_u32be(data + b.payload_off + 20u);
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
          while (mp4_read_box_internal(data, npos, nend, &nb)) {
            if (mp4_eq4(nb.type, "stbl")) {
              size_t spos = nb.payload_off, send = nb.payload_off + nb.payload_len;
              struct mp4_box sb;
              while (mp4_read_box_internal(data, spos, send, &sb)) {
                if (mp4_eq4(sb.type, "stsd") && sb.payload_len >= 16u) {
                  struct mp4_box entry;
                  if (mp4_read_box_internal(data, sb.payload_off + 8u,
                                            sb.payload_off + sb.payload_len, &entry) &&
                      mp4_eq4(entry.type, "mp4a") && entry.payload_len >= 28u) {
                    size_t cpos = entry.payload_off + 28u;
                    size_t cend = entry.payload_off + entry.payload_len;
                    struct mp4_box cb;
                    got_mp4a = 1;
                    out->channels = mp4_u16be(data + entry.payload_off + 16u);
                    out->sample_rate = mp4_u32be(data + entry.payload_off + 24u) >> 16;
                    while (mp4_read_box_internal(data, cpos, cend, &cb)) {
                      if (mp4_eq4(cb.type, "esds")) {
                        mp4_parse_esds_asc(data, cb.payload_off, cb.payload_len, out);
                      } else if (mp4_eq4(cb.type, "wave")) {
                        size_t wpos = cb.payload_off, wend = cb.payload_off + cb.payload_len;
                        struct mp4_box wb;
                        while (mp4_read_box_internal(data, wpos, wend, &wb)) {
                          if (mp4_eq4(wb.type, "esds"))
                            mp4_parse_esds_asc(data, wb.payload_off, wb.payload_len, out);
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
  if (elst_len > 0u) {
    mp4_parse_elst_internal(data, elst_off, elst_len, out->mvhd_timescale,
                            &out->elst_media_time, &out->elst_empty_ms);
  }
  return is_audio && got_mp4a;
}

int mp4_parse_audio_memory(const uint8_t *data, size_t size,
                           uint32_t max_samples, struct mp4_audio_demux *out) {
  size_t pos = 0u, mvex_off = 0u, mvex_len = 0u;
  struct mp4_box top;
  int found = 0;
  uint32_t boxes = 0u;
  struct mp4_demux tmp;
  uint32_t mvhd_ts = 1000u;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  out->sample_count = 0u;
  out->has_fragments = 0;
  out->mvhd_timescale = 1000u;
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
        } else if (mp4_eq4(mb.type, "trak") && !found) {
          out->mvhd_timescale = mvhd_ts;
          if (mp4_parse_audio_trak_internal(data, mb.payload_off, mb.payload_len, out))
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
    mp4_audio_to_demux_internal(out, &tmp);
    mp4_parse_mvex_internal(data, mvex_off, mvex_len, &tmp);
    out->trex_default_dur = tmp.trex_default_dur;
    out->trex_default_size = tmp.trex_default_size;
    out->trex_default_flags = tmp.trex_default_flags;
  }
  out->sample_count = out->moov_sample_count;
  if (out->has_fragments && out->sample_count < max_samples) {
    uint32_t fcnt = 0u;
    mp4_audio_to_demux_internal(out, &tmp);
    int rc = mp4_walk_fragments_internal(data, size, &tmp,
                                      max_samples - out->sample_count, 0, 0u,
                                      &fcnt, 0, 0);
    if (rc != CAPY_VIDEO_OK) return rc;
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
  mp4_audio_to_demux_internal(a, &tmp);
  return mp4_get_sample(data, size, &tmp, index, out);
}

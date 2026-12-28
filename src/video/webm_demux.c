#include "internal/webm_demux.h"
#include "capy_video.h"

#define EBML_ID_HEADER 0x1A45DFA3u
#define EBML_ID_SEGMENT 0x18538067u
#define EBML_ID_SEEK_HEAD 0x114D9B74u
#define EBML_ID_INFO 0x1549A966u
#define EBML_ID_TIMECODE_SCALE 0x2AD7B1u
#define EBML_ID_DURATION 0x4489u
#define EBML_ID_TRACKS 0x1654AE6Bu
#define EBML_ID_TRACK_ENTRY 0xAEu
#define EBML_ID_TRACK_NUM 0xD7u
#define EBML_ID_TRACK_TYPE 0x83u
#define EBML_ID_CODEC_ID 0x86u
#define EBML_ID_CODEC_PRIVATE 0x63A2u
#define EBML_ID_CODEC_DELAY 0x56AAu
#define EBML_ID_SEEK_PREROLL 0x56BBu
#define EBML_ID_DEFAULT_DUR 0x23E383u
#define EBML_ID_VIDEO 0xE0u
#define EBML_ID_PIXEL_W 0xB0u
#define EBML_ID_PIXEL_H 0xBAu
#define EBML_ID_AUDIO 0xE1u
#define EBML_ID_SAMPLE_FREQ 0xB5u
#define EBML_ID_CHANNELS 0x9Fu
#define EBML_ID_CLUSTER 0x1F43B675u
#define EBML_ID_TIMECODE 0xE7u
#define EBML_ID_SIMPLE_BLOCK 0xA3u
#define EBML_ID_BLOCK_GROUP 0xA0u
#define EBML_ID_BLOCK 0xA1u
#define EBML_ID_BLOCK_DURATION 0x9Bu
#define EBML_ID_REF_BLOCK 0xFBu
#define EBML_ID_CUES 0x1C53BB6Bu
#define EBML_ID_CUE_POINT 0xBBu
#define EBML_ID_CUE_TIME 0xB3u
#define EBML_ID_CUE_TRACK_POS 0xB7u
#define EBML_ID_CUE_CLUSTER_POS 0xF1u
#define EBML_ID_TAGS 0x1254C367u
#define EBML_ID_CHAPTERS 0x1043A770u
#define EBML_ID_ATTACHMENTS 0x1941A469u

static int webm_is_segment_child(uint32_t id) {
  return id == EBML_ID_SEEK_HEAD || id == EBML_ID_INFO ||
         id == EBML_ID_TRACKS || id == EBML_ID_CLUSTER ||
         id == EBML_ID_CUES || id == EBML_ID_TAGS ||
         id == EBML_ID_CHAPTERS || id == EBML_ID_ATTACHMENTS;
}

/* Status: 1 = OK, 0 = NEED_DATA (truncated), -1 = INVALID (corrupt VINT/ID). */
static int webm_read_id_st(const uint8_t *data, size_t pos, size_t end,
                           uint32_t *out_id, size_t *out_len) {
  uint8_t first, mask = 0x80u;
  size_t len = 1u, i;
  uint32_t id = 0u;
  if (pos >= end) return 0;
  first = data[pos];
  if (first == 0u) return -1;
  while ((first & mask) == 0u && len < 4u) { mask >>= 1; len++; }
  if ((first & mask) == 0u) return -1;
  if (len > end - pos) return 0;
  for (i = 0u; i < len; ++i) id = (id << 8) | (uint32_t)data[pos + i];
  *out_id = id;
  *out_len = len;
  return 1;
}

static int webm_read_vint_st(const uint8_t *data, size_t pos, size_t end,
                             uint64_t *out_val, size_t *out_len,
                             int *out_unknown) {
  uint8_t first, mask = 0x80u;
  size_t len = 1u, i;
  uint64_t val, all_ones;
  if (pos >= end) return 0;
  first = data[pos];
  if (first == 0u) return -1;
  while ((first & mask) == 0u && len < 8u) { mask >>= 1; len++; }
  if ((first & mask) == 0u) return -1;
  if (len > end - pos) return 0;
  val = (uint64_t)(first & (uint8_t)(mask - 1u));
  for (i = 1u; i < len; ++i) val = (val << 8) | (uint64_t)data[pos + i];
  all_ones = ((uint64_t)1u << (len * 7u)) - 1u;
  if (out_unknown) *out_unknown = (val == all_ones) ? 1 : 0;
  *out_val = val;
  *out_len = len;
  return 1;
}

struct webm_elem {
  uint32_t id;
  size_t payload_off;
  size_t payload_len;
  size_t next_off;
  int unknown_size;
};

static int webm_read_elem_st(const uint8_t *data, size_t pos, size_t end,
                             struct webm_elem *e) {
  uint32_t id = 0u;
  uint64_t sz = 0u;
  size_t id_len = 0u, sz_len = 0u, payload_off;
  int unknown = 0, rc;
  rc = webm_read_id_st(data, pos, end, &id, &id_len);
  if (rc <= 0) return rc;
  rc = webm_read_vint_st(data, pos + id_len, end, &sz, &sz_len, &unknown);
  if (rc <= 0) return rc;
  payload_off = pos + id_len + sz_len;
  if (unknown) {
    sz = (uint64_t)(end - payload_off);
  } else if (sz > (uint64_t)(end - payload_off)) {
    return 0;
  }
  e->id = id;
  e->payload_off = payload_off;
  e->payload_len = (size_t)sz;
  e->next_off = payload_off + (size_t)sz;
  e->unknown_size = unknown;
  return 1;
}

static uint64_t webm_read_uint(const uint8_t *p, size_t len) {
  uint64_t v = 0u;
  size_t i;
  if (len > 8u) len = 8u;
  for (i = 0u; i < len; ++i) v = (v << 8) | (uint64_t)p[i];
  return v;
}

/* Pure-C11 IEEE-754 big-endian float32/float64 -> rounded uint64_t (no libm). */
static uint64_t webm_read_float_u64(const uint8_t *p, size_t len, uint64_t scale) {
  uint64_t frac;
  int exp, shift;
  if (len == 4u) {
    uint32_t u = (uint32_t)webm_read_uint(p, 4u);
    if ((u & 0x80000000u) != 0u) return 0u;
    exp = (int)((u >> 23) & 0xFFu);
    if (exp == 0 || exp == 0xFF) return 0u;
    exp -= 127;
    frac = (uint64_t)((u & 0x7FFFFFu) | 0x800000u);
    shift = exp - 23;
  } else if (len == 8u) {
    uint64_t u = webm_read_uint(p, 8u);
    if ((u >> 63) != 0u) return 0u;
    exp = (int)((u >> 52) & 0x7FFu);
    if (exp == 0 || exp == 0x7FF) return 0u;
    exp -= 1023;
    frac = (u & UINT64_C(0xFFFFFFFFFFFFF)) | (UINT64_C(1) << 52);
    shift = exp - 52;
  } else {
    return 0u;
  }
  /* Compute (frac * 2^shift) * scale without overflow. */
  uint64_t whole = 0u;
  if (shift >= 0) {
    if (shift >= 63) return 0u;
    if (frac > (UINT64_MAX >> shift)) return 0u;
    whole = frac << shift;
    if (scale > 1u && whole > UINT64_MAX / scale) return UINT64_MAX;
    return whole * scale;
  }
  int rshift = -shift;
  if (rshift >= 64) return 0u;
  whole = frac >> rshift;
  if (scale <= 1u) return whole;
  uint64_t rem = frac & ((UINT64_C(1) << rshift) - 1u);
  if (whole > UINT64_MAX / scale) return UINT64_MAX;
  uint64_t res = whole * scale;
  uint64_t extra = (rshift <= 20) ? ((rem * scale) >> rshift)
                                  : ((rem >> (rshift - 16)) * scale) >> 16;
  return res > UINT64_MAX - extra ? UINT64_MAX : res + extra;
}

static int webm_str_eq(const uint8_t *p, size_t len, const char *s) {
  size_t i = 0u;
  while (s[i]) {
    if (i >= len || p[i] != (uint8_t)s[i]) return 0;
    i++;
  }
  return i == len;
}

static enum webm_video_codec webm_classify_vcodec(const uint8_t *p, size_t len) {
  if (webm_str_eq(p, len, "V_MJPEG")) return WEBM_CODEC_MJPEG;
  if (webm_str_eq(p, len, "V_VP8")) return WEBM_CODEC_VP8;
  if (webm_str_eq(p, len, "V_VP9")) return WEBM_CODEC_VP9;
  if (webm_str_eq(p, len, "V_AV1")) return WEBM_CODEC_AV1;
  if (webm_str_eq(p, len, "V_MPEG4/ISO/AVC")) return WEBM_CODEC_H264;
  return WEBM_CODEC_UNSUPPORTED;
}

static enum webm_audio_codec webm_classify_acodec(const uint8_t *p, size_t len) {
  if (webm_str_eq(p, len, "A_VORBIS")) return WEBM_ACODEC_VORBIS;
  if (webm_str_eq(p, len, "A_OPUS")) return WEBM_ACODEC_OPUS;
  return WEBM_ACODEC_UNSUPPORTED;
}

static int webm_tc_to_ms(uint64_t tc_ticks, int16_t rel_tc, uint64_t scale_ns,
                         uint64_t *out_dts_ms, int64_t *out_pts_ms,
                         uint64_t *out_raw_ns) {
  int64_t signed_tc;
  uint64_t abs_tc;
  int neg = 0;
  if (rel_tc >= 0) {
    if (tc_ticks > UINT64_MAX - (uint64_t)rel_tc) return 0;
    abs_tc = tc_ticks + (uint64_t)rel_tc;
  } else {
    uint64_t mag = (uint64_t)(-(int32_t)rel_tc);
    if (tc_ticks >= mag) {
      abs_tc = tc_ticks - mag;
    } else {
      abs_tc = mag - tc_ticks;
      neg = 1;
    }
  }
  uint64_t sec_ns = abs_tc;
  uint64_t ns_val = 0u;
  uint64_t ms_val = 0u;
  if (scale_ns == 0u) scale_ns = 1000000u;
  if (scale_ns == 1000000u) {
    ms_val = sec_ns;
    ns_val = (sec_ns <= UINT64_MAX / 1000000u) ? sec_ns * 1000000u : UINT64_MAX;
  } else {
    uint64_t q = sec_ns / 1000000u;
    uint64_t r = sec_ns % 1000000u;
    uint64_t p1 = (q <= UINT64_MAX / scale_ns) ? q * scale_ns : UINT64_MAX;
    uint64_t p2 = (r * (scale_ns / 1000u)) / 1000u;
    uint64_t p3 = (r * (scale_ns % 1000u)) / 1000000u;
    ms_val = p1;
    if (ms_val <= UINT64_MAX - p2) ms_val += p2; else ms_val = UINT64_MAX;
    if (ms_val <= UINT64_MAX - p3) ms_val += p3; else ms_val = UINT64_MAX;
    ns_val = (sec_ns <= UINT64_MAX / scale_ns) ? sec_ns * scale_ns : UINT64_MAX;
  }
  if (ms_val > (uint64_t)INT64_MAX) ms_val = (uint64_t)INT64_MAX;
  signed_tc = neg ? -(int64_t)ms_val : (int64_t)ms_val;
  if (out_dts_ms) *out_dts_ms = neg ? 0u : ms_val;
  if (out_pts_ms) *out_pts_ms = signed_tc;
  if (out_raw_ns) *out_raw_ns = neg ? 0u : ns_val;
  return 1;
}

static void webm_parse_track_entry(const uint8_t *data, size_t off, size_t len,
                                   struct webm_demux *w) {
  size_t pos = off, end = off + len;
  struct webm_elem e;
  uint64_t tnum = 0u, ttype = 0u, def_dur = 0u, cdelay = 0u, spreroll = 0u;
  uint32_t pw = 0u, ph = 0u, asr = 0u;
  uint16_t ach = 0u;
  enum webm_video_codec vcodec = WEBM_CODEC_NONE;
  enum webm_audio_codec acodec = WEBM_ACODEC_NONE;
  size_t cp_off = 0u, cp_len = 0u;

  while (webm_read_elem_st(data, pos, end, &e) == 1) {
    if (e.id == EBML_ID_TRACK_NUM) {
      tnum = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_TRACK_TYPE) {
      ttype = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_CODEC_ID) {
      vcodec = webm_classify_vcodec(data + e.payload_off, e.payload_len);
      acodec = webm_classify_acodec(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_CODEC_PRIVATE) {
      cp_off = e.payload_off;
      cp_len = e.payload_len;
    } else if (e.id == EBML_ID_CODEC_DELAY) {
      cdelay = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_SEEK_PREROLL) {
      spreroll = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_DEFAULT_DUR) {
      def_dur = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_VIDEO) {
      size_t vp = e.payload_off, ve = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem_st(data, vp, ve, &sub) == 1) {
        if (sub.id == EBML_ID_PIXEL_W)
          pw = (uint32_t)webm_read_uint(data + sub.payload_off, sub.payload_len);
        else if (sub.id == EBML_ID_PIXEL_H)
          ph = (uint32_t)webm_read_uint(data + sub.payload_off, sub.payload_len);
        if (sub.next_off <= vp) break;
        vp = sub.next_off;
      }
    } else if (e.id == EBML_ID_AUDIO) {
      size_t ap = e.payload_off, ae = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem_st(data, ap, ae, &sub) == 1) {
        if (sub.id == EBML_ID_SAMPLE_FREQ)
          asr = (uint32_t)webm_read_float_u64(data + sub.payload_off, sub.payload_len, 1u);
        else if (sub.id == EBML_ID_CHANNELS)
          ach = (uint16_t)webm_read_uint(data + sub.payload_off, sub.payload_len);
        if (sub.next_off <= ap) break;
        ap = sub.next_off;
      }
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }

  if ((ttype == 1u || (ttype == 0u && pw > 0u && ph > 0u)) &&
      w->codec == WEBM_CODEC_NONE) {
    w->codec = (vcodec != WEBM_CODEC_NONE) ? vcodec : WEBM_CODEC_UNSUPPORTED;
    w->video_track_num = tnum;
    w->width = pw;
    w->height = ph;
    w->default_duration_ns = def_dur;
    w->codec_private_off = cp_off;
    w->codec_private_len = cp_len;
  } else if (ttype == 2u && !w->has_audio) {
    w->has_audio = 1;
    w->audio_codec = (acodec != WEBM_ACODEC_NONE) ? acodec : WEBM_ACODEC_UNSUPPORTED;
    w->audio_track_num = tnum;
    w->audio_sample_rate = asr;
    w->audio_channels = ach;
    w->audio_codec_delay_ns = cdelay;
    w->audio_seek_preroll_ns = spreroll;
    w->audio_codec_private_off = cp_off;
    w->audio_codec_private_len = cp_len;
  }
}

static int webm_parse_block_payload(const uint8_t *data, size_t off, size_t len,
                                    uint64_t want_track, int is_simple,
                                    int blockgroup_is_key, uint64_t cluster_tc,
                                    uint64_t scale_ns, uint32_t default_delay_ms,
                                    int allow_lacing,
                                    struct webm_frame_info *out) {
  uint64_t tnum = 0u;
  size_t vlen = 0u, hdr;
  int16_t rel_tc;
  uint8_t flags;
  if (len < 4u) return 0;
  if (webm_read_vint_st(data, off, off + len, &tnum, &vlen, 0) != 1) return 0;
  if (want_track != 0u && tnum != want_track) return 0;
  hdr = vlen + 3u;
  if (hdr >= len) return 0;
  rel_tc = (int16_t)(((uint16_t)data[off + vlen] << 8) | (uint16_t)data[off + vlen + 1u]);
  flags = data[off + vlen + 2u];
  if (!allow_lacing && (flags & 0x06u) != 0u) return 0;
  if (out) {
    out->offset = off + hdr;
    out->size = len - hdr;
    out->delay_ms = default_delay_ms;
    out->is_keyframe = is_simple ? ((flags & 0x80u) ? 1 : 0) : blockgroup_is_key;
    out->discardable = (flags & 0x01u) ? 1 : 0;
    (void)webm_tc_to_ms(cluster_tc, rel_tc, scale_ns,
                        &out->dts_ms, &out->pts_ms, &out->raw_timecode_ns);
  }
  return 1;
}

static size_t webm_cluster_child_end(const uint8_t *data, size_t payload_off,
                                     size_t limit, int unknown_size, size_t declared_end) {
  if (!unknown_size) return declared_end <= limit ? declared_end : limit;
  size_t p = payload_off;
  while (p < limit) {
    uint32_t id = 0u;
    size_t id_len = 0u;
    if (webm_read_id_st(data, p, limit, &id, &id_len) != 1) break;
    if (webm_is_segment_child(id)) return p;
    struct webm_elem sub;
    if (webm_read_elem_st(data, p, limit, &sub) != 1 || sub.next_off <= p) break;
    p = sub.next_off;
  }
  return limit;
}

static int webm_scan_clusters(const uint8_t *data, const struct webm_demux *w,
                              uint64_t want_track, int allow_lacing,
                              uint32_t max_frames, int want_frame,
                              uint32_t target_idx, uint32_t *out_count,
                              uint32_t *out_last_kf,
                              struct webm_frame_info *out_frame) {
  size_t pos = w->segment_off, end = w->segment_end;
  struct webm_elem e;
  uint32_t count = 0u, last_kf = 0u;
  while (webm_read_elem_st(data, pos, end, &e) == 1) {
    if (e.id == EBML_ID_CLUSTER) {
      size_t cp = e.payload_off;
      size_t ce = webm_cluster_child_end(data, cp, end, e.unknown_size, e.next_off);
      uint64_t cluster_tc = 0u;
      struct webm_elem ce_el;
      while (cp < ce && webm_read_elem_st(data, cp, ce, &ce_el) == 1) {
        if (ce_el.id == EBML_ID_TIMECODE) {
          cluster_tc = webm_read_uint(data + ce_el.payload_off, ce_el.payload_len);
        } else if (ce_el.id == EBML_ID_SIMPLE_BLOCK) {
          struct webm_frame_info fi;
          if (webm_parse_block_payload(data, ce_el.payload_off, ce_el.payload_len,
                                       want_track, 1, 0, cluster_tc,
                                       w->timecode_scale_ns, w->default_delay_ms,
                                       allow_lacing, &fi)) {
            if (fi.is_keyframe && count <= target_idx) last_kf = count;
            if (want_frame && count == target_idx) {
              *out_frame = fi;
              if (out_last_kf) *out_last_kf = last_kf;
              return CAPY_VIDEO_OK;
            }
            if (count < max_frames) count++;
          }
        } else if (ce_el.id == EBML_ID_BLOCK_GROUP) {
          size_t gp = ce_el.payload_off, ge = ce_el.payload_off + ce_el.payload_len;
          size_t blk_off = 0u, blk_len = 0u;
          uint64_t blk_dur = 0u;
          int has_blk = 0, has_ref = 0;
          struct webm_elem be;
          while (gp < ge && webm_read_elem_st(data, gp, ge, &be) == 1) {
            if (be.id == EBML_ID_BLOCK) {
              blk_off = be.payload_off; blk_len = be.payload_len; has_blk = 1;
            } else if (be.id == EBML_ID_BLOCK_DURATION) {
              blk_dur = webm_read_uint(data + be.payload_off, be.payload_len);
            } else if (be.id == EBML_ID_REF_BLOCK) {
              has_ref = 1;
            }
            if (be.next_off <= gp) break;
            gp = be.next_off;
          }
          if (has_blk) {
            struct webm_frame_info fi;
            uint32_t dms = w->default_delay_ms;
            if (blk_dur > 0u) {
              uint64_t tmp_ms = 0u;
              if (webm_tc_to_ms(blk_dur, 0, w->timecode_scale_ns, &tmp_ms, 0, 0) &&
                  tmp_ms > 0u && tmp_ms <= 60000u)
                dms = (uint32_t)tmp_ms;
            }
            if (webm_parse_block_payload(data, blk_off, blk_len, want_track, 0,
                                         !has_ref, cluster_tc,
                                         w->timecode_scale_ns, dms,
                                         allow_lacing, &fi)) {
              if (fi.is_keyframe && count <= target_idx) last_kf = count;
              if (want_frame && count == target_idx) {
                *out_frame = fi;
                if (out_last_kf) *out_last_kf = last_kf;
                return CAPY_VIDEO_OK;
              }
              if (count < max_frames) count++;
            }
          }
        }
        if (ce_el.next_off <= cp) break;
        cp = ce_el.next_off;
      }
      pos = ce;
      continue;
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }
  if (out_count) *out_count = count;
  if (out_last_kf) *out_last_kf = last_kf;
  return want_frame ? CAPY_VIDEO_ERR_EOF : CAPY_VIDEO_OK;
}

int webm_detect_memory(const uint8_t *data, size_t size) {
  struct webm_elem hdr;
  if (!data || size < 12u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (data[0] != 0x1Au || data[1] != 0x45u || data[2] != 0xDFu || data[3] != 0xA3u)
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (webm_read_elem_st(data, 0u, size, &hdr) != 1 || hdr.id != EBML_ID_HEADER)
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  return CAPY_VIDEO_OK;
}

int webm_parse_memory(const uint8_t *data, size_t size, uint32_t max_frames,
                      struct webm_demux *out) {
  struct webm_elem hdr, seg, e;
  size_t pos;
  uint64_t raw_dur_ticks = 0u;
  int rc;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out = (struct webm_demux){0};
  out->timecode_scale_ns = 1000000u;
  out->fps_num = 25u;
  out->fps_den = 1u;
  out->default_delay_ms = 40u;

  rc = webm_read_elem_st(data, 0u, size, &hdr);
  if (rc < 0 || (rc == 1 && hdr.id != EBML_ID_HEADER)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (rc == 0) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  pos = hdr.next_off;
  while ((rc = webm_read_elem_st(data, pos, size, &seg)) == 1) {
    if (seg.id == EBML_ID_SEGMENT) {
      out->segment_off = seg.payload_off;
      out->segment_end = seg.payload_off + seg.payload_len;
      out->segment_unknown_size = seg.unknown_size;
      break;
    }
    if (seg.next_off <= pos) break;
    pos = seg.next_off;
  }
  if (out->segment_end <= out->segment_off)
    return rc == 0 ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_ERR_CORRUPT_DATA;

  pos = out->segment_off;
  while ((rc = webm_read_elem_st(data, pos, out->segment_end, &e)) == 1) {
    if (e.id == EBML_ID_INFO) {
      size_t ip = e.payload_off, ie = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem_st(data, ip, ie, &sub) == 1) {
        if (sub.id == EBML_ID_TIMECODE_SCALE) {
          uint64_t ts = webm_read_uint(data + sub.payload_off, sub.payload_len);
          if (ts > 0u) out->timecode_scale_ns = ts;
        } else if (sub.id == EBML_ID_DURATION) {
          raw_dur_ticks = webm_read_float_u64(data + sub.payload_off, sub.payload_len, 1u);
        }
        if (sub.next_off <= ip) break;
        ip = sub.next_off;
      }
    } else if (e.id == EBML_ID_TRACKS) {
      size_t tp = e.payload_off, te = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem_st(data, tp, te, &sub) == 1) {
        if (sub.id == EBML_ID_TRACK_ENTRY)
          webm_parse_track_entry(data, sub.payload_off, sub.payload_len, out);
        if (sub.next_off <= tp) break;
        tp = sub.next_off;
      }
    } else if (e.id == EBML_ID_CUES) {
      out->cues_off = e.payload_off;
      out->cues_len = e.payload_len;
    } else if (e.id == EBML_ID_CLUSTER && out->first_cluster_off == 0u) {
      out->first_cluster_off = pos;
      if (e.unknown_size) {
        pos = webm_cluster_child_end(data, e.payload_off, out->segment_end, 1, e.next_off);
        continue;
      }
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }

  if (out->codec == WEBM_CODEC_NONE || out->width == 0u || out->height == 0u)
    return rc == 0 ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (raw_dur_ticks > 0u)
    (void)webm_tc_to_ms(raw_dur_ticks, 0, out->timecode_scale_ns, &out->duration_ms, 0, 0);
  if (out->default_duration_ns >= 1000000u) {
    uint64_t ms = out->default_duration_ns / 1000000u;
    if (ms > 60000u) ms = 60000u;
    out->default_delay_ms = (uint32_t)ms;
    out->fps_num = (uint32_t)(1000000000ULL / out->default_duration_ns);
    if (out->fps_num == 0u) out->fps_num = 1u;
    out->fps_den = 1u;
  }
  (void)webm_scan_clusters(data, out, out->video_track_num, 0, max_frames, 0, 0u,
                           &out->frame_count, 0, 0);
  return CAPY_VIDEO_OK;
}

/* Parse EBML header + Info/Tracks/Cues from a streaming prefix window even when
 * the outer Segment payload extends beyond size. */
int webm_parse_header_prefix(const uint8_t *data, size_t size,
                             struct webm_demux *out) {
  struct webm_elem hdr, e;
  size_t pos, idl = 0u, szl = 0u;
  uint32_t sid = 0u;
  uint64_t ssz = 0u, raw_dur_ticks = 0u;
  int unk = 0, rc;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  *out = (struct webm_demux){0};
  out->timecode_scale_ns = 1000000u;
  out->fps_num = 25u;
  out->fps_den = 1u;
  out->default_delay_ms = 40u;

  rc = webm_read_elem_st(data, 0u, size, &hdr);
  if (rc < 0 || (rc == 1 && hdr.id != EBML_ID_HEADER)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (rc == 0) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  pos = hdr.next_off;
  while (pos < size) {
    rc = webm_read_id_st(data, pos, size, &sid, &idl);
    if (rc <= 0) return rc < 0 ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA;
    rc = webm_read_vint_st(data, pos + idl, size, &ssz, &szl, &unk);
    if (rc <= 0) return rc < 0 ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (sid == EBML_ID_SEGMENT) {
      out->segment_off = pos + idl + szl;
      out->segment_unknown_size = unk;
      out->segment_end = (!unk && ssz <= (uint64_t)(size - out->segment_off))
                             ? out->segment_off + (size_t)ssz : size;
      pos = out->segment_off;
      break;
    }
    if (unk || ssz > (uint64_t)(size - (pos + idl + szl)))
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    pos += idl + szl + (size_t)ssz;
  }
  if (out->segment_off == 0u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  while (pos < size) {
    uint32_t eid = 0u;
    size_t eidl = 0u;
    rc = webm_read_id_st(data, pos, size, &eid, &eidl);
    if (rc <= 0) break;
    if (eid == EBML_ID_CLUSTER) {
      out->first_cluster_off = pos;
      break;
    }
    rc = webm_read_elem_st(data, pos, size, &e);
    if (rc <= 0) break;
    if (e.id == EBML_ID_INFO) {
      size_t ip = e.payload_off, ie = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem_st(data, ip, ie, &sub) == 1) {
        if (sub.id == EBML_ID_TIMECODE_SCALE) {
          uint64_t ts = webm_read_uint(data + sub.payload_off, sub.payload_len);
          if (ts > 0u) out->timecode_scale_ns = ts;
        } else if (sub.id == EBML_ID_DURATION) {
          raw_dur_ticks = webm_read_float_u64(data + sub.payload_off, sub.payload_len, 1u);
        }
        if (sub.next_off <= ip) break;
        ip = sub.next_off;
      }
    } else if (e.id == EBML_ID_TRACKS) {
      size_t tp = e.payload_off, te = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem_st(data, tp, te, &sub) == 1) {
        if (sub.id == EBML_ID_TRACK_ENTRY)
          webm_parse_track_entry(data, sub.payload_off, sub.payload_len, out);
        if (sub.next_off <= tp) break;
        tp = sub.next_off;
      }
    } else if (e.id == EBML_ID_CUES) {
      out->cues_off = e.payload_off;
      out->cues_len = e.payload_len;
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }
  if (out->codec == WEBM_CODEC_NONE && !out->has_audio)
    return rc == 0 ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (out->codec != WEBM_CODEC_NONE && (out->width == 0u || out->height == 0u))
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (raw_dur_ticks > 0u)
    (void)webm_tc_to_ms(raw_dur_ticks, 0, out->timecode_scale_ns, &out->duration_ms, 0, 0);
  if (out->default_duration_ns >= 1000000u) {
    uint64_t ms = out->default_duration_ns / 1000000u;
    if (ms > 60000u) ms = 60000u;
    out->default_delay_ms = (uint32_t)ms;
    out->fps_num = (uint32_t)(1000000000ULL / out->default_duration_ns);
    if (out->fps_num == 0u) out->fps_num = 1u;
    out->fps_den = 1u;
  }
  return CAPY_VIDEO_OK;
}

int webm_get_frame(const uint8_t *data, size_t size, const struct webm_demux *w,
                   uint32_t frame_index, struct webm_frame_info *out) {
  int rc;
  if (!data || !w || !out || w->segment_end > size || w->segment_off > w->segment_end)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  rc = webm_scan_clusters(data, w, w->video_track_num, 0,
                          frame_index + 1u, 1, frame_index, 0, 0, out);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (out->offset > size || out->size > size - out->offset)
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  return CAPY_VIDEO_OK;
}

int webm_get_audio_frame(const uint8_t *data, size_t size,
                         const struct webm_demux *w, uint32_t frame_index,
                         struct webm_frame_info *out) {
  int rc;
  if (!data || !w || !out || !w->has_audio || w->segment_end > size ||
      w->segment_off > w->segment_end)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  rc = webm_scan_clusters(data, w, w->audio_track_num, 1,
                          frame_index + 1u, 1, frame_index, 0, 0, out);
  if (rc != CAPY_VIDEO_OK) return rc;
  if (out->offset > size || out->size > size - out->offset)
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  return CAPY_VIDEO_OK;
}

uint32_t webm_find_keyframe(const uint8_t *data, size_t size,
                            const struct webm_demux *w, uint32_t target_index) {
  uint32_t kf = 0u;
  struct webm_frame_info tmp;
  if (!data || !w || target_index == 0u || w->segment_end > size ||
      w->segment_off > w->segment_end)
    return 0u;
  (void)webm_scan_clusters(data, w, w->video_track_num, 0,
                           target_index + 1u, 1, target_index, 0, &kf, &tmp);
  return kf;
}

int webm_seek_ms(const uint8_t *data, size_t size, const struct webm_demux *w,
                 uint64_t target_ms, uint32_t *out_frame_index,
                 size_t *out_cluster_offset) {
  size_t pos, end;
  struct webm_elem e;
  uint32_t count = 0u, best_kf = 0u;
  size_t best_cluster = 0u;
  if (!data || !w || w->segment_end > size || w->segment_off > w->segment_end)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  best_cluster = w->first_cluster_off ? w->first_cluster_off : w->segment_off;
  pos = w->segment_off;
  end = w->segment_end;
  while (webm_read_elem_st(data, pos, end, &e) == 1) {
    if (e.id == EBML_ID_CLUSTER) {
      size_t cluster_pos = pos;
      size_t cp = e.payload_off;
      size_t ce = webm_cluster_child_end(data, cp, end, e.unknown_size, e.next_off);
      uint64_t cluster_tc = 0u;
      struct webm_elem ce_el;
      while (cp < ce && webm_read_elem_st(data, cp, ce, &ce_el) == 1) {
        if (ce_el.id == EBML_ID_TIMECODE) {
          cluster_tc = webm_read_uint(data + ce_el.payload_off, ce_el.payload_len);
        } else if (ce_el.id == EBML_ID_SIMPLE_BLOCK) {
          struct webm_frame_info fi;
          if (webm_parse_block_payload(data, ce_el.payload_off, ce_el.payload_len,
                                       w->video_track_num, 1, 0, cluster_tc,
                                       w->timecode_scale_ns, w->default_delay_ms,
                                       0, &fi)) {
            if (fi.dts_ms <= target_ms && fi.is_keyframe) {
              best_kf = count;
              best_cluster = cluster_pos;
            }
            if (fi.dts_ms > target_ms) {
              if (out_frame_index) *out_frame_index = best_kf;
              if (out_cluster_offset) *out_cluster_offset = best_cluster;
              return CAPY_VIDEO_OK;
            }
            count++;
          }
        }
        if (ce_el.next_off <= cp) break;
        cp = ce_el.next_off;
      }
      pos = ce;
      continue;
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }
  if (out_frame_index) *out_frame_index = best_kf;
  if (out_cluster_offset) *out_cluster_offset = best_cluster;
  return CAPY_VIDEO_OK;
}

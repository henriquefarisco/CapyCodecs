#include "internal/webm_demux.h"
#include "capy_video.h"

#define EBML_ID_HEADER 0x1A45DFA3u
#define EBML_ID_SEGMENT 0x18538067u
#define EBML_ID_INFO 0x1549A966u
#define EBML_ID_TIMECODE_SCALE 0x2AD7B1u
#define EBML_ID_TRACKS 0x1654AE6Bu
#define EBML_ID_TRACK_ENTRY 0xAEu
#define EBML_ID_TRACK_NUM 0xD7u
#define EBML_ID_TRACK_TYPE 0x83u
#define EBML_ID_CODEC_ID 0x86u
#define EBML_ID_CODEC_PRIVATE 0x63A2u
#define EBML_ID_DEFAULT_DUR 0x23E383u
#define EBML_ID_VIDEO 0xE0u
#define EBML_ID_PIXEL_W 0xB0u
#define EBML_ID_PIXEL_H 0xBAu
#define EBML_ID_CLUSTER 0x1F43B675u
#define EBML_ID_SIMPLE_BLOCK 0xA3u
#define EBML_ID_BLOCK_GROUP 0xA0u
#define EBML_ID_BLOCK 0xA1u

static int webm_read_id(const uint8_t *data, size_t pos, size_t end,
                        uint32_t *out_id, size_t *out_len) {
  uint8_t first, mask = 0x80u;
  size_t len = 1u, i;
  uint32_t id = 0u;
  if (pos >= end) return 0;
  first = data[pos];
  if (first == 0u) return 0;
  while ((first & mask) == 0u && len < 4u) {
    mask >>= 1;
    len++;
  }
  if ((first & mask) == 0u || len > end - pos) return 0;
  for (i = 0u; i < len; ++i) {
    id = (id << 8) | (uint32_t)data[pos + i];
  }
  *out_id = id;
  *out_len = len;
  return 1;
}

static int webm_read_vint(const uint8_t *data, size_t pos, size_t end,
                          uint64_t *out_val, size_t *out_len,
                          int *out_unknown) {
  uint8_t first, mask = 0x80u;
  size_t len = 1u, i;
  uint64_t val, all_ones;
  if (pos >= end) return 0;
  first = data[pos];
  if (first == 0u) return 0;
  while ((first & mask) == 0u && len < 8u) {
    mask >>= 1;
    len++;
  }
  if ((first & mask) == 0u || len > end - pos) return 0;
  val = (uint64_t)(first & (uint8_t)(mask - 1u));
  for (i = 1u; i < len; ++i) {
    val = (val << 8) | (uint64_t)data[pos + i];
  }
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
};

static int webm_read_elem(const uint8_t *data, size_t pos, size_t end,
                          struct webm_elem *e) {
  uint32_t id = 0u;
  uint64_t sz = 0u;
  size_t id_len = 0u, sz_len = 0u, payload_off;
  int unknown = 0;
  if (!webm_read_id(data, pos, end, &id, &id_len)) return 0;
  if (!webm_read_vint(data, pos + id_len, end, &sz, &sz_len, &unknown)) {
    return 0;
  }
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
  return 1;
}

static uint64_t webm_read_uint(const uint8_t *p, size_t len) {
  uint64_t v = 0u;
  size_t i;
  if (len > 8u) len = 8u;
  for (i = 0u; i < len; ++i) v = (v << 8) | (uint64_t)p[i];
  return v;
}

static int webm_str_eq(const uint8_t *p, size_t len, const char *s) {
  size_t i = 0u;
  while (s[i]) {
    if (i >= len || p[i] != (uint8_t)s[i]) return 0;
    i++;
  }
  return i == len;
}

static enum webm_video_codec webm_classify_codec(const uint8_t *p, size_t len) {
  if (webm_str_eq(p, len, "V_MJPEG")) return WEBM_CODEC_MJPEG;
  if (webm_str_eq(p, len, "V_VP8")) return WEBM_CODEC_VP8;
  if (webm_str_eq(p, len, "V_VP9")) return WEBM_CODEC_VP9;
  if (webm_str_eq(p, len, "V_AV1")) return WEBM_CODEC_AV1;
  if (webm_str_eq(p, len, "V_MPEG4/ISO/AVC")) return WEBM_CODEC_H264;
  return WEBM_CODEC_UNSUPPORTED;
}

static void webm_parse_track_entry(const uint8_t *data, size_t off, size_t len,
                                   struct webm_demux *w) {
  size_t pos = off, end = off + len;
  struct webm_elem e;
  uint64_t tnum = 0u, ttype = 0u, def_dur = 0u;
  uint32_t pw = 0u, ph = 0u;
  enum webm_video_codec codec = WEBM_CODEC_NONE;
  size_t cp_off = 0u, cp_len = 0u;

  while (webm_read_elem(data, pos, end, &e)) {
    if (e.id == EBML_ID_TRACK_NUM) {
      tnum = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_TRACK_TYPE) {
      ttype = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_CODEC_ID) {
      codec = webm_classify_codec(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_CODEC_PRIVATE) {
      cp_off = e.payload_off;
      cp_len = e.payload_len;
    } else if (e.id == EBML_ID_DEFAULT_DUR) {
      def_dur = webm_read_uint(data + e.payload_off, e.payload_len);
    } else if (e.id == EBML_ID_VIDEO) {
      size_t vp = e.payload_off, ve = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem(data, vp, ve, &sub)) {
        if (sub.id == EBML_ID_PIXEL_W) {
          pw = (uint32_t)webm_read_uint(data + sub.payload_off, sub.payload_len);
        } else if (sub.id == EBML_ID_PIXEL_H) {
          ph = (uint32_t)webm_read_uint(data + sub.payload_off, sub.payload_len);
        }
        if (sub.next_off <= vp) break;
        vp = sub.next_off;
      }
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }

  if ((ttype == 1u || (ttype == 0u && pw > 0u && ph > 0u)) &&
      w->codec == WEBM_CODEC_NONE) {
    w->codec = (codec != WEBM_CODEC_NONE) ? codec : WEBM_CODEC_UNSUPPORTED;
    w->video_track_num = tnum;
    w->width = pw;
    w->height = ph;
    w->default_duration_ns = def_dur;
    w->codec_private_off = cp_off;
    w->codec_private_len = cp_len;
  }
}

static int webm_parse_block_payload(const uint8_t *data, size_t off, size_t len,
                                    uint64_t want_track, int is_simple,
                                    struct webm_frame_info *out) {
  uint64_t tnum = 0u;
  size_t vlen = 0u, hdr;
  uint8_t flags;
  if (len < 4u) return 0;
  if (!webm_read_vint(data, off, off + len, &tnum, &vlen, 0)) return 0;
  if (want_track != 0u && tnum != want_track) return 0;
  hdr = vlen + 3u; /* track_vint + int16be rel_ts + flags */
  if (hdr >= len) return 0;
  flags = data[off + vlen + 2u];
  if ((flags & 0x06u) != 0u) return 0; /* laced blocks unsupported for video */
  if (out) {
    out->offset = off + hdr;
    out->size = len - hdr;
    out->is_keyframe = is_simple ? ((flags & 0x80u) ? 1 : 0) : 1;
  }
  return 1;
}

static int webm_scan_clusters(const uint8_t *data, const struct webm_demux *w,
                              uint32_t max_frames, int want_frame,
                              uint32_t target_idx, uint32_t *out_count,
                              struct webm_frame_info *out_frame) {
  size_t pos = w->segment_off, end = w->segment_end;
  struct webm_elem e;
  uint32_t count = 0u;
  while (webm_read_elem(data, pos, end, &e)) {
    if (e.id == EBML_ID_CLUSTER) {
      size_t cp = e.payload_off, ce = e.payload_off + e.payload_len;
      struct webm_elem ce_el;
      while (webm_read_elem(data, cp, ce, &ce_el)) {
        if (ce_el.id == EBML_ID_SIMPLE_BLOCK) {
          struct webm_frame_info fi;
          if (webm_parse_block_payload(data, ce_el.payload_off,
                                       ce_el.payload_len, w->video_track_num,
                                       1, &fi)) {
            if (want_frame && count == target_idx) {
              fi.delay_ms = w->default_delay_ms;
              *out_frame = fi;
              return CAPY_VIDEO_OK;
            }
            if (count < max_frames) count++;
          }
        } else if (ce_el.id == EBML_ID_BLOCK_GROUP) {
          size_t gp = ce_el.payload_off, ge = ce_el.payload_off + ce_el.payload_len;
          struct webm_elem be;
          while (webm_read_elem(data, gp, ge, &be)) {
            if (be.id == EBML_ID_BLOCK) {
              struct webm_frame_info fi;
              if (webm_parse_block_payload(data, be.payload_off, be.payload_len,
                                           w->video_track_num, 0, &fi)) {
                if (want_frame && count == target_idx) {
                  fi.delay_ms = w->default_delay_ms;
                  *out_frame = fi;
                  return CAPY_VIDEO_OK;
                }
                if (count < max_frames) count++;
              }
            }
            if (be.next_off <= gp) break;
            gp = be.next_off;
          }
        }
        if (ce_el.next_off <= cp) break;
        cp = ce_el.next_off;
      }
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }
  if (out_count) *out_count = count;
  return want_frame ? CAPY_VIDEO_ERR_EOF : CAPY_VIDEO_OK;
}

int webm_detect_memory(const uint8_t *data, size_t size) {
  struct webm_elem hdr;
  if (!data || size < 12u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (data[0] != 0x1Au || data[1] != 0x45u || data[2] != 0xDFu ||
      data[3] != 0xA3u) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  if (!webm_read_elem(data, 0u, size, &hdr) || hdr.id != EBML_ID_HEADER) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  return CAPY_VIDEO_OK;
}

int webm_parse_memory(const uint8_t *data, size_t size, uint32_t max_frames,
                      struct webm_demux *out) {
  struct webm_elem hdr, seg, e;
  size_t pos;
  if (!data || !out || size < 12u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  out->codec = WEBM_CODEC_NONE;
  out->video_track_num = 0u;
  out->width = 0u;
  out->height = 0u;
  out->timecode_scale_ns = 1000000u;
  out->default_duration_ns = 0u;
  out->frame_count = 0u;
  out->fps_num = 25u;
  out->fps_den = 1u;
  out->default_delay_ms = 40u;
  out->codec_private_off = 0u;
  out->codec_private_len = 0u;
  out->segment_off = 0u;
  out->segment_end = 0u;

  if (!webm_read_elem(data, 0u, size, &hdr) || hdr.id != EBML_ID_HEADER) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  pos = hdr.next_off;
  while (webm_read_elem(data, pos, size, &seg)) {
    if (seg.id == EBML_ID_SEGMENT) {
      out->segment_off = seg.payload_off;
      out->segment_end = seg.payload_off + seg.payload_len;
      break;
    }
    if (seg.next_off <= pos) break;
    pos = seg.next_off;
  }
  if (out->segment_end <= out->segment_off) return CAPY_VIDEO_ERR_CORRUPT_DATA;

  pos = out->segment_off;
  while (webm_read_elem(data, pos, out->segment_end, &e)) {
    if (e.id == EBML_ID_INFO) {
      size_t ip = e.payload_off, ie = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem(data, ip, ie, &sub)) {
        if (sub.id == EBML_ID_TIMECODE_SCALE) {
          uint64_t ts = webm_read_uint(data + sub.payload_off, sub.payload_len);
          if (ts > 0u) out->timecode_scale_ns = ts;
        }
        if (sub.next_off <= ip) break;
        ip = sub.next_off;
      }
    } else if (e.id == EBML_ID_TRACKS) {
      size_t tp = e.payload_off, te = e.payload_off + e.payload_len;
      struct webm_elem sub;
      while (webm_read_elem(data, tp, te, &sub)) {
        if (sub.id == EBML_ID_TRACK_ENTRY) {
          webm_parse_track_entry(data, sub.payload_off, sub.payload_len, out);
        }
        if (sub.next_off <= tp) break;
        tp = sub.next_off;
      }
    }
    if (e.next_off <= pos) break;
    pos = e.next_off;
  }

  if (out->codec == WEBM_CODEC_NONE || out->width == 0u || out->height == 0u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  if (out->default_duration_ns >= 1000000u) {
    uint64_t ms = out->default_duration_ns / 1000000u;
    if (ms > 60000u) ms = 60000u;
    out->default_delay_ms = (uint32_t)ms;
    out->fps_num = (uint32_t)(1000000000ULL / out->default_duration_ns);
    if (out->fps_num == 0u) out->fps_num = 1u;
    out->fps_den = 1u;
  }
  (void)webm_scan_clusters(data, out, max_frames, 0, 0u, &out->frame_count, 0);
  return CAPY_VIDEO_OK;
}

int webm_get_frame(const uint8_t *data, size_t size, const struct webm_demux *w,
                   uint32_t frame_index, struct webm_frame_info *out) {
  (void)size;
  if (!data || !w || !out) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  return webm_scan_clusters(data, w, frame_index + 1u, 1, frame_index, 0, out);
}

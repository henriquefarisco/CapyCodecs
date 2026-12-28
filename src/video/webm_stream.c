#include "internal/webm_demux.h"
#include "capy_video.h"

#define WS_ID_HEADER 0x1A45DFA3u
#define WS_ID_SEGMENT 0x18538067u
#define WS_ID_SEEK_HEAD 0x114D9B74u
#define WS_ID_INFO 0x1549A966u
#define WS_ID_TIMECODE_SCALE 0x2AD7B1u
#define WS_ID_DURATION 0x4489u
#define WS_ID_TRACKS 0x1654AE6Bu
#define WS_ID_CLUSTER 0x1F43B675u
#define WS_ID_TIMECODE 0xE7u
#define WS_ID_SIMPLE_BLOCK 0xA3u
#define WS_ID_BLOCK_GROUP 0xA0u
#define WS_ID_BLOCK 0xA1u
#define WS_ID_BLOCK_DURATION 0x9Bu
#define WS_ID_REF_BLOCK 0xFBu
#define WS_ID_CUES 0x1C53BB6Bu
#define WS_ID_CUE_POINT 0xBBu
#define WS_ID_CUE_TIME 0xB3u
#define WS_ID_CUE_TRACK_POS 0xB7u
#define WS_ID_CUE_CLUSTER_POS 0xF1u
#define WS_ID_TAGS 0x1254C367u
#define WS_ID_CHAPTERS 0x1043A770u
#define WS_ID_ATTACHMENTS 0x1941A469u

static void ws_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

static int ws_fail(struct webm_stream *s, int err, int status) {
  if (s) s->last_status = status;
  return err;
}

static int ws_is_seg_child(uint32_t id) {
  return id == WS_ID_SEEK_HEAD || id == WS_ID_INFO || id == WS_ID_TRACKS ||
         id == WS_ID_CLUSTER || id == WS_ID_CUES || id == WS_ID_TAGS ||
         id == WS_ID_CHAPTERS || id == WS_ID_ATTACHMENTS;
}

static int ws_read_id(const uint8_t *d, size_t pos, size_t end,
                      uint32_t *out_id, size_t *out_len) {
  uint8_t first, mask = 0x80u;
  size_t len = 1u;
  uint32_t id = 0u;
  if (pos >= end) return 0;
  first = d[pos];
  if (first == 0u) return -1;
  while ((first & mask) == 0u && len < 4u) { mask >>= 1; len++; }
  if ((first & mask) == 0u) return -1;
  if (len > end - pos) return 0;
  for (size_t i = 0u; i < len; ++i) id = (id << 8) | (uint32_t)d[pos + i];
  *out_id = id;
  *out_len = len;
  return 1;
}

static int ws_read_vint(const uint8_t *d, size_t pos, size_t end,
                        uint64_t *out_val, size_t *out_len, int *out_unknown) {
  uint8_t first, mask = 0x80u;
  size_t len = 1u;
  uint64_t val, all_ones;
  if (pos >= end) return 0;
  first = d[pos];
  if (first == 0u) return -1;
  while ((first & mask) == 0u && len < 8u) { mask >>= 1; len++; }
  if ((first & mask) == 0u) return -1;
  if (len > end - pos) return 0;
  val = (uint64_t)(first & (uint8_t)(mask - 1u));
  for (size_t i = 1u; i < len; ++i) val = (val << 8) | (uint64_t)d[pos + i];
  all_ones = ((uint64_t)1u << (len * 7u)) - 1u;
  if (out_unknown) *out_unknown = (val == all_ones) ? 1 : 0;
  *out_val = val;
  *out_len = len;
  return 1;
}

struct ws_elem {
  uint32_t id;
  size_t hdr_len;
  size_t payload_off;
  uint64_t payload_size;
  int unknown;
};

/* Returns 1 = header+payload present, 0 = need more data, -1 = invalid, -2 = quota. */
static int ws_read_elem(const uint8_t *d, size_t pos, size_t end,
                        uint32_t max_bytes, struct ws_elem *out) {
  uint32_t id = 0u;
  uint64_t sz = 0u;
  size_t id_len = 0u, sz_len = 0u;
  int unknown = 0, rc;
  rc = ws_read_id(d, pos, end, &id, &id_len);
  if (rc <= 0) return rc;
  rc = ws_read_vint(d, pos + id_len, end, &sz, &sz_len, &unknown);
  if (rc <= 0) return rc;
  out->id = id;
  out->hdr_len = id_len + sz_len;
  out->payload_off = pos + out->hdr_len;
  out->payload_size = sz;
  out->unknown = unknown;
  if (!unknown && max_bytes > 0u && sz > (uint64_t)max_bytes) return -2;
  if (!unknown && sz > (uint64_t)(end - out->payload_off)) return 0;
  return 1;
}

static uint64_t ws_read_uint(const uint8_t *p, size_t len) {
  uint64_t v = 0u;
  if (len > 8u) len = 8u;
  for (size_t i = 0u; i < len; ++i) v = (v << 8) | (uint64_t)p[i];
  return v;
}

static void ws_scale_ms(uint64_t tc, int16_t rel, uint64_t scale_ns,
                        uint64_t *out_dts, int64_t *out_pts) {
  int neg = 0;
  uint64_t abs_tc;
  if (rel >= 0) {
    abs_tc = tc <= UINT64_MAX - (uint64_t)rel ? tc + (uint64_t)rel : UINT64_MAX;
  } else {
    uint64_t mag = (uint64_t)(-(int32_t)rel);
    if (tc >= mag) abs_tc = tc - mag;
    else { abs_tc = mag - tc; neg = 1; }
  }
  uint64_t ms = abs_tc;
  if (scale_ns == 0u) scale_ns = 1000000u;
  if (scale_ns != 1000000u) {
    uint64_t q = abs_tc / 1000000u, r = abs_tc % 1000000u;
    uint64_t p1 = q <= UINT64_MAX / scale_ns ? q * scale_ns : UINT64_MAX;
    uint64_t p2 = (r * (scale_ns / 1000u)) / 1000u;
    uint64_t p3 = (r * (scale_ns % 1000u)) / 1000000u;
    ms = p1 <= UINT64_MAX - p2 ? p1 + p2 : UINT64_MAX;
    ms = ms <= UINT64_MAX - p3 ? ms + p3 : UINT64_MAX;
  }
  if (ms > (uint64_t)INT64_MAX) ms = (uint64_t)INT64_MAX;
  if (out_dts) *out_dts = neg ? 0u : ms;
  if (out_pts) *out_pts = neg ? -(int64_t)ms : (int64_t)ms;
}

static void ws_parse_cues(struct webm_stream *s, const uint8_t *d,
                          size_t off, size_t len) {
  size_t pos = off, end = off + len;
  struct ws_elem e;
  s->cue_count = 0u;
  while (pos < end && s->cue_count < WEBM_STREAM_MAX_CUES) {
    if (ws_read_elem(d, pos, end, 0u, &e) != 1) break;
    if (e.id == WS_ID_CUE_POINT) {
      size_t cp = e.payload_off, ce = e.payload_off + (size_t)e.payload_size;
      uint64_t ctime = 0u, cpos = 0u;
      int has_time = 0, has_pos = 0;
      struct ws_elem sub;
      while (cp < ce && ws_read_elem(d, cp, ce, 0u, &sub) == 1) {
        if (sub.id == WS_ID_CUE_TIME) {
          ctime = ws_read_uint(d + sub.payload_off, (size_t)sub.payload_size);
          has_time = 1;
        } else if (sub.id == WS_ID_CUE_TRACK_POS) {
          size_t tp = sub.payload_off, te = sub.payload_off + (size_t)sub.payload_size;
          struct ws_elem tsub;
          while (tp < te && ws_read_elem(d, tp, te, 0u, &tsub) == 1) {
            if (tsub.id == WS_ID_CUE_CLUSTER_POS) {
              cpos = ws_read_uint(d + tsub.payload_off, (size_t)tsub.payload_size);
              has_pos = 1;
            }
            if (tsub.payload_off + (size_t)tsub.payload_size <= tp) break;
            tp = tsub.payload_off + (size_t)tsub.payload_size;
          }
        }
        if (sub.payload_off + (size_t)sub.payload_size <= cp) break;
        cp = sub.payload_off + (size_t)sub.payload_size;
      }
      if (has_time && has_pos && s->segment_data_offset <= UINT64_MAX - cpos) {
        uint64_t pts_ms = 0u;
        ws_scale_ms(ctime, 0, s->info.timecode_scale_ns, &pts_ms, 0);
        s->cues[s->cue_count].pts_ms = pts_ms;
        s->cues[s->cue_count].cluster_file_offset = s->segment_data_offset + cpos;
        s->cue_count++;
      }
    }
    if (e.payload_off + (size_t)e.payload_size <= pos) break;
    pos = e.payload_off + (size_t)e.payload_size;
  }
}

void webm_stream_init(struct webm_stream *s) {
  if (!s) return;
  ws_zero(s, sizeof(*s));
  s->info.timecode_scale_ns = 1000000u;
  s->info.fps_num = 25u;
  s->info.fps_den = 1u;
  s->info.default_delay_ms = 40u;
  s->max_element_bytes = WEBM_STREAM_DEFAULT_MAX_ELEMENT_BYTES;
  s->max_frames = WEBM_STREAM_DEFAULT_MAX_FRAMES;
  s->last_status = CAPY_VIDEO_STREAM_OK;
}

void webm_stream_set_eof(struct webm_stream *s, int at_eof) {
  if (s) s->at_eof = at_eof ? 1 : 0;
}

void webm_stream_set_total_size(struct webm_stream *s, uint64_t total_size) {
  if (s) s->total_file_size = total_size;
}

void webm_stream_set_limits(struct webm_stream *s, uint32_t max_element_bytes,
                            uint32_t max_frames) {
  if (!s) return;
  if (max_element_bytes > 0u) s->max_element_bytes = max_element_bytes;
  if (max_frames > 0u) s->max_frames = max_frames;
}

int webm_stream_status(const struct webm_stream *s) {
  if (!s) return CAPY_VIDEO_STREAM_INVALID;
  return s->last_status;
}

int webm_stream_feed_window(struct webm_stream *s, const uint8_t *win_data,
                            size_t win_len, uint64_t win_file_offset) {
  if (!s || (!win_data && win_len > 0u) || win_file_offset > UINT64_MAX - win_len)
    return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (win_len == 0u) {
    if (s->header_ready && s->at_eof)
      return ws_fail(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
    s->need_file_offset = win_file_offset;
    return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                   s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
  }
  if (!s->header_ready) {
    struct ws_elem hdr, seg, e;
    size_t pos;
    int rc;
    if (win_file_offset != 0u)
      return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
    rc = ws_read_elem(win_data, 0u, win_len, s->max_element_bytes, &hdr);
    if (rc == -2) return ws_fail(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
    if (rc < 0 || (rc == 1 && hdr.id != WS_ID_HEADER))
      return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
    if (rc == 0 || hdr.unknown) {
      s->need_file_offset = 0u;
      return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                     s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
    }
    pos = hdr.payload_off + (size_t)hdr.payload_size;
    while (pos < win_len) {
      rc = ws_read_elem(win_data, pos, win_len, 0u, &seg);
      if (rc < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (rc == 0) {
        /* Segment header may be readable even before full Segment payload arrives. */
        uint32_t sid = 0u;
        uint64_t ssz = 0u;
        size_t idl = 0u, szl = 0u;
        int unk = 0;
        if (ws_read_id(win_data, pos, win_len, &sid, &idl) == 1 && sid == WS_ID_SEGMENT &&
            ws_read_vint(win_data, pos + idl, win_len, &ssz, &szl, &unk) == 1) {
          s->segment_data_offset = (uint64_t)(pos + idl + szl);
          s->segment_unknown_size = unk;
          s->segment_end_offset = (!unk && s->segment_data_offset <= UINT64_MAX - ssz)
                                      ? s->segment_data_offset + ssz : UINT64_MAX;
          pos = (size_t)s->segment_data_offset;
          break;
        }
        s->need_file_offset = (uint64_t)pos;
        return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                       s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
      }
      if (seg.id == WS_ID_SEGMENT) {
        s->segment_data_offset = (uint64_t)seg.payload_off;
        s->segment_unknown_size = seg.unknown;
        s->segment_end_offset = (!seg.unknown && s->segment_data_offset <= UINT64_MAX - seg.payload_size)
                                    ? s->segment_data_offset + seg.payload_size : UINT64_MAX;
        pos = seg.payload_off;
        break;
      }
      if (seg.payload_off + (size_t)seg.payload_size <= pos)
        return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      pos = seg.payload_off + (size_t)seg.payload_size;
    }
    if (s->segment_data_offset == 0u) {
      s->need_file_offset = (uint64_t)pos;
      return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                     s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
    }
    /* Scan Info/Tracks (and optional Cues) up to the first Cluster. */
    int saw_tracks = 0;
    while (pos < win_len) {
      uint32_t peek_id = 0u;
      size_t peek_idl = 0u;
      int prc = ws_read_id(win_data, pos, win_len, &peek_id, &peek_idl);
      if (prc < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (prc == 0) {
        s->need_file_offset = (uint64_t)pos;
        return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                       s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
      }
      if (peek_id == WS_ID_CLUSTER) {
        s->first_cluster_offset = (uint64_t)pos;
        break;
      }
      rc = ws_read_elem(win_data, pos, win_len, s->max_element_bytes, &e);
      if (rc == -2) return ws_fail(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
      if (rc < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (rc == 0) {
        s->need_file_offset = (uint64_t)pos;
        return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                       s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
      }
      if (e.id == WS_ID_TRACKS) saw_tracks = 1;
      else if (e.id == WS_ID_CUES) ws_parse_cues(s, win_data, e.payload_off, (size_t)e.payload_size);
      if (e.payload_off + (size_t)e.payload_size <= pos)
        return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      pos = e.payload_off + (size_t)e.payload_size;
    }
    if (!saw_tracks) {
      s->need_file_offset = (uint64_t)pos;
      return ws_fail(s, s->at_eof ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_ERR_TRUNCATED_DATA,
                     s->at_eof ? CAPY_VIDEO_STREAM_INVALID : CAPY_VIDEO_STREAM_NEED_DATA);
    }
    rc = webm_parse_header_prefix(win_data, win_len, &s->info);
    if (rc != CAPY_VIDEO_OK) {
      int st = (rc == CAPY_VIDEO_ERR_TRUNCATED_DATA) ? CAPY_VIDEO_STREAM_NEED_DATA
               : (rc == CAPY_VIDEO_ERR_RESOURCE_LIMIT) ? CAPY_VIDEO_STREAM_QUOTA
               : CAPY_VIDEO_STREAM_INVALID;
      return ws_fail(s, rc, st);
    }
    if (s->info.cues_len > 0u && s->cue_count == 0u &&
        s->info.cues_off <= win_len && s->info.cues_len <= win_len - s->info.cues_off) {
      ws_parse_cues(s, win_data, s->info.cues_off, s->info.cues_len);
    }
    s->has_video = (s->info.codec != WEBM_CODEC_NONE && s->info.width > 0u && s->info.height > 0u);
    s->has_audio = s->info.has_audio;
    if (s->first_cluster_offset == 0u) s->first_cluster_offset = (uint64_t)pos;
    s->v_cur.next_elem_offset = s->first_cluster_offset;
    s->a_cur.next_elem_offset = s->first_cluster_offset;
    s->parse_file_offset = s->first_cluster_offset;
    s->header_ready = 1;
  }
  s->last_status = CAPY_VIDEO_STREAM_OK;
  return CAPY_VIDEO_OK;
}

static int ws_next_track(struct webm_stream *s, const uint8_t *win,
                         size_t win_len, uint64_t win_off,
                         struct webm_stream_cursor *cur, uint64_t want_track,
                         int allow_lacing, struct webm_stream_sample *out) {
  if (!s || !win || !out || !s->header_ready)
    return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (win_off > UINT64_MAX - win_len)
    return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);

  for (;;) {
    if (cur->frames_emitted >= s->max_frames)
      return ws_fail(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
    uint64_t abs_pos = cur->next_elem_offset;
    if (s->segment_end_offset != UINT64_MAX && abs_pos >= s->segment_end_offset)
      return ws_fail(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
    if (abs_pos < win_off || abs_pos >= win_off + (uint64_t)win_len) {
      if (s->at_eof || (s->total_file_size > 0u && abs_pos >= s->total_file_size))
        return ws_fail(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
      s->need_file_offset = abs_pos;
      return ws_fail(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    size_t pos = (size_t)(abs_pos - win_off);
    if (cur->in_cluster && !cur->cluster_unknown_size && abs_pos >= cur->cluster_end_offset) {
      cur->in_cluster = 0;
      continue;
    }
    /* Inside an unknown-size Cluster, check if the next ID starts a new Segment child. */
    if (cur->in_cluster && cur->cluster_unknown_size) {
      uint32_t peek_id = 0u;
      size_t peek_len = 0u;
      int prc = ws_read_id(win, pos, win_len, &peek_id, &peek_len);
      if (prc < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (prc == 0) {
        if (s->at_eof) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
        s->need_file_offset = abs_pos;
        return ws_fail(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
      }
      if (ws_is_seg_child(peek_id)) { cur->in_cluster = 0; continue; }
    }

    if (!cur->in_cluster) {
      uint32_t cid = 0u;
      uint64_t csz = 0u;
      size_t idl = 0u, szl = 0u;
      int unk = 0;
      int r1 = ws_read_id(win, pos, win_len, &cid, &idl);
      if (r1 < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (r1 == 0) {
        if (s->at_eof) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
        s->need_file_offset = abs_pos;
        return ws_fail(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
      }
      int r2 = ws_read_vint(win, pos + idl, win_len, &csz, &szl, &unk);
      if (r2 < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (r2 == 0) {
        if (s->at_eof) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
        s->need_file_offset = abs_pos;
        return ws_fail(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
      }
      if (cid == WS_ID_CLUSTER) {
        cur->in_cluster = 1;
        cur->cluster_unknown_size = unk;
        cur->cluster_file_offset = abs_pos;
        cur->cluster_end_offset = (!unk && abs_pos + idl + szl <= UINT64_MAX - csz)
                                      ? abs_pos + idl + szl + csz : UINT64_MAX;
        cur->cluster_tc = 0u;
        cur->have_cluster_tc = 0;
        cur->next_elem_offset = abs_pos + idl + szl;
        continue;
      }
      if (!unk && csz > (uint64_t)s->max_element_bytes)
        return ws_fail(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
      if (unk || abs_pos + idl + szl > UINT64_MAX - csz)
        return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (cid == WS_ID_CUES && csz <= (uint64_t)(win_len - (pos + idl + szl)))
        ws_parse_cues(s, win, pos + idl + szl, (size_t)csz);
      cur->next_elem_offset = abs_pos + idl + szl + csz;
      continue;
    }

    size_t limit = win_len;
    if (!cur->cluster_unknown_size && cur->cluster_end_offset < win_off + (uint64_t)win_len)
      limit = (size_t)(cur->cluster_end_offset - win_off);
    struct ws_elem el;
    int rc = ws_read_elem(win, pos, limit, s->max_element_bytes, &el);
    if (rc == -2) return ws_fail(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
    if (rc < 0) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
    if (rc == 0) {
      if (s->at_eof) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      s->need_file_offset = abs_pos;
      return ws_fail(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    if (el.unknown) return ws_fail(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
    uint64_t next_off = abs_pos + el.hdr_len + el.payload_size;
    if (el.id == WS_ID_TIMECODE) {
      cur->cluster_tc = ws_read_uint(win + el.payload_off, (size_t)el.payload_size);
      cur->have_cluster_tc = 1;
      cur->next_elem_offset = next_off;
      continue;
    }
    if (el.id == WS_ID_SIMPLE_BLOCK || el.id == WS_ID_BLOCK_GROUP) {
      size_t blk_off = el.payload_off, blk_len = (size_t)el.payload_size;
      int is_simple = (el.id == WS_ID_SIMPLE_BLOCK), is_key = 1, have_blk = is_simple;
      uint32_t dms = s->info.default_delay_ms;
      if (!is_simple) {
        size_t gp = el.payload_off, ge = el.payload_off + (size_t)el.payload_size;
        struct ws_elem be;
        have_blk = 0;
        while (gp < ge && ws_read_elem(win, gp, ge, 0u, &be) == 1) {
          if (be.id == WS_ID_BLOCK) { blk_off = be.payload_off; blk_len = (size_t)be.payload_size; have_blk = 1; }
          else if (be.id == WS_ID_REF_BLOCK) is_key = 0;
          else if (be.id == WS_ID_BLOCK_DURATION) {
            uint64_t raw_d = ws_read_uint(win + be.payload_off, (size_t)be.payload_size), tmp_ms = 0u;
            ws_scale_ms(raw_d, 0, s->info.timecode_scale_ns, &tmp_ms, 0);
            if (tmp_ms > 0u && tmp_ms <= 60000u) dms = (uint32_t)tmp_ms;
          }
          if (be.payload_off + (size_t)be.payload_size <= gp) break;
          gp = be.payload_off + (size_t)be.payload_size;
        }
      }
      if (have_blk && blk_len >= 4u) {
        uint64_t tnum = 0u;
        size_t vlen = 0u;
        if (ws_read_vint(win, blk_off, blk_off + blk_len, &tnum, &vlen, 0) == 1 &&
            (want_track == 0u || tnum == want_track) && vlen + 3u < blk_len) {
          uint8_t flags = win[blk_off + vlen + 2u];
          if (!allow_lacing && (flags & 0x06u) != 0u)
            return ws_fail(s, CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT, CAPY_VIDEO_STREAM_INVALID);
          int16_t rel = (int16_t)(((uint16_t)win[blk_off + vlen] << 8) |
                                  (uint16_t)win[blk_off + vlen + 1u]);
          out->file_offset = win_off + (uint64_t)(blk_off + vlen + 3u);
          out->size = (uint32_t)(blk_len - (vlen + 3u));
          out->duration_ms = dms;
          out->is_keyframe = is_simple ? ((flags & 0x80u) ? 1 : 0) : is_key;
          out->discardable = (flags & 0x01u) ? 1 : 0;
          ws_scale_ms(cur->cluster_tc, rel, s->info.timecode_scale_ns,
                      &out->dts_ms, &out->pts_ms);
          cur->next_elem_offset = next_off;
          cur->frames_emitted++;
          s->parse_file_offset = next_off;
          s->last_status = CAPY_VIDEO_STREAM_OK;
          return CAPY_VIDEO_OK;
        }
      }
    }
    cur->next_elem_offset = next_off;
  }
}

int webm_stream_next_video(struct webm_stream *s, const uint8_t *win_data,
                           size_t win_len, uint64_t win_file_offset,
                           struct webm_stream_sample *out) {
  if (!s || !s->has_video)
    return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  return ws_next_track(s, win_data, win_len, win_file_offset,
                       &s->v_cur, s->info.video_track_num, 0, out);
}

int webm_stream_next_audio(struct webm_stream *s, const uint8_t *win_data,
                           size_t win_len, uint64_t win_file_offset,
                           struct webm_stream_sample *out) {
  if (!s || !s->has_audio)
    return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  return ws_next_track(s, win_data, win_len, win_file_offset,
                       &s->a_cur, s->info.audio_track_num, 1, out);
}

int webm_stream_seek_ms(struct webm_stream *s, uint64_t target_ms,
                        uint64_t *out_file_offset) {
  uint64_t seek_off;
  if (!s || !s->header_ready || !out_file_offset)
    return ws_fail(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  seek_off = s->first_cluster_offset;
  for (uint32_t i = 0u; i < s->cue_count; ++i) {
    if (s->cues[i].pts_ms <= target_ms) seek_off = s->cues[i].cluster_file_offset;
    else break;
  }
  ws_zero(&s->v_cur, sizeof(s->v_cur));
  ws_zero(&s->a_cur, sizeof(s->a_cur));
  s->v_cur.next_elem_offset = seek_off;
  s->a_cur.next_elem_offset = seek_off;
  s->parse_file_offset = seek_off;
  s->need_file_offset = seek_off;
  s->at_eof = 0;
  *out_file_offset = seek_off;
  s->last_status = CAPY_VIDEO_STREAM_OK;
  return CAPY_VIDEO_OK;
}

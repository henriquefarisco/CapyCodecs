#include "internal/mp4_internal.h"

static void mp4_zero_bytes(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

/* Memory-backed readers retain only the requested sample. The streaming
 * reader caches a complete fragment or leaves its cursors unchanged. */
struct mp4_fragment_result {
  struct mp4_stream_sample *cache;
  uint32_t limit, count, target, last_kf;
  struct mp4_stream_sample selected;
};

static int mp4_parse_moof_box(const uint8_t *buf, uint64_t buf_file_off,
                              const struct mp4_box *moof, const struct mp4_demux *m,
                              struct mp4_fragment_result *result) {
  size_t mpos = moof->payload_off, mend = moof->next_off;
  struct mp4_box mb;
  uint32_t ts = m->timescale ? m->timescale : 1000u;
  while (mpos < mend) {
    if (!mp4_read_box_internal(buf, mpos, mend, &mb)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (mp4_eq4(mb.type, "traf")) {
      size_t tpos = mb.payload_off, tend = mb.next_off;
      struct mp4_box tb;
      uint64_t base_off = buf_file_off + moof->box_off;
      uint64_t cur_off = base_off, dts_ts = 0u;
      uint32_t def_dur = m->trex_default_dur;
      uint32_t def_sz = m->trex_default_size;
      uint32_t def_fl = m->trex_default_flags;
      int have_tfhd = 0;
      while (tpos < tend) {
        if (!mp4_read_box_internal(buf, tpos, tend, &tb)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
        if (mp4_eq4(tb.type, "tfhd")) {
          if (have_tfhd || tb.payload_len < 8u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
          uint32_t fl = mp4_u32be(buf + tb.payload_off) & 0x00FFFFFFu;
          uint32_t tid = mp4_u32be(buf + tb.payload_off + 4u);
          size_t p = 8u;
          if (m->track_id != 0u && tid != m->track_id) break;
          have_tfhd = 1;
          if (fl & 0x000001u) {
            if (tb.payload_len - p < 8u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            base_off = mp4_u64be(buf + tb.payload_off + p);
            p += 8u;
          }
          cur_off = base_off;
          if (fl & 0x000002u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            p += 4u;
          }
          if (fl & 0x000008u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            def_dur = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          if (fl & 0x000010u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            def_sz = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          if (fl & 0x000020u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            def_fl = mp4_u32be(buf + tb.payload_off + p);
          }
        } else if (mp4_eq4(tb.type, "tfdt")) {
          if (tb.payload_len < 8u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
          uint8_t ver = buf[tb.payload_off];
          if (ver > 1u || (ver == 1u && tb.payload_len < 12u))
            return CAPY_VIDEO_ERR_CORRUPT_DATA;
          dts_ts = ver ? mp4_u64be(buf + tb.payload_off + 4u)
                       : mp4_u32be(buf + tb.payload_off + 4u);
        } else if (mp4_eq4(tb.type, "trun")) {
          if (!have_tfhd || tb.payload_len < 8u || buf[tb.payload_off] > 1u)
            return CAPY_VIDEO_ERR_CORRUPT_DATA;
          uint32_t fl = mp4_u32be(buf + tb.payload_off) & 0x00FFFFFFu;
          uint32_t scnt = mp4_u32be(buf + tb.payload_off + 4u);
          size_t p = 8u;
          uint32_t first_fl = def_fl;
          /* Offsets are relative to the base, absent offsets continue the run. */
          if (fl & 0x000001u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            int64_t delta = (int32_t)mp4_u32be(buf + tb.payload_off + p);
            if ((delta < 0 && base_off < (uint64_t)-delta) ||
                (delta > 0 && base_off > UINT64_MAX - (uint64_t)delta))
              return CAPY_VIDEO_ERR_CORRUPT_DATA;
            cur_off = delta < 0 ? base_off - (uint64_t)-delta : base_off + (uint64_t)delta;
            p += 4u;
          }
          if (fl & 0x000004u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            first_fl = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          unsigned fields = !!(fl & 0x100u) + !!(fl & 0x200u) +
                            !!(fl & 0x400u) + !!(fl & 0x800u);
          if (fields && scnt > (tb.payload_len - p) / (4u * fields))
            return CAPY_VIDEO_ERR_CORRUPT_DATA;
          if (result->cache && scnt > result->limit - result->count)
            return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
          for (uint32_t si = 0u; si < scnt && result->count < result->limit; ++si) {
            uint32_t sdur = def_dur, ssz = def_sz;
            uint32_t sfl = si == 0u ? first_fl : def_fl;
            int64_t cto = 0;
            if (fl & 0x000100u) {
              sdur = mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (fl & 0x000200u) {
              ssz = mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (fl & 0x000400u) {
              sfl = mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (fl & 0x000800u) {
              cto = mp4_u32be(buf + tb.payload_off + p);
              if (buf[tb.payload_off] == 1u) cto = (int32_t)cto;
              p += 4u;
            }
            if (ssz == 0u || cur_off > UINT64_MAX - ssz || dts_ts > UINT64_MAX - sdur)
              return CAPY_VIDEO_ERR_CORRUPT_DATA;
            int keyframe = !(sfl & 0x00010000u);
            if (keyframe && result->count <= result->target) result->last_kf = result->count;
            if (result->cache || result->count == result->target) {
              struct mp4_stream_sample *out = result->cache
                  ? &result->cache[result->count] : &result->selected;
              out->file_offset = cur_off;
              out->size = ssz;
              out->duration_ms = mp4_ts_to_ms_internal(sdur, ts, m->default_delay_ms);
              out->is_keyframe = keyframe;
              if (!mp4_timestamps_internal(m, dts_ts, cto, &out->dts_ms, &out->pts_ms))
                return CAPY_VIDEO_ERR_CORRUPT_DATA;
            }
            result->count++;
            cur_off += ssz;
            dts_ts += sdur;
          }
        }
        tpos = tb.next_off;
      }
    }
    mpos = mb.next_off;
  }
  return CAPY_VIDEO_OK;
}

int mp4_walk_fragments_internal(const uint8_t *data, size_t size,
                                const struct mp4_demux *m, uint32_t max_frames,
                                int want_sample, uint32_t target_frag_idx,
                                uint32_t *out_frag_count,
                                struct mp4_sample_info *out_sample,
                                uint32_t *out_last_kf) {
  size_t pos = 0u;
  struct mp4_box top;
  struct mp4_fragment_result r = {.limit = max_frames, .target = target_frag_idx};
  while (r.count < max_frames && mp4_read_box_internal(data, pos, size, &top)) {
    if (mp4_eq4(top.type, "moof")) {
      int rc = mp4_parse_moof_box(data, 0u, &top, m, &r);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (want_sample && r.count > target_frag_idx) {
        if (r.selected.file_offset > size || r.selected.size > size - r.selected.file_offset)
          return CAPY_VIDEO_ERR_TRUNCATED_DATA;
        out_sample->offset = (size_t)r.selected.file_offset;
        out_sample->size = r.selected.size;
        out_sample->duration_ms = r.selected.duration_ms;
        out_sample->is_keyframe = r.selected.is_keyframe;
        out_sample->dts_ms = r.selected.dts_ms;
        out_sample->pts_ms = r.selected.pts_ms;
        return CAPY_VIDEO_OK;
      }
    }
    pos = top.next_off;
  }
  if (out_frag_count) *out_frag_count = r.count;
  if (out_last_kf) *out_last_kf = r.last_kf;
  return want_sample ? CAPY_VIDEO_ERR_EOF : CAPY_VIDEO_OK;
}

static void mp4_parse_sidx(const uint8_t *buf, size_t off, size_t len,
                           size_t box_end_file_off, struct mp4_stream *s) {
  uint8_t ver;
  uint32_t ts, cnt;
  uint64_t ear_pts, first_off;
  size_t p;
  if (len < 28u) return;
  ver = buf[off];
  ts = mp4_u32be(buf + off + 8u);
  if (ts == 0u) ts = 1000u;
  if (ver == 0u) {
    ear_pts = (uint64_t)mp4_u32be(buf + off + 12u);
    first_off = (uint64_t)mp4_u32be(buf + off + 16u);
    p = off + 20u;
  } else {
    if (len < 36u) return;
    ear_pts = mp4_u64be(buf + off + 12u);
    first_off = mp4_u64be(buf + off + 20u);
    p = off + 28u;
  }
  if (off + len - p < 4u) return;
  cnt = mp4_u16be(buf + p + 2u);
  p += 4u;
  s->sidx_timescale = ts;
  s->sidx_base_offset = box_end_file_off + first_off;
  s->sidx_count = 0u;
  {
    uint64_t cur_off = s->sidx_base_offset, cur_pts = ear_pts;
    for (uint32_t i = 0u; i < cnt && i < 32u && off + len - p >= 12u; ++i) {
      uint32_t ref_sz = mp4_u32be(buf + p) & 0x7FFFFFFFu;
      uint32_t sub_dur = mp4_u32be(buf + p + 4u);
      s->sidx_offsets[s->sidx_count] = cur_off;
      s->sidx_pts_ms[s->sidx_count] = (cur_pts * 1000u) / (uint64_t)ts;
      s->sidx_count++;
      cur_off += ref_sz;
      cur_pts += sub_dur;
      p += 12u;
    }
  }
}

void mp4_stream_init(struct mp4_stream *s) {
  if (!s) return;
  mp4_zero_bytes(s, sizeof(*s));
  mp4_reset_internal(&s->video);
}

int mp4_stream_feed_window(struct mp4_stream *s, const uint8_t *win_data,
                           size_t win_len, uint64_t win_file_offset) {
  size_t pos = 0u;
  struct mp4_box top;
  if (!s || !win_data || win_len < 8u || win_file_offset > UINT64_MAX - win_len) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;

  if (!s->header_ready) {
    size_t mvex_off = 0u, mvex_len = 0u;
    uint32_t mvhd_ts = 1000u;
    int saw_moov = 0;
    if (win_file_offset != 0u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
    while (mp4_read_box_internal(win_data, pos, win_len, &top)) {
      if (mp4_eq4(top.type, "moov")) {
        size_t mpos = top.payload_off, mend = top.payload_off + top.payload_len;
        struct mp4_box mb;
        saw_moov = 1;
        while (mp4_read_box_internal(win_data, mpos, mend, &mb)) {
          if (mp4_eq4(mb.type, "mvhd") && mb.payload_len >= 20u) {
            uint8_t ver = win_data[mb.payload_off];
            if (ver == 0u) mvhd_ts = mp4_u32be(win_data + mb.payload_off + 12u);
            else if (ver == 1u && mb.payload_len >= 28u)
              mvhd_ts = mp4_u32be(win_data + mb.payload_off + 20u);
          } else if (mp4_eq4(mb.type, "trak")) {
            struct mp4_demux vcand;
            struct mp4_audio_demux acand;
            vcand.mvhd_timescale = mvhd_ts;
            if (!s->has_video &&
                mp4_parse_trak_internal(win_data, mb.payload_off, mb.payload_len,
                                        1u, &vcand)) {
              s->video = vcand;
              s->has_video = 1;
            }
            acand.mvhd_timescale = mvhd_ts;
            if (!s->has_audio &&
                mp4_parse_audio_trak_internal(win_data, mb.payload_off,
                                              mb.payload_len, &acand)) {
              s->audio = acand;
              s->has_audio = 1;
            }
          } else if (mp4_eq4(mb.type, "mvex")) {
            mvex_off = mb.payload_off;
            mvex_len = mb.payload_len;
            s->is_fragmented = 1;
          }
          if (mb.next_off <= mpos) break;
          mpos = mb.next_off;
        }
        s->parse_file_offset = (uint64_t)top.next_off;
      } else if (mp4_eq4(top.type, "sidx")) {
        mp4_parse_sidx(win_data, top.payload_off, top.payload_len,
                       win_file_offset + (uint64_t)top.next_off, s);
        s->parse_file_offset = (uint64_t)top.next_off;
      } else if (mp4_eq4(top.type, "moof")) {
        s->is_fragmented = 1;
        if (s->first_moof_offset == 0u) s->first_moof_offset = (uint64_t)top.box_off;
        break;
      } else if (!mp4_eq4(top.type, "mdat")) {
        s->parse_file_offset = (uint64_t)top.next_off;
      }
      if (top.next_off <= pos) break;
      pos = top.next_off;
    }
    if (!saw_moov || (!s->has_video && !s->has_audio)) {
      s->need_file_offset = (uint64_t)pos;
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    if (mvex_len > 0u) {
      if (s->has_video)
        mp4_parse_mvex_internal(win_data, mvex_off, mvex_len, &s->video);
      if (s->has_audio) {
        struct mp4_demux tmp;
        mp4_audio_to_demux_internal(&s->audio, &tmp);
        mp4_parse_mvex_internal(win_data, mvex_off, mvex_len, &tmp);
        s->audio.trex_default_dur = tmp.trex_default_dur;
        s->audio.trex_default_size = tmp.trex_default_size;
        s->audio.trex_default_flags = tmp.trex_default_flags;
      }
    }
    s->video.sample_count = s->video.moov_sample_count;
    s->audio.sample_count = s->audio.moov_sample_count;
    s->header_ready = 1;
  }

  if (s->is_fragmented &&
      s->v_frag_cursor >= s->v_frag_count &&
      s->a_frag_cursor >= s->a_frag_count) {
    uint64_t scan_off = s->parse_file_offset;
    if (scan_off < win_file_offset) scan_off = win_file_offset;
    if (scan_off >= win_file_offset + (uint64_t)win_len) {
      s->need_file_offset = scan_off;
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    pos = (size_t)(scan_off - win_file_offset);
    while (mp4_read_box_internal(win_data, pos, win_len, &top)) {
      if (mp4_eq4(top.type, "moof")) {
        if (s->first_moof_offset == 0u)
          s->first_moof_offset = win_file_offset + (uint64_t)top.box_off;
        struct mp4_fragment_result video = {.cache = s->v_frag, .limit = MP4_STREAM_MAX_FRAG_SAMPLES};
        struct mp4_fragment_result audio = {.cache = s->a_frag, .limit = MP4_STREAM_MAX_FRAG_SAMPLES};
        if (s->has_video) {
          int rc = mp4_parse_moof_box(win_data, win_file_offset, &top, &s->video, &video);
          if (rc != CAPY_VIDEO_OK) return rc;
        }
        if (s->has_audio) {
          struct mp4_demux tmp;
          mp4_audio_to_demux_internal(&s->audio, &tmp);
          int rc = mp4_parse_moof_box(win_data, win_file_offset, &top, &tmp, &audio);
          if (rc != CAPY_VIDEO_OK) return rc;
        }
        s->v_frag_count = video.count;
        s->a_frag_count = audio.count;
        s->v_frag_cursor = s->a_frag_cursor = 0u;
        s->parse_file_offset = win_file_offset + (uint64_t)top.next_off;
        break;
      } else if (mp4_eq4(top.type, "sidx")) {
        mp4_parse_sidx(win_data, top.payload_off, top.payload_len,
                       win_file_offset + (uint64_t)top.next_off, s);
      }
      s->parse_file_offset = win_file_offset + (uint64_t)top.next_off;
      if (top.next_off <= pos) break;
      pos = top.next_off;
    }
    if (s->v_frag_cursor >= s->v_frag_count &&
        s->a_frag_cursor >= s->a_frag_count) {
      s->need_file_offset = s->parse_file_offset;
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
  }
  return CAPY_VIDEO_OK;
}

static int mp4_stream_check_window(const struct mp4_stream_sample *samp,
                                   size_t win_len, uint64_t win_file_offset,
                                   struct mp4_stream *s) {
  if (samp->file_offset < win_file_offset ||
      samp->size > win_len || samp->file_offset - win_file_offset > win_len - samp->size) {
    s->need_file_offset = samp->file_offset;
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  return CAPY_VIDEO_OK;
}

static int mp4_next_progressive(struct mp4_stream *s, const uint8_t *data, size_t len,
                                uint64_t offset, struct mp4_stream_sample *out, int audio) {
  struct mp4_stream_sample *pending = audio ? &s->pending_audio : &s->pending_video;
  uint32_t *index = audio ? &s->prog_a_idx : &s->prog_v_idx;
  if (pending->size == 0u) {
    struct mp4_sample_info si;
    struct mp4_demux tmp;
    /* Sample tables are indexed from file offset zero. */
    s->need_file_offset = 0u;
    if (offset != 0u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (audio) mp4_audio_to_demux_internal(&s->audio, &tmp);
    int rc = mp4_progressive_sample_internal(data, len, audio ? &tmp : &s->video, *index, &si);
    if (rc != CAPY_VIDEO_OK) return rc;
    pending->file_offset = si.offset;
    pending->size = (uint32_t)si.size;
    pending->duration_ms = si.duration_ms;
    pending->is_keyframe = si.is_keyframe;
    pending->dts_ms = si.dts_ms;
    pending->pts_ms = si.pts_ms;
  }
  int rc = mp4_stream_check_window(pending, len, offset, s);
  if (rc != CAPY_VIDEO_OK) return rc;
  *out = *pending;
  pending->size = 0u;
  (*index)++;
  return CAPY_VIDEO_OK;
}

int mp4_stream_next_video(struct mp4_stream *s, const uint8_t *win_data,
                          size_t win_len, uint64_t win_file_offset,
                          struct mp4_stream_sample *out) {
  if (!s || !win_data || !out || !s->header_ready || !s->has_video)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (s->prog_v_idx < s->video.moov_sample_count)
    return mp4_next_progressive(s, win_data, win_len, win_file_offset, out, 0);
  if (s->v_frag_cursor < s->v_frag_count) {
    const struct mp4_stream_sample *cand = &s->v_frag[s->v_frag_cursor];
    int rc = mp4_stream_check_window(cand, win_len, win_file_offset, s);
    if (rc != CAPY_VIDEO_OK) return rc;
    *out = *cand;
    s->v_frag_cursor++;
    return CAPY_VIDEO_OK;
  }
  if (s->is_fragmented) {
    int rc = mp4_stream_feed_window(s, win_data, win_len, win_file_offset);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (s->v_frag_cursor < s->v_frag_count) {
      const struct mp4_stream_sample *cand = &s->v_frag[s->v_frag_cursor];
      rc = mp4_stream_check_window(cand, win_len, win_file_offset, s);
      if (rc != CAPY_VIDEO_OK) return rc;
      *out = *cand;
      s->v_frag_cursor++;
      return CAPY_VIDEO_OK;
    }
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  return CAPY_VIDEO_ERR_EOF;
}

int mp4_stream_next_audio(struct mp4_stream *s, const uint8_t *win_data,
                          size_t win_len, uint64_t win_file_offset,
                          struct mp4_stream_sample *out) {
  if (!s || !win_data || !out || !s->header_ready || !s->has_audio)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (s->prog_a_idx < s->audio.moov_sample_count)
    return mp4_next_progressive(s, win_data, win_len, win_file_offset, out, 1);
  if (s->a_frag_cursor < s->a_frag_count) {
    const struct mp4_stream_sample *cand = &s->a_frag[s->a_frag_cursor];
    int rc = mp4_stream_check_window(cand, win_len, win_file_offset, s);
    if (rc != CAPY_VIDEO_OK) return rc;
    *out = *cand;
    s->a_frag_cursor++;
    return CAPY_VIDEO_OK;
  }
  if (s->is_fragmented) {
    int rc = mp4_stream_feed_window(s, win_data, win_len, win_file_offset);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (s->a_frag_cursor < s->a_frag_count) {
      const struct mp4_stream_sample *cand = &s->a_frag[s->a_frag_cursor];
      rc = mp4_stream_check_window(cand, win_len, win_file_offset, s);
      if (rc != CAPY_VIDEO_OK) return rc;
      *out = *cand;
      s->a_frag_cursor++;
      return CAPY_VIDEO_OK;
    }
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  return CAPY_VIDEO_ERR_EOF;
}

int mp4_stream_seek_ms(struct mp4_stream *s, const uint8_t *hdr_data,
                       size_t hdr_len, uint64_t target_ms,
                       uint64_t *out_file_offset) {
  if (!s || !s->header_ready || !out_file_offset)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (s->has_video && s->video.moov_sample_count > 0u && hdr_data &&
      (s->video.stts_off > hdr_len || s->video.stts_len > hdr_len - s->video.stts_off))
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  s->pending_video.size = s->pending_audio.size = 0u;
  s->v_frag_count = 0u;
  s->v_frag_cursor = 0u;
  s->a_frag_count = 0u;
  s->a_frag_cursor = 0u;
  if (s->has_video && s->video.moov_sample_count > 0u && hdr_data) {
    uint32_t target_idx = 0u, kf;
    uint32_t ts = s->video.timescale ? s->video.timescale : 1000u;
    uint64_t target_ts = (target_ms * (uint64_t)ts) / 1000u;
    if (s->video.stts_len >= 8u) {
      uint32_t entries = mp4_u32be(hdr_data + s->video.stts_off + 4u);
      uint64_t acc_ts = 0u;
      if ((size_t)entries > (s->video.stts_len - 8u) / 8u)
        entries = (uint32_t)((s->video.stts_len - 8u) / 8u);
      for (uint32_t i = 0u; i < entries; ++i) {
        const uint8_t *e = hdr_data + s->video.stts_off + 8u + (size_t)i * 8u;
        uint32_t cnt = mp4_u32be(e), delta = mp4_u32be(e + 4u);
        uint64_t span = (uint64_t)cnt * (uint64_t)delta;
        if (delta > 0u && acc_ts + span > target_ts) {
          target_idx += (uint32_t)((target_ts - acc_ts) / (uint64_t)delta);
          break;
        }
        target_idx += cnt;
        acc_ts += span;
      }
      if (target_idx >= s->video.moov_sample_count)
        target_idx = s->video.moov_sample_count - 1u;
    }
    kf = mp4_find_keyframe(hdr_data, hdr_len, &s->video, target_idx);
    s->prog_v_idx = kf;
    *out_file_offset = 0u;
    return CAPY_VIDEO_OK;
  }
  if (s->sidx_count > 0u) {
    uint32_t best = 0u;
    for (uint32_t i = 0u; i < s->sidx_count; ++i) {
      if (s->sidx_pts_ms[i] <= target_ms) best = i;
      else break;
    }
    s->parse_file_offset = s->sidx_offsets[best];
    s->need_file_offset = s->sidx_offsets[best];
    *out_file_offset = s->sidx_offsets[best];
    return CAPY_VIDEO_OK;
  }
  s->parse_file_offset = s->first_moof_offset;
  s->need_file_offset = s->first_moof_offset;
  *out_file_offset = s->first_moof_offset;
  return CAPY_VIDEO_OK;
}

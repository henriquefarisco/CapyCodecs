#include "internal/mp4_internal.h"

static int mp4_is_known_top_box(const uint8_t *t) {
  return mp4_eq4(t, "ftyp") || mp4_eq4(t, "styp") || mp4_eq4(t, "moov") ||
         mp4_eq4(t, "moof") || mp4_eq4(t, "mdat") || mp4_eq4(t, "free") ||
         mp4_eq4(t, "skip") || mp4_eq4(t, "wide") || mp4_eq4(t, "uuid") ||
         mp4_eq4(t, "pdin") || mp4_eq4(t, "sidx") || mp4_eq4(t, "mfra") ||
         mp4_eq4(t, "emsg") || mp4_eq4(t, "meta") || mp4_eq4(t, "udta");
}

void mp4_stream_init(struct mp4_stream *s) {
  if (!s) return;
  mp4_zero_bytes_internal(s, sizeof(*s));
  mp4_reset_internal(&s->video);
  s->max_frag_samples = MP4_STREAM_DEFAULT_MAX_FRAG_SAMPLES;
  s->max_moov_bytes = MP4_STREAM_DEFAULT_MAX_MOOV_BYTES;
  s->last_status = CAPY_VIDEO_STREAM_OK;
}

void mp4_stream_set_eof(struct mp4_stream *s, int at_eof) {
  if (!s) return;
  s->at_eof = at_eof ? 1 : 0;
}

void mp4_stream_set_total_size(struct mp4_stream *s, uint64_t total_size) {
  if (!s) return;
  s->total_file_size = total_size;
}

void mp4_stream_set_limits(struct mp4_stream *s, uint32_t max_frag_samples,
                           uint32_t max_moov_bytes) {
  if (!s) return;
  if (max_frag_samples > 0u) s->max_frag_samples = max_frag_samples;
  if (max_moov_bytes > 0u) s->max_moov_bytes = max_moov_bytes;
}

int mp4_stream_status(const struct mp4_stream *s) {
  if (!s) return CAPY_VIDEO_STREAM_INVALID;
  return s->last_status;
}

int mp4_stream_feed_window(struct mp4_stream *s, const uint8_t *win_data,
                           size_t win_len, uint64_t win_file_offset) {
  size_t pos = 0u;
  if (!s || (!win_data && win_len > 0u) || win_file_offset > UINT64_MAX - win_len)
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (win_len == 0u) {
    if (!s->header_ready) {
      if (s->at_eof) return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      s->need_file_offset = win_file_offset;
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    if (s->at_eof) return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
    s->need_file_offset = s->parse_file_offset;
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }

  if (!s->header_ready) {
    size_t mvex_off = 0u, mvex_len = 0u;
    uint32_t mvhd_ts = 1000u;
    int saw_moov = 0, probing_back = 0;
    if (win_file_offset != 0u) {
      if (s->moov_probe_offset > 0u && win_file_offset == s->moov_probe_offset) {
        probing_back = 1;
      } else {
        return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
      }
    }
    while (pos < win_len) {
      struct mp4_box top;
      uint64_t dsz = 0u;
      int brc = mp4_read_box_status_internal(win_data, pos, win_len, &top, &dsz);
      if (brc < 0) return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (brc == 0) {
        if (win_len - pos >= 8u) {
          if (!mp4_is_known_top_box(top.type))
            return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
          if (mp4_eq4(top.type, "moov") && dsz > (uint64_t)s->max_moov_bytes)
            return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
          if (!probing_back && mp4_eq4(top.type, "mdat") && dsz > 0u) {
            uint64_t cur = win_file_offset + (uint64_t)pos;
            if (cur <= UINT64_MAX - dsz) {
              uint64_t mdat_end = cur + dsz;
              if (s->total_file_size == 0u || mdat_end < s->total_file_size) {
                s->moov_probe_offset = mdat_end;
                s->need_file_offset = mdat_end;
                return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
              }
            }
          }
        }
        if (s->at_eof) return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
        s->need_file_offset = win_file_offset + (uint64_t)pos;
        return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
      }
      if (!mp4_is_known_top_box(top.type))
        return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      if (mp4_eq4(top.type, "moov")) {
        if (top.payload_len > s->max_moov_bytes)
          return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_RESOURCE_LIMIT, CAPY_VIDEO_STREAM_QUOTA);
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
        s->parse_file_offset = win_file_offset + (uint64_t)top.next_off;
        if (probing_back) {
          s->moov_file_offset = win_file_offset;
          s->moov_at_back = 1;
        }
        break;
      } else if (mp4_eq4(top.type, "sidx")) {
        mp4_parse_sidx_internal(win_data, top.payload_off, top.payload_len,
                       win_file_offset + (uint64_t)top.next_off, s);
        s->parse_file_offset = win_file_offset + (uint64_t)top.next_off;
      } else if (mp4_eq4(top.type, "moof")) {
        s->is_fragmented = 1;
        if (s->first_moof_offset == 0u)
          s->first_moof_offset = win_file_offset + (uint64_t)top.box_off;
        break;
      } else if (!mp4_eq4(top.type, "mdat")) {
        s->parse_file_offset = win_file_offset + (uint64_t)top.next_off;
      }
      if (top.next_off <= pos)
        return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      pos = top.next_off;
    }
    if (!saw_moov || (!s->has_video && !s->has_audio)) {
      if (s->at_eof) return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      s->need_file_offset = win_file_offset + (uint64_t)pos;
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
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
    s->v_res.parse_file_offset = s->parse_file_offset;
    s->a_res.parse_file_offset = s->parse_file_offset;
    s->header_ready = 1;
    /* Note: for back-moov progressive MP4, caller can now supply moov_win + media_win. */
    if (!s->is_fragmented) {
      s->last_status = CAPY_VIDEO_STREAM_OK;
      return CAPY_VIDEO_OK;
    }
    /* If caller passed a window at moov_probe_offset, avoid falling through. */
    if (probing_back) {
      s->last_status = CAPY_VIDEO_STREAM_OK;
      return CAPY_VIDEO_OK;
    }
  }

  if (s->is_fragmented) {
    /* Sync initial parse_file_offset if caller manually adjusted it (e.g. seek). */
    if (!s->v_res.in_moof && !s->a_res.in_moof &&
        s->v_frag_cursor >= s->v_frag_count && s->a_frag_cursor >= s->a_frag_count &&
        s->parse_file_offset > s->v_res.parse_file_offset &&
        s->parse_file_offset > s->a_res.parse_file_offset) {
      s->v_res.parse_file_offset = s->parse_file_offset;
      s->a_res.parse_file_offset = s->parse_file_offset;
    }
    int v_rc = CAPY_VIDEO_ERR_EOF, a_rc = CAPY_VIDEO_ERR_EOF;
    if (s->has_video && s->v_frag_cursor >= s->v_frag_count) {
      v_rc = mp4_advance_track_frag_internal(s, win_data, win_len, win_file_offset,
                                    &s->video, &s->v_res, s->v_frag,
                                    &s->v_frag_count, &s->v_frag_cursor);
      if (v_rc == CAPY_VIDEO_ERR_CORRUPT_DATA || v_rc == CAPY_VIDEO_ERR_RESOURCE_LIMIT)
        return v_rc;
    }
    if (s->has_audio && s->a_frag_cursor >= s->a_frag_count) {
      struct mp4_demux tmp;
      mp4_audio_to_demux_internal(&s->audio, &tmp);
      a_rc = mp4_advance_track_frag_internal(s, win_data, win_len, win_file_offset,
                                    &tmp, &s->a_res, s->a_frag,
                                    &s->a_frag_count, &s->a_frag_cursor);
      if (a_rc == CAPY_VIDEO_ERR_CORRUPT_DATA || a_rc == CAPY_VIDEO_ERR_RESOURCE_LIMIT)
        return a_rc;
    }
    if (s->v_frag_cursor < s->v_frag_count || s->a_frag_cursor < s->a_frag_count) {
      s->last_status = CAPY_VIDEO_STREAM_OK;
      return CAPY_VIDEO_OK;
    }
    if ((s->has_video && v_rc == CAPY_VIDEO_ERR_TRUNCATED_DATA) ||
        (s->has_audio && a_rc == CAPY_VIDEO_ERR_TRUNCATED_DATA)) {
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
  }
  s->last_status = CAPY_VIDEO_STREAM_OK;
  return CAPY_VIDEO_OK;
}

static int mp4_stream_check_window(const struct mp4_stream_sample *samp,
                                   size_t win_len, uint64_t win_file_offset,
                                   struct mp4_stream *s) {
  if (samp->file_offset < win_file_offset ||
      samp->size > win_len || samp->file_offset - win_file_offset > win_len - samp->size) {
    s->need_file_offset = samp->file_offset;
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }
  return CAPY_VIDEO_OK;
}

static int mp4_next_progressive_ex(struct mp4_stream *s,
                                   const uint8_t *moov_win, size_t moov_len,
                                   const uint8_t *media_win, size_t media_len,
                                   uint64_t media_file_offset,
                                   struct mp4_stream_sample *out, int audio) {
  struct mp4_stream_sample *pending = audio ? &s->pending_audio : &s->pending_video;
  uint32_t *index = audio ? &s->prog_a_idx : &s->prog_v_idx;
  if (pending->size == 0u) {
    struct mp4_sample_info si;
    struct mp4_demux tmp;
    if (!moov_win) {
      s->need_file_offset = s->moov_file_offset;
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    if (audio) mp4_audio_to_demux_internal(&s->audio, &tmp);
    int rc = mp4_progressive_sample_internal(moov_win, moov_len,
                                             audio ? &tmp : &s->video, *index, &si);
    if (rc != CAPY_VIDEO_OK) {
      s->need_file_offset = s->moov_file_offset;
      int st = (rc == CAPY_VIDEO_ERR_TRUNCATED_DATA) ? CAPY_VIDEO_STREAM_NEED_DATA
               : (rc == CAPY_VIDEO_ERR_RESOURCE_LIMIT) ? CAPY_VIDEO_STREAM_QUOTA
               : CAPY_VIDEO_STREAM_INVALID;
      return mp4_stream_fail_internal(s, rc, st);
    }
    pending->file_offset = si.offset;
    pending->size = (uint32_t)si.size;
    pending->duration_ms = si.duration_ms;
    pending->is_keyframe = si.is_keyframe;
    pending->dts_ms = si.dts_ms;
    pending->pts_ms = si.pts_ms;
  }
  (void)media_win;
  int rc = mp4_stream_check_window(pending, media_len, media_file_offset, s);
  if (rc != CAPY_VIDEO_OK) return rc;
  *out = *pending;
  pending->size = 0u;
  (*index)++;
  s->last_status = CAPY_VIDEO_STREAM_OK;
  return CAPY_VIDEO_OK;
}

int mp4_stream_next_video_ex(struct mp4_stream *s,
                             const uint8_t *moov_win, size_t moov_len,
                             const uint8_t *media_win, size_t media_len,
                             uint64_t media_file_offset,
                             struct mp4_stream_sample *out) {
  if (!s || !media_win || !out || !s->header_ready || !s->has_video)
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (s->prog_v_idx < s->video.moov_sample_count)
    return mp4_next_progressive_ex(s, moov_win, moov_len, media_win, media_len,
                                   media_file_offset, out, 0);
  if (s->v_frag_cursor < s->v_frag_count) {
    const struct mp4_stream_sample *cand = &s->v_frag[s->v_frag_cursor];
    int rc = mp4_stream_check_window(cand, media_len, media_file_offset, s);
    if (rc != CAPY_VIDEO_OK) return rc;
    *out = *cand;
    s->v_frag_cursor++;
    s->last_status = CAPY_VIDEO_STREAM_OK;
    return CAPY_VIDEO_OK;
  }
  if (s->is_fragmented) {
    int rc = mp4_advance_track_frag_internal(s, media_win, media_len, media_file_offset,
                                    &s->video, &s->v_res, s->v_frag,
                                    &s->v_frag_count, &s->v_frag_cursor);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (s->v_frag_cursor < s->v_frag_count) {
      const struct mp4_stream_sample *cand = &s->v_frag[s->v_frag_cursor];
      rc = mp4_stream_check_window(cand, media_len, media_file_offset, s);
      if (rc != CAPY_VIDEO_OK) return rc;
      *out = *cand;
      s->v_frag_cursor++;
      s->last_status = CAPY_VIDEO_STREAM_OK;
      return CAPY_VIDEO_OK;
    }
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }
  return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
}

int mp4_stream_next_audio_ex(struct mp4_stream *s,
                             const uint8_t *moov_win, size_t moov_len,
                             const uint8_t *media_win, size_t media_len,
                             uint64_t media_file_offset,
                             struct mp4_stream_sample *out) {
  if (!s || !media_win || !out || !s->header_ready || !s->has_audio)
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (s->prog_a_idx < s->audio.moov_sample_count)
    return mp4_next_progressive_ex(s, moov_win, moov_len, media_win, media_len,
                                   media_file_offset, out, 1);
  if (s->a_frag_cursor < s->a_frag_count) {
    const struct mp4_stream_sample *cand = &s->a_frag[s->a_frag_cursor];
    int rc = mp4_stream_check_window(cand, media_len, media_file_offset, s);
    if (rc != CAPY_VIDEO_OK) return rc;
    *out = *cand;
    s->a_frag_cursor++;
    s->last_status = CAPY_VIDEO_STREAM_OK;
    return CAPY_VIDEO_OK;
  }
  if (s->is_fragmented) {
    struct mp4_demux tmp;
    mp4_audio_to_demux_internal(&s->audio, &tmp);
    int rc = mp4_advance_track_frag_internal(s, media_win, media_len, media_file_offset,
                                    &tmp, &s->a_res, s->a_frag,
                                    &s->a_frag_count, &s->a_frag_cursor);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (s->a_frag_cursor < s->a_frag_count) {
      const struct mp4_stream_sample *cand = &s->a_frag[s->a_frag_cursor];
      rc = mp4_stream_check_window(cand, media_len, media_file_offset, s);
      if (rc != CAPY_VIDEO_OK) return rc;
      *out = *cand;
      s->a_frag_cursor++;
      s->last_status = CAPY_VIDEO_STREAM_OK;
      return CAPY_VIDEO_OK;
    }
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }
  return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
}

int mp4_stream_next_video(struct mp4_stream *s, const uint8_t *win_data,
                          size_t win_len, uint64_t win_file_offset,
                          struct mp4_stream_sample *out) {
  const uint8_t *moov_win = (win_file_offset == 0u) ? win_data : 0;
  size_t moov_len = (win_file_offset == 0u) ? win_len : 0u;
  if (!s || !win_data || !out || !s->header_ready || !s->has_video)
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (s->prog_v_idx < s->video.moov_sample_count && s->pending_video.size == 0u &&
      win_file_offset != 0u) {
    s->need_file_offset = 0u;
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }
  return mp4_stream_next_video_ex(s, moov_win, moov_len, win_data, win_len,
                                  win_file_offset, out);
}

int mp4_stream_next_audio(struct mp4_stream *s, const uint8_t *win_data,
                          size_t win_len, uint64_t win_file_offset,
                          struct mp4_stream_sample *out) {
  const uint8_t *moov_win = (win_file_offset == 0u) ? win_data : 0;
  size_t moov_len = (win_file_offset == 0u) ? win_len : 0u;
  if (!s || !win_data || !out || !s->header_ready || !s->has_audio)
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (s->prog_a_idx < s->audio.moov_sample_count && s->pending_audio.size == 0u &&
      win_file_offset != 0u) {
    s->need_file_offset = 0u;
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }
  return mp4_stream_next_audio_ex(s, moov_win, moov_len, win_data, win_len,
                                  win_file_offset, out);
}

static uint32_t mp4_stts_find_sample(const uint8_t *hdr_data, size_t stts_off,
                                     size_t stts_len, uint32_t sample_count,
                                     uint32_t timescale, uint64_t target_ms) {
  uint64_t target_ts = 0u, acc_ts = 0u;
  uint32_t target_idx = 0u;
  if (stts_len < 8u || sample_count == 0u) return 0u;
  if (!mp4_ms_to_ts_internal(target_ms, timescale ? timescale : 1000u, &target_ts))
    return sample_count - 1u;
  uint32_t entries = mp4_u32be(hdr_data + stts_off + 4u);
  if ((size_t)entries > (stts_len - 8u) / 8u)
    entries = (uint32_t)((stts_len - 8u) / 8u);
  for (uint32_t i = 0u; i < entries; ++i) {
    const uint8_t *e = hdr_data + stts_off + 8u + (size_t)i * 8u;
    uint32_t cnt = mp4_u32be(e), delta = mp4_u32be(e + 4u);
    uint64_t span = (uint64_t)cnt * (uint64_t)delta;
    if (delta > 0u && span <= UINT64_MAX - acc_ts && acc_ts + span > target_ts) {
      target_idx += (uint32_t)((target_ts - acc_ts) / (uint64_t)delta);
      break;
    }
    if (target_idx > UINT32_MAX - cnt) { target_idx = sample_count - 1u; break; }
    target_idx += cnt;
    if (span > UINT64_MAX - acc_ts) { target_idx = sample_count - 1u; break; }
    acc_ts += span;
  }
  return target_idx >= sample_count ? sample_count - 1u : target_idx;
}

int mp4_stream_seek_ms(struct mp4_stream *s, const uint8_t *hdr_data,
                       size_t hdr_len, uint64_t target_ms,
                       uint64_t *out_file_offset) {
  if (!s || !s->header_ready || !out_file_offset)
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_INVALID_ARGUMENT, CAPY_VIDEO_STREAM_INVALID);
  if (s->has_video && s->video.moov_sample_count > 0u && hdr_data &&
      (s->video.stts_off > hdr_len || s->video.stts_len > hdr_len - s->video.stts_off))
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  s->pending_video.size = s->pending_audio.size = 0u;
  s->v_frag_count = s->v_frag_cursor = 0u;
  s->a_frag_count = s->a_frag_cursor = 0u;
  mp4_zero_bytes_internal(&s->v_res, sizeof(s->v_res));
  mp4_zero_bytes_internal(&s->a_res, sizeof(s->a_res));
  s->at_eof = 0;

  if (s->has_video && s->video.moov_sample_count > 0u && hdr_data) {
    uint32_t target_idx = mp4_stts_find_sample(
        hdr_data, s->video.stts_off, s->video.stts_len,
        s->video.moov_sample_count, s->video.timescale, target_ms);
    uint32_t kf = mp4_find_keyframe(hdr_data, hdr_len, &s->video, target_idx);
    s->prog_v_idx = kf;
    if (s->has_audio && s->audio.moov_sample_count > 0u &&
        s->audio.stts_off <= hdr_len && s->audio.stts_len <= hdr_len - s->audio.stts_off) {
      s->prog_a_idx = mp4_stts_find_sample(
          hdr_data, s->audio.stts_off, s->audio.stts_len,
          s->audio.moov_sample_count, s->audio.timescale, target_ms);
    }
    *out_file_offset = s->moov_file_offset;
    s->last_status = CAPY_VIDEO_STREAM_OK;
    return CAPY_VIDEO_OK;
  }
  uint64_t seek_off = s->first_moof_offset;
  if (s->sidx_count > 0u) {
    uint32_t best = 0u;
    for (uint32_t i = 0u; i < s->sidx_count; ++i) {
      if (s->sidx_pts_ms[i] <= target_ms) best = i;
      else break;
    }
    seek_off = s->sidx_offsets[best];
  }
  s->v_res.parse_file_offset = seek_off;
  s->a_res.parse_file_offset = seek_off;
  s->parse_file_offset = seek_off;
  s->need_file_offset = seek_off;
  *out_file_offset = seek_off;
  s->last_status = CAPY_VIDEO_STREAM_OK;
  return CAPY_VIDEO_OK;
}

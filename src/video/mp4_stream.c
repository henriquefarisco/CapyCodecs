#include "internal/mp4_internal.h"

static void mp4_zero_bytes(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

static int mp4_parse_moof_box(const uint8_t *buf, size_t buf_len,
                              uint64_t buf_file_off, size_t moof_rel,
                              size_t moof_len, const struct mp4_demux *m,
                              struct mp4_stream_sample *out_arr,
                              uint32_t arr_cap, uint32_t *out_cnt,
                              uint32_t want_tid) {
  size_t mpos = moof_rel + 8u, mend = moof_rel + moof_len;
  struct mp4_box mb;
  uint32_t cnt = 0u;
  uint32_t ts = (m && m->timescale) ? m->timescale : 1000u;
  uint32_t def_fallback_ms = m ? m->default_delay_ms : 40u;

  if (mend > buf_len) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  while (mp4_read_box_internal(buf, mpos, mend, &mb)) {
    if (mp4_eq4(mb.type, "traf")) {
      size_t tpos = mb.payload_off, tend = mb.payload_off + mb.payload_len;
      struct mp4_box tb;
      uint32_t tid = 0u;
      uint64_t base_off = buf_file_off + (uint64_t)moof_rel;
      uint64_t tfdt_ts = 0u;
      uint32_t def_dur = m ? m->trex_default_dur : 0u;
      uint32_t def_sz = m ? m->trex_default_size : 0u;
      uint32_t def_fl = m ? m->trex_default_flags : 0u;
      int tid_ok = 1;
      while (mp4_read_box_internal(buf, tpos, tend, &tb)) {
        if (mp4_eq4(tb.type, "tfhd") && tb.payload_len >= 8u) {
          uint32_t fl = mp4_u32be(buf + tb.payload_off) & 0x00FFFFFFu;
          size_t p = 8u;
          tid = mp4_u32be(buf + tb.payload_off + 4u);
          if (want_tid != 0u && tid != want_tid) tid_ok = 0;
          if ((fl & 0x000001u) && tb.payload_len - p >= 8u) {
            base_off = mp4_u64be(buf + tb.payload_off + p);
            p += 8u;
          }
          if ((fl & 0x000002u) && tb.payload_len - p >= 4u) p += 4u;
          if ((fl & 0x000008u) && tb.payload_len - p >= 4u) {
            def_dur = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          if ((fl & 0x000010u) && tb.payload_len - p >= 4u) {
            def_sz = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          if ((fl & 0x000020u) && tb.payload_len - p >= 4u) {
            def_fl = mp4_u32be(buf + tb.payload_off + p);
          }
        } else if (mp4_eq4(tb.type, "tfdt") && tb.payload_len >= 8u) {
          uint8_t ver = buf[tb.payload_off];
          if (ver == 1u && tb.payload_len >= 12u)
            tfdt_ts = mp4_u64be(buf + tb.payload_off + 4u);
          else
            tfdt_ts = (uint64_t)mp4_u32be(buf + tb.payload_off + 4u);
        } else if (tid_ok && mp4_eq4(tb.type, "trun") && tb.payload_len >= 8u) {
          uint32_t fl = mp4_u32be(buf + tb.payload_off) & 0x00FFFFFFu;
          uint32_t scnt = mp4_u32be(buf + tb.payload_off + 4u);
          size_t p = 8u;
          int64_t data_off = 0;
          uint32_t first_fl = def_fl;
          uint64_t cur_off, dts_ts = tfdt_ts;
          if (fl & 0x000001u) {
            if (tb.payload_len - p < 4u) break;
            data_off = (int32_t)mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          if (fl & 0x000004u) {
            if (tb.payload_len - p < 4u) break;
            first_fl = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          cur_off = (data_off < 0)
                        ? (base_off > (uint64_t)(-data_off)
                               ? base_off - (uint64_t)(-data_off)
                               : 0u)
                        : (base_off + (uint64_t)data_off);
          for (uint32_t si = 0u; si < scnt && cnt < arr_cap; ++si) {
            uint32_t sdur = def_dur, ssz = def_sz;
            uint32_t sfl = (si == 0u && (fl & 0x000004u)) ? first_fl : def_fl;
            int32_t cto = 0;
            if (fl & 0x000100u) {
              if (tb.payload_len - p < 4u) break;
              sdur = mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (fl & 0x000200u) {
              if (tb.payload_len - p < 4u) break;
              ssz = mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (fl & 0x000400u) {
              if (tb.payload_len - p < 4u) break;
              sfl = mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (fl & 0x000800u) {
              if (tb.payload_len - p < 4u) break;
              cto = (int32_t)mp4_u32be(buf + tb.payload_off + p);
              p += 4u;
            }
            if (ssz > 0u) {
              int64_t pts_ts = (int64_t)dts_ts + (int64_t)cto -
                               (m ? m->elst_media_time : 0);
              uint64_t empty_ms = m ? m->elst_empty_ms : 0u;
              if (pts_ts < 0) pts_ts = 0;
              out_arr[cnt].file_offset = cur_off;
              out_arr[cnt].size = ssz;
              out_arr[cnt].duration_ms = mp4_ts_to_ms_internal(sdur, ts, def_fallback_ms);
              out_arr[cnt].is_keyframe = ((sfl & 0x00010000u) == 0u) ? 1 : 0;
              out_arr[cnt].dts_ms = ((dts_ts * 1000u) / (uint64_t)ts) + empty_ms;
              out_arr[cnt].pts_ms = (int64_t)(((uint64_t)pts_ts * 1000u) / (uint64_t)ts) +
                                    (int64_t)empty_ms;
              cnt++;
            }
            cur_off += (uint64_t)ssz;
            dts_ts += (uint64_t)sdur;
          }
        }
        if (tb.next_off <= tpos) break;
        tpos = tb.next_off;
      }
    }
    if (mb.next_off <= mpos) break;
    mpos = mb.next_off;
  }
  *out_cnt = cnt;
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
  uint32_t total = 0u, last_kf = 0u;
  struct mp4_stream_sample tmp[MP4_STREAM_MAX_FRAG_SAMPLES];

  while (mp4_read_box_internal(data, pos, size, &top)) {
    if (mp4_eq4(top.type, "moof")) {
      uint32_t cnt = 0u;
      (void)mp4_parse_moof_box(data, size, 0u, top.box_off,
                               top.next_off - top.box_off, m, tmp,
                               MP4_STREAM_MAX_FRAG_SAMPLES, &cnt,
                               m ? m->track_id : 0u);
      for (uint32_t i = 0u; i < cnt && total < max_frames; ++i) {
        if (tmp[i].is_keyframe && total <= target_frag_idx) last_kf = total;
        if (want_sample && total == target_frag_idx) {
          if (tmp[i].file_offset > (uint64_t)size ||
              (uint64_t)tmp[i].size > (uint64_t)size - tmp[i].file_offset) {
            return CAPY_VIDEO_ERR_TRUNCATED_DATA;
          }
          out_sample->offset = (size_t)tmp[i].file_offset;
          out_sample->size = (size_t)tmp[i].size;
          out_sample->duration_ms = tmp[i].duration_ms;
          out_sample->is_keyframe = tmp[i].is_keyframe;
          out_sample->dts_ms = tmp[i].dts_ms;
          out_sample->pts_ms = tmp[i].pts_ms;
          return CAPY_VIDEO_OK;
        }
        total++;
      }
    }
    if (top.next_off <= pos) break;
    pos = top.next_off;
  }
  if (out_frag_count) *out_frag_count = total;
  if (out_last_kf) *out_last_kf = last_kf;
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
  if (!s || !win_data || win_len < 8u) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;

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
        s->v_frag_count = 0u;
        s->v_frag_cursor = 0u;
        s->a_frag_count = 0u;
        s->a_frag_cursor = 0u;
        if (s->has_video) {
          (void)mp4_parse_moof_box(win_data, win_len, win_file_offset,
                                   top.box_off, top.next_off - top.box_off,
                                   &s->video, s->v_frag,
                                   MP4_STREAM_MAX_FRAG_SAMPLES,
                                   &s->v_frag_count, s->video.track_id);
        }
        if (s->has_audio) {
          struct mp4_demux tmp;
          mp4_audio_to_demux_internal(&s->audio, &tmp);
          (void)mp4_parse_moof_box(win_data, win_len, win_file_offset,
                                   top.box_off, top.next_off - top.box_off,
                                   &tmp, s->a_frag, MP4_STREAM_MAX_FRAG_SAMPLES,
                                   &s->a_frag_count, s->audio.track_id);
        }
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
      samp->file_offset + (uint64_t)samp->size >
          win_file_offset + (uint64_t)win_len) {
    s->need_file_offset = samp->file_offset;
    return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  }
  return CAPY_VIDEO_OK;
}

int mp4_stream_next_video(struct mp4_stream *s, const uint8_t *win_data,
                          size_t win_len, uint64_t win_file_offset,
                          struct mp4_stream_sample *out) {
  if (!s || !win_data || !out || !s->header_ready || !s->has_video)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (s->prog_v_idx < s->video.moov_sample_count) {
    struct mp4_sample_info si;
    int rc = mp4_get_sample(win_data, win_len, &s->video, s->prog_v_idx, &si);
    if (rc == CAPY_VIDEO_ERR_TRUNCATED_DATA) {
      s->need_file_offset = (uint64_t)si.offset;
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    if (rc != CAPY_VIDEO_OK) return rc;
    out->file_offset = win_file_offset + (uint64_t)si.offset;
    out->size = (uint32_t)si.size;
    out->duration_ms = si.duration_ms;
    out->is_keyframe = si.is_keyframe;
    out->dts_ms = si.dts_ms;
    out->pts_ms = si.pts_ms;
    s->prog_v_idx++;
    return CAPY_VIDEO_OK;
  }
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
  if (s->prog_a_idx < s->audio.moov_sample_count) {
    struct mp4_sample_info si;
    int rc = mp4_get_audio_sample(win_data, win_len, &s->audio, s->prog_a_idx, &si);
    if (rc != CAPY_VIDEO_OK) return rc;
    out->file_offset = win_file_offset + (uint64_t)si.offset;
    out->size = (uint32_t)si.size;
    out->duration_ms = si.duration_ms;
    out->is_keyframe = si.is_keyframe;
    out->dts_ms = si.dts_ms;
    out->pts_ms = si.pts_ms;
    s->prog_a_idx++;
    return CAPY_VIDEO_OK;
  }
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

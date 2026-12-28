#include "internal/mp4_internal.h"

void mp4_zero_bytes_internal(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

int mp4_stream_fail_internal(struct mp4_stream *s, int err, int status) {
  if (s) s->last_status = status;
  return err;
}

static int mp4_clock_ms_sidx(uint64_t ticks, uint32_t scale, uint64_t *out) {
  uint64_t sec = ticks / scale;
  uint64_t frac = ((ticks % scale) * 1000u) / scale;
  if (sec > (UINT64_MAX - frac) / 1000u) return 0;
  *out = sec * 1000u + frac;
  return 1;
}

/* Memory-backed readers retain only the requested sample. */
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
            if (fl & 0x000100u) { sdur = mp4_u32be(buf + tb.payload_off + p); p += 4u; }
            if (fl & 0x000200u) { ssz = mp4_u32be(buf + tb.payload_off + p); p += 4u; }
            if (fl & 0x000400u) { sfl = mp4_u32be(buf + tb.payload_off + p); p += 4u; }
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

void mp4_parse_sidx_internal(const uint8_t *buf, size_t off, size_t len,
                           uint64_t box_end_file_off, struct mp4_stream *s) {
  uint8_t ver;
  uint32_t ts, cnt;
  uint64_t ear_pts, first_off, cur_off, cur_pts;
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
  if (off + len - p < 4u || box_end_file_off > UINT64_MAX - first_off) return;
  cnt = mp4_u16be(buf + p + 2u);
  p += 4u;
  s->sidx_timescale = ts;
  s->sidx_base_offset = box_end_file_off + first_off;
  s->sidx_count = 0u;
  cur_off = s->sidx_base_offset;
  cur_pts = ear_pts;
  for (uint32_t i = 0u; i < cnt && i < MP4_STREAM_MAX_SIDX && off + len - p >= 12u; ++i) {
    uint32_t ref_sz = mp4_u32be(buf + p) & 0x7FFFFFFFu;
    uint32_t sub_dur = mp4_u32be(buf + p + 4u);
    uint64_t pts_ms = 0u;
    if (!mp4_clock_ms_sidx(cur_pts, ts, &pts_ms)) break;
    s->sidx_offsets[s->sidx_count] = cur_off;
    s->sidx_pts_ms[s->sidx_count] = pts_ms;
    s->sidx_count++;
    if (cur_off > UINT64_MAX - ref_sz || cur_pts > UINT64_MAX - sub_dur) break;
    cur_off += ref_sz;
    cur_pts += sub_dur;
    p += 12u;
  }
}

/* Validate moof box structure and total sample count for one track against
 * max_frag_samples before mutating the caller's streaming cursor. */
static int mp4_validate_moof_track(const uint8_t *buf, uint64_t buf_file_off,
                                   const struct mp4_box *moof,
                                   const struct mp4_demux *m,
                                   uint32_t max_frag_samples,
                                   uint32_t *out_total) {
  size_t mpos = moof->payload_off, mend = moof->next_off;
  struct mp4_box mb;
  uint32_t total = 0u;
  while (mpos < mend) {
    if (!mp4_read_box_internal(buf, mpos, mend, &mb)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (mp4_eq4(mb.type, "traf")) {
      size_t tpos = mb.payload_off, tend = mb.next_off;
      struct mp4_box tb;
      uint64_t base_off = buf_file_off + moof->box_off;
      uint32_t def_sz = m->trex_default_size;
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
          if (fl & 0x000002u) { if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA; p += 4u; }
          if (fl & 0x000008u) { if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA; p += 4u; }
          if (fl & 0x000010u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            def_sz = mp4_u32be(buf + tb.payload_off + p);
            p += 4u;
          }
          if (fl & 0x000020u) { if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA; }
        } else if (mp4_eq4(tb.type, "tfdt")) {
          if (tb.payload_len < 8u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
          uint8_t ver = buf[tb.payload_off];
          if (ver > 1u || (ver == 1u && tb.payload_len < 12u)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
        } else if (mp4_eq4(tb.type, "trun")) {
          if (!have_tfhd || tb.payload_len < 8u || buf[tb.payload_off] > 1u)
            return CAPY_VIDEO_ERR_CORRUPT_DATA;
          uint32_t fl = mp4_u32be(buf + tb.payload_off) & 0x00FFFFFFu;
          uint32_t scnt = mp4_u32be(buf + tb.payload_off + 4u);
          size_t p = 8u;
          if (fl & 0x000001u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            int64_t delta = (int32_t)mp4_u32be(buf + tb.payload_off + p);
            if ((delta < 0 && base_off < (uint64_t)-delta) ||
                (delta > 0 && base_off > UINT64_MAX - (uint64_t)delta))
              return CAPY_VIDEO_ERR_CORRUPT_DATA;
            p += 4u;
          }
          if (fl & 0x000004u) {
            if (tb.payload_len - p < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
            p += 4u;
          }
          unsigned fields = !!(fl & 0x100u) + !!(fl & 0x200u) +
                            !!(fl & 0x400u) + !!(fl & 0x800u);
          if (fields && scnt > (tb.payload_len - p) / (4u * fields))
            return CAPY_VIDEO_ERR_CORRUPT_DATA;
          if (scnt > max_frag_samples - total) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
          if (!(fl & 0x000200u) && scnt > 0u && def_sz == 0u)
            return CAPY_VIDEO_ERR_CORRUPT_DATA;
          total += scnt;
        }
        tpos = tb.next_off;
      }
    }
    mpos = mb.next_off;
  }
  if (out_total) *out_total = total;
  return CAPY_VIDEO_OK;
}

/* Fill up to MP4_STREAM_MAX_FRAG_SAMPLES entries for one track from a moof,
 * saving exact mid-trun / mid-traf resume state for fragments >256 samples. */
static int mp4_fill_batch_from_moof(const uint8_t *win, size_t win_len,
                                    uint64_t win_file_off,
                                    const struct mp4_demux *m,
                                    struct mp4_frag_resume *res,
                                    struct mp4_stream_sample *cache,
                                    uint32_t *out_count) {
  size_t moof_rel = (size_t)(res->moof_file_offset - win_file_off);
  size_t moof_size = (size_t)(res->moof_end_offset - res->moof_file_offset);
  const uint8_t *mbuf = win + moof_rel;
  uint32_t ts = m->timescale ? m->timescale : 1000u;
  uint32_t count = 0u;
  struct mp4_box mb, tb;
  (void)win_len;

  while (res->traf_off < moof_size && count < MP4_STREAM_MAX_FRAG_SAMPLES) {
    if (res->traf_end == 0u) {
      if (!mp4_read_box_internal(mbuf, res->traf_off, moof_size, &mb))
        return CAPY_VIDEO_ERR_CORRUPT_DATA;
      if (!mp4_eq4(mb.type, "traf")) {
        res->traf_off = mb.next_off;
        continue;
      }
      res->traf_end = mb.next_off;
      res->trun_pos = mb.payload_off;
      res->have_tfhd = 0;
      res->track_matched = 0;
      res->base_off = res->moof_file_offset;
      res->cur_off = res->base_off;
      res->dts_ts = 0u;
      res->def_dur = m->trex_default_dur;
      res->def_sz = m->trex_default_size;
      res->def_fl = m->trex_default_flags;
      res->in_trun = 0;
    }

    while (res->trun_pos < res->traf_end && count < MP4_STREAM_MAX_FRAG_SAMPLES) {
      if (!res->in_trun) {
        if (!mp4_read_box_internal(mbuf, res->trun_pos, res->traf_end, &tb))
          return CAPY_VIDEO_ERR_CORRUPT_DATA;
        if (mp4_eq4(tb.type, "tfhd")) {
          uint32_t fl = mp4_u32be(mbuf + tb.payload_off) & 0x00FFFFFFu;
          uint32_t tid = mp4_u32be(mbuf + tb.payload_off + 4u);
          size_t p = 8u;
          if (m->track_id != 0u && tid != m->track_id) {
            res->trun_pos = res->traf_end;
            break;
          }
          res->have_tfhd = 1;
          res->track_matched = 1;
          if (fl & 0x000001u) { res->base_off = mp4_u64be(mbuf + tb.payload_off + p); p += 8u; }
          res->cur_off = res->base_off;
          if (fl & 0x000002u) p += 4u;
          if (fl & 0x000008u) { res->def_dur = mp4_u32be(mbuf + tb.payload_off + p); p += 4u; }
          if (fl & 0x000010u) { res->def_sz = mp4_u32be(mbuf + tb.payload_off + p); p += 4u; }
          if (fl & 0x000020u) { res->def_fl = mp4_u32be(mbuf + tb.payload_off + p); }
          res->trun_pos = tb.next_off;
          continue;
        } else if (mp4_eq4(tb.type, "tfdt")) {
          uint8_t ver = mbuf[tb.payload_off];
          res->dts_ts = ver ? mp4_u64be(mbuf + tb.payload_off + 4u)
                            : mp4_u32be(mbuf + tb.payload_off + 4u);
          res->trun_pos = tb.next_off;
          continue;
        } else if (mp4_eq4(tb.type, "trun")) {
          uint32_t fl = mp4_u32be(mbuf + tb.payload_off) & 0x00FFFFFFu;
          uint32_t scnt = mp4_u32be(mbuf + tb.payload_off + 4u);
          size_t p = 8u;
          res->trun_ver = mbuf[tb.payload_off];
          res->trun_flags = fl;
          res->trun_scnt = scnt;
          res->trun_si = 0u;
          res->trun_first_fl = res->def_fl;
          if (fl & 0x000001u) {
            int64_t delta = (int32_t)mp4_u32be(mbuf + tb.payload_off + p);
            res->cur_off = delta < 0 ? res->base_off - (uint64_t)-delta
                                     : res->base_off + (uint64_t)delta;
            p += 4u;
          }
          if (fl & 0x000004u) {
            res->trun_first_fl = mp4_u32be(mbuf + tb.payload_off + p);
            p += 4u;
          }
          res->trun_data_p = tb.payload_off + p;
          res->in_trun = 1;
        } else {
          res->trun_pos = tb.next_off;
          continue;
        }
      }

      while (res->trun_si < res->trun_scnt && count < MP4_STREAM_MAX_FRAG_SAMPLES) {
        uint32_t fl = res->trun_flags;
        uint32_t sdur = res->def_dur, ssz = res->def_sz;
        uint32_t sfl = res->trun_si == 0u ? res->trun_first_fl : res->def_fl;
        int64_t cto = 0;
        size_t p = res->trun_data_p;
        struct mp4_stream_sample *dst = &cache[count];
        if (fl & 0x000100u) { sdur = mp4_u32be(mbuf + p); p += 4u; }
        if (fl & 0x000200u) { ssz = mp4_u32be(mbuf + p); p += 4u; }
        if (fl & 0x000400u) { sfl = mp4_u32be(mbuf + p); p += 4u; }
        if (fl & 0x000800u) {
          cto = mp4_u32be(mbuf + p);
          if (res->trun_ver == 1u) cto = (int32_t)cto;
          p += 4u;
        }
        if (ssz == 0u || res->cur_off > UINT64_MAX - ssz ||
            res->dts_ts > UINT64_MAX - sdur)
          return CAPY_VIDEO_ERR_CORRUPT_DATA;
        dst->file_offset = res->cur_off;
        dst->size = ssz;
        dst->duration_ms = mp4_ts_to_ms_internal(sdur, ts, m->default_delay_ms);
        dst->is_keyframe = !(sfl & 0x00010000u);
        if (!mp4_timestamps_internal(m, res->dts_ts, cto, &dst->dts_ms, &dst->pts_ms))
          return CAPY_VIDEO_ERR_CORRUPT_DATA;
        res->trun_data_p = p;
        res->cur_off += ssz;
        res->dts_ts += sdur;
        res->trun_si++;
        res->frag_total_samples++;
        count++;
      }

      if (res->trun_si >= res->trun_scnt) {
        if (!mp4_read_box_internal(mbuf, res->trun_pos, res->traf_end, &tb))
          return CAPY_VIDEO_ERR_CORRUPT_DATA;
        res->in_trun = 0;
        res->trun_pos = tb.next_off;
      }
    }

    if (res->trun_pos >= res->traf_end) {
      res->traf_off = res->traf_end;
      res->traf_end = 0u;
    }
  }

  if (res->traf_off >= moof_size) {
    res->parse_file_offset = res->moof_end_offset;
    res->in_moof = 0;
    res->frag_total_samples = 0u;
  }
  *out_count = count;
  return CAPY_VIDEO_OK;
}

void mp4_sync_parse_offset_internal(struct mp4_stream *s) {
  if (s->has_video && s->has_audio) {
    s->parse_file_offset = s->v_res.parse_file_offset < s->a_res.parse_file_offset
                               ? s->v_res.parse_file_offset
                               : s->a_res.parse_file_offset;
  } else if (s->has_video) {
    s->parse_file_offset = s->v_res.parse_file_offset;
  } else if (s->has_audio) {
    s->parse_file_offset = s->a_res.parse_file_offset;
  }
}

int mp4_advance_track_frag_internal(struct mp4_stream *s, const uint8_t *win,
                                  size_t win_len, uint64_t win_file_off,
                                  const struct mp4_demux *m,
                                  struct mp4_frag_resume *res,
                                  struct mp4_stream_sample *cache,
                                  uint32_t *out_count, uint32_t *out_cursor) {
  uint32_t max_fs = s->max_frag_samples ? s->max_frag_samples
                                        : MP4_STREAM_DEFAULT_MAX_FRAG_SAMPLES;
  if (res->in_moof) {
    uint64_t need_len = res->moof_end_offset - res->moof_file_offset;
    if (res->moof_file_offset < win_file_off || need_len > win_len ||
        res->moof_file_offset - win_file_off > win_len - (size_t)need_len) {
      s->need_file_offset = res->moof_file_offset;
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    uint32_t cnt = 0u;
    int rc = mp4_fill_batch_from_moof(win, win_len, win_file_off, m, res, cache, &cnt);
    if (rc != CAPY_VIDEO_OK) return mp4_stream_fail_internal(s, rc, CAPY_VIDEO_STREAM_INVALID);
    *out_count = cnt;
    *out_cursor = 0u;
    mp4_sync_parse_offset_internal(s);
    return CAPY_VIDEO_OK;
  }

  uint64_t scan_off = res->parse_file_offset;
  if (scan_off < win_file_off) {
    if (s->first_moof_offset != 0u) {
      s->need_file_offset = scan_off;
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    scan_off = win_file_off;
  }
  if (scan_off >= win_file_off + (uint64_t)win_len) {
    if (s->at_eof || (s->total_file_size > 0u && scan_off >= s->total_file_size)) {
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
    }
    s->need_file_offset = scan_off;
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
  }

  size_t pos = (size_t)(scan_off - win_file_off);
  while (pos < win_len) {
    struct mp4_box top;
    uint64_t dsz = 0u;
    int brc = mp4_read_box_status_internal(win, pos, win_len, &top, &dsz);
    if (brc < 0) return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
    if (brc == 0) {
      if (s->at_eof) {
        return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
      }
      s->need_file_offset = win_file_off + (uint64_t)pos;
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
    }
    if (mp4_eq4(top.type, "moof")) {
      uint32_t total = 0u, cnt = 0u;
      struct mp4_frag_resume next_res;
      int rc = mp4_validate_moof_track(win, win_file_off, &top, m, max_fs, &total);
      if (rc != CAPY_VIDEO_OK) {
        int st = (rc == CAPY_VIDEO_ERR_RESOURCE_LIMIT) ? CAPY_VIDEO_STREAM_QUOTA
                                                       : CAPY_VIDEO_STREAM_INVALID;
        return mp4_stream_fail_internal(s, rc, st);
      }
      if (s->first_moof_offset == 0u)
        s->first_moof_offset = win_file_off + (uint64_t)top.box_off;
      if (total == 0u) {
        res->parse_file_offset = win_file_off + (uint64_t)top.next_off;
        mp4_sync_parse_offset_internal(s);
        pos = top.next_off;
        continue;
      }
      mp4_zero_bytes_internal(&next_res, sizeof(next_res));
      next_res.parse_file_offset = win_file_off + (uint64_t)top.box_off;
      next_res.in_moof = 1;
      next_res.moof_file_offset = win_file_off + (uint64_t)top.box_off;
      next_res.moof_end_offset = win_file_off + (uint64_t)top.next_off;
      next_res.traf_off = top.payload_off - top.box_off;
      rc = mp4_fill_batch_from_moof(win, win_len, win_file_off, m, &next_res, cache, &cnt);
      if (rc != CAPY_VIDEO_OK) return mp4_stream_fail_internal(s, rc, CAPY_VIDEO_STREAM_INVALID);
      *res = next_res;
      *out_count = cnt;
      *out_cursor = 0u;
      mp4_sync_parse_offset_internal(s);
      s->last_status = CAPY_VIDEO_STREAM_OK;
      return CAPY_VIDEO_OK;
    } else if (mp4_eq4(top.type, "sidx")) {
      mp4_parse_sidx_internal(win, top.payload_off, top.payload_len,
                     win_file_off + (uint64_t)top.next_off, s);
    }
    res->parse_file_offset = win_file_off + (uint64_t)top.next_off;
    mp4_sync_parse_offset_internal(s);
    if (top.next_off <= pos)
      return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_CORRUPT_DATA, CAPY_VIDEO_STREAM_INVALID);
    pos = top.next_off;
  }

  if (s->at_eof || (s->total_file_size > 0u && res->parse_file_offset >= s->total_file_size)) {
    return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_EOF, CAPY_VIDEO_STREAM_EOF);
  }
  s->need_file_offset = res->parse_file_offset;
  return mp4_stream_fail_internal(s, CAPY_VIDEO_ERR_TRUNCATED_DATA, CAPY_VIDEO_STREAM_NEED_DATA);
}

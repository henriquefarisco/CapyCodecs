#include "h264_internal.h"

static void h264_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < n; ++i) p[i] = 0u;
}

static void h264_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

static void build_ref_list(struct h264_dec *dec, const struct h264_slice_hdr *sh) {
  uint32_t i, j, cnt = 0u;
  uint32_t idxs[H264_MAX_REFS];
  for (i = 0u; i < dec->dpb_cap; ++i) {
    if (dec->dpb[i].valid) idxs[cnt++] = i;
  }
  /* Sort newest (largest age) first: default short-term L0 order */
  for (i = 0u; i < cnt; ++i) {
    for (j = i + 1u; j < cnt; ++j) {
      if (dec->dpb[idxs[j]].age > dec->dpb[idxs[i]].age) {
        uint32_t t = idxs[i];
        idxs[i] = idxs[j];
        idxs[j] = t;
      }
    }
  }
  for (i = 0u; i < cnt; ++i) dec->ref_l0[i] = &dec->dpb[idxs[i]];
  dec->ref_l0_count = cnt;

  if (sh->has_ref_reorder && cnt > 1u) {
    for (i = 0u; i < sh->reorder_count && i < cnt; ++i) {
      uint32_t want = sh->reorder_pic_num[i];
      for (j = i; j < cnt; ++j) {
        if (dec->ref_l0[j]->frame_num == want) {
          const struct h264_frame *rf = dec->ref_l0[j];
          uint32_t k;
          for (k = j; k > i; --k) dec->ref_l0[k] = dec->ref_l0[k - 1u];
          dec->ref_l0[i] = rf;
          break;
        }
      }
    }
  }
}

static void store_ref_frame(struct h264_dec *dec, const struct h264_slice_hdr *sh) {
  uint32_t slot = 0u, i;
  size_t y_sz = (size_t)dec->pic_w * (size_t)dec->pic_h;
  size_t uv_sz = (size_t)dec->uv_w * (size_t)dec->uv_h;
  if (dec->dpb_cap == 0u || sh->nal_ref_idc == 0u) return;
  if (sh->nal_unit_type == H264_NAL_IDR_SLICE || sh->has_mmco_reset) {
    for (i = 0u; i < dec->dpb_cap; ++i) dec->dpb[i].valid = 0;
  }
  {
    uint32_t oldest_age = 0xFFFFFFFFu;
    int found_empty = 0;
    for (i = 0u; i < dec->dpb_cap; ++i) {
      if (!dec->dpb[i].valid) {
        slot = i;
        found_empty = 1;
        break;
      }
      if (dec->dpb[i].age < oldest_age) {
        oldest_age = dec->dpb[i].age;
        slot = i;
      }
    }
    (void)found_empty;
  }
  h264_copy(dec->dpb[slot].y, dec->cur.y, y_sz);
  h264_copy(dec->dpb[slot].cb, dec->cur.cb, uv_sz);
  h264_copy(dec->dpb[slot].cr, dec->cur.cr, uv_sz);
  dec->dpb[slot].valid = 1;
  dec->dpb[slot].frame_num = sh->frame_num;
  dec->dpb[slot].age = ++dec->frame_counter;
}

static int alloc_dec_buffers(struct h264_dec *dec, const struct h264_sps *sps,
                             const struct capy_image_allocator *alloc,
                             const struct capy_video_limits *lim,
                             int need_refs) {
  size_t mb_cnt, mbs_bytes, y_sz, uv_sz, yuv_sz, total_tmp;
  uint32_t refs, i;
  if (sps->width > lim->max_width || sps->height > lim->max_height) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }
  if ((size_t)sps->width * (size_t)sps->height * sizeof(uint32_t) >
      lim->max_output_bytes) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }
  if (dec->allocated && dec->mb_w == sps->mb_width && dec->mb_h == sps->mb_height) {
    return CAPY_VIDEO_OK;
  }
  dec->mb_w = sps->mb_width;
  dec->mb_h = sps->mb_height;
  dec->pic_w = dec->mb_w * 16u;
  dec->pic_h = dec->mb_h * 16u;
  dec->uv_w = dec->mb_w * 8u;
  dec->uv_h = dec->mb_h * 8u;
  mb_cnt = (size_t)dec->mb_w * (size_t)dec->mb_h;
  mbs_bytes = mb_cnt * sizeof(struct h264_mb_state);
  y_sz = (size_t)dec->pic_w * (size_t)dec->pic_h;
  uv_sz = (size_t)dec->uv_w * (size_t)dec->uv_h;
  yuv_sz = y_sz + 2u * uv_sz;

  refs = need_refs ? (sps->max_num_ref_frames > 0u ? sps->max_num_ref_frames : 1u) : 0u;
  if (refs > H264_MAX_REFS) refs = H264_MAX_REFS;
  while (refs > 1u &&
         mbs_bytes + (size_t)(refs + 1u) * yuv_sz > lim->max_temporary_bytes) {
    refs--;
  }
  total_tmp = mbs_bytes + (size_t)(refs + 1u) * yuv_sz;
  if (total_tmp > lim->max_temporary_bytes) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;

  dec->mbs = (struct h264_mb_state *)alloc->alloc(mbs_bytes, alloc->user_data);
  if (!dec->mbs) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  dec->cur.y = (uint8_t *)alloc->alloc(yuv_sz, alloc->user_data);
  if (!dec->cur.y) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  dec->cur.cb = dec->cur.y + y_sz;
  dec->cur.cr = dec->cur.cb + uv_sz;
  dec->cur.valid = 1;
  h264_zero(dec->cur.y, yuv_sz);

  dec->dpb_cap = refs;
  for (i = 0u; i < refs; ++i) {
    dec->dpb[i].y = (uint8_t *)alloc->alloc(yuv_sz, alloc->user_data);
    if (!dec->dpb[i].y) {
      dec->dpb_cap = i;
      break;
    }
    dec->dpb[i].cb = dec->dpb[i].y + y_sz;
    dec->dpb[i].cr = dec->dpb[i].cb + uv_sz;
    dec->dpb[i].valid = 0;
  }
  dec->allocated = 1;
  return CAPY_VIDEO_OK;
}

static void free_dec_buffers(struct h264_dec *dec,
                             const struct capy_image_allocator *alloc) {
  uint32_t i;
  if (!dec || !alloc || !alloc->free) return;
  if (dec->mbs) alloc->free(dec->mbs, alloc->user_data);
  if (dec->cur.y) alloc->free(dec->cur.y, alloc->user_data);
  for (i = 0u; i < dec->dpb_cap; ++i) {
    if (dec->dpb[i].y) alloc->free(dec->dpb[i].y, alloc->user_data);
  }
  dec->mbs = 0;
  dec->cur.y = 0;
  dec->dpb_cap = 0u;
  dec->allocated = 0;
}


static int decode_slice_nal(struct h264_dec *dec, const uint8_t *nal,
                            size_t len,
                            const struct capy_image_allocator *alloc,
                            const struct capy_video_limits *lim, int need_refs,
                            struct h264_slice_hdr *last_sh) {
  struct h264_bs bs;
  struct h264_slice_hdr sh;
  const struct h264_sps *sps = 0;
  const struct h264_pps *pps = 0;
  uint32_t total_mbs;
  int rc;

  if (len < 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  h264_bs_init(&bs, nal + 1u, len - 1u);
  rc = h264_parse_slice_header(&bs, nal[0], dec->sps, dec->pps, &sh, &sps, &pps);
  if (rc != CAPY_VIDEO_OK) return rc;
  dec->active_sps = sps;
  dec->active_pps = pps;
  rc = alloc_dec_buffers(dec, sps, alloc, lim, need_refs);
  if (rc != CAPY_VIDEO_OK) return rc;

  total_mbs = dec->mb_w * dec->mb_h;
  if (sh.first_mb_in_slice >= total_mbs) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (sh.first_mb_in_slice == 0u) {
    dec->cur_slice_id = 1u;
  } else {
    dec->cur_slice_id = (uint8_t)((dec->cur_slice_id + 1u) | 1u);
  }
  if (sh.slice_type == H264_SLICE_P) build_ref_list(dec, &sh);

  rc = h264_decode_slice_mbs(dec, &bs, &sh);
  if (rc != CAPY_VIDEO_OK) return rc;
  *last_sh = sh;
  return CAPY_VIDEO_OK;
}
static void store_sps_pps(struct h264_dec *dec, const uint8_t *nal, size_t len) {
  uint8_t nt = nal[0] & 0x1Fu;
  if (nt == H264_NAL_SPS) {
    struct h264_sps s;
    if (h264_parse_sps(nal, len, &s) == CAPY_VIDEO_OK) {
      dec->sps[s.sps_id % H264_MAX_SPS] = s;
    }
  } else if (nt == H264_NAL_PPS) {
    struct h264_pps p;
    if (h264_parse_pps(nal, len, &p) == CAPY_VIDEO_OK) {
      dec->pps[p.pps_id % H264_MAX_PPS] = p;
    }
  }
}

static int finalize_output_frame(struct h264_dec *dec, uint32_t frame_index,
                                 uint32_t delay_ms,
                                 const struct capy_image_allocator *alloc,
                                 struct capy_video_frame *out_frame) {
  size_t out_bytes;
  uint32_t *px;
  if (!dec->active_sps || !dec->allocated) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out_bytes = (size_t)dec->active_sps->width * (size_t)dec->active_sps->height *
              sizeof(uint32_t);
  px = (uint32_t *)alloc->alloc(out_bytes, alloc->user_data);
  if (!px) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  h264_yuv420_to_argb32(&dec->cur, dec->active_sps, px);
  out_frame->width = dec->active_sps->width;
  out_frame->height = dec->active_sps->height;
  out_frame->delay_ms = delay_ms > 0u ? delay_ms : 40u;
  out_frame->index = frame_index;
  out_frame->pixels = px;
  out_frame->allocator = *alloc;
  return CAPY_VIDEO_OK;
}

int h264_annexb_detect(const uint8_t *data, size_t size) {
  size_t pos = 0u;
  const uint8_t *nal = 0;
  size_t nlen = 0u;
  int nals = 0;
  if (!data || size < 8u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  if (!(data[0] == 0x00u && data[1] == 0x00u &&
        (data[2] == 0x01u || (data[2] == 0x00u && data[3] == 0x01u)))) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  while (nals < 16 && h264_next_annexb_nal(data, size, &pos, &nal, &nlen)) {
    uint8_t nt = nal[0] & 0x1Fu;
    if ((nal[0] & 0x80u) != 0u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
    if (nt == H264_NAL_SPS) {
      struct h264_sps s;
      if (h264_parse_sps(nal, nlen, &s) == CAPY_VIDEO_OK) return CAPY_VIDEO_OK;
    }
    nals++;
  }
  return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
}

static int is_new_pic_nal(const uint8_t *nal, size_t nlen, int *is_idr) {
  uint8_t nt = nal[0] & 0x1Fu;
  struct h264_bs bs;
  uint32_t first_mb;
  *is_idr = (nt == H264_NAL_IDR_SLICE) ? 1 : 0;
  if (nt != H264_NAL_SLICE && nt != H264_NAL_IDR_SLICE) return 0;
  if (nlen < 2u) return 0;
  h264_bs_init(&bs, nal + 1u, nlen - 1u);
  first_mb = h264_bs_read_ue(&bs);
  return (!bs.error && first_mb == 0u) ? 1 : 0;
}

int h264_annexb_probe(const uint8_t *data, size_t size,
                      const struct capy_video_limits *lim,
                      struct capy_video_info *out_info) {
  size_t pos = 0u;
  const uint8_t *nal = 0;
  size_t nlen = 0u;
  struct h264_sps sps;
  int have_sps = 0;
  uint32_t frames = 0u;

  sps.valid = 0;
  while (h264_next_annexb_nal(data, size, &pos, &nal, &nlen)) {
    uint8_t nt = nal[0] & 0x1Fu;
    int idr = 0;
    if (nt == H264_NAL_SPS && !have_sps) {
      int rc = h264_parse_sps(nal, nlen, &sps);
      if (rc != CAPY_VIDEO_OK) return rc;
      have_sps = 1;
    } else if (is_new_pic_nal(nal, nlen, &idr)) {
      if (frames < lim->max_frames) frames++;
    }
  }
  if (!have_sps || frames == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (sps.width > lim->max_width || sps.height > lim->max_height) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }
  out_info->format = CAPY_VIDEO_FORMAT_ANNEXB_H264;
  out_info->width = sps.width;
  out_info->height = sps.height;
  out_info->fps_num = sps.fps_num;
  out_info->fps_den = sps.fps_den;
  out_info->frame_count = frames;
  out_info->default_delay_ms =
      sps.fps_num ? (uint32_t)(((uint64_t)sps.fps_den * 1000u) / sps.fps_num) : 40u;
  if (out_info->default_delay_ms == 0u) out_info->default_delay_ms = 40u;
  return CAPY_VIDEO_OK;
}

int h264_annexb_decode_frame(const uint8_t *data, size_t size,
                             uint32_t frame_index,
                             const struct capy_image_allocator *alloc,
                             const struct capy_video_limits *lim,
                             struct capy_video_frame *out_frame) {
  struct h264_dec *dec;
  size_t pos = 0u;
  const uint8_t *nal = 0;
  size_t nlen = 0u;
  uint32_t cur_pic = 0u, kf_pic = 0u, pic_i = 0u;
  int have_slice = 0, rc = CAPY_VIDEO_ERR_EOF;
  struct h264_slice_hdr last_sh;

  /* Pass 1: find nearest preceding IDR <= frame_index */
  while (h264_next_annexb_nal(data, size, &pos, &nal, &nlen)) {
    int idr = 0;
    if (is_new_pic_nal(nal, nlen, &idr)) {
      if (idr && cur_pic <= frame_index) kf_pic = cur_pic;
      cur_pic++;
    }
  }
  if (frame_index >= cur_pic) return CAPY_VIDEO_ERR_EOF;
  if (frame_index - kf_pic > H264_MAX_GOP_DECODE) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }

  dec = (struct h264_dec *)alloc->alloc(sizeof(*dec), alloc->user_data);
  if (!dec) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  h264_zero(dec, sizeof(*dec));
  h264_zero(&last_sh, sizeof(last_sh));

  pos = 0u;
  pic_i = 0u;
  while (h264_next_annexb_nal(data, size, &pos, &nal, &nlen)) {
    uint8_t nt = nal[0] & 0x1Fu;
    if (nt == H264_NAL_SPS || nt == H264_NAL_PPS) {
      store_sps_pps(dec, nal, nlen);
      continue;
    }
    if (nt == H264_NAL_SLICE || nt == H264_NAL_IDR_SLICE) {
      int idr = 0;
      int new_pic = is_new_pic_nal(nal, nlen, &idr);
      if (new_pic) {
        if (have_slice) {
          h264_deblock_frame(dec, &last_sh);
          if (pic_i - 1u == frame_index) {
            uint32_t dms = (dec->active_sps && dec->active_sps->fps_num)
                               ? (uint32_t)(((uint64_t)dec->active_sps->fps_den *
                                             1000u) /
                                            dec->active_sps->fps_num)
                               : 40u;
            rc = finalize_output_frame(dec, frame_index, dms, alloc, out_frame);
            free_dec_buffers(dec, alloc);
            if (alloc->free) alloc->free(dec, alloc->user_data);
            return rc;
          }
          store_ref_frame(dec, &last_sh);
          have_slice = 0;
        }
        pic_i++;
      }
      if (pic_i > kf_pic && pic_i <= frame_index + 1u) {
        rc = decode_slice_nal(dec, nal, nlen, alloc, lim,
                              frame_index > kf_pic ? 1 : 0, &last_sh);
        if (rc != CAPY_VIDEO_OK) {
          free_dec_buffers(dec, alloc);
          if (alloc->free) alloc->free(dec, alloc->user_data);
          return rc;
        }
        have_slice = 1;
      }
    }
  }
  if (have_slice && pic_i - 1u == frame_index) {
    uint32_t dms = (dec->active_sps && dec->active_sps->fps_num)
                       ? (uint32_t)(((uint64_t)dec->active_sps->fps_den * 1000u) /
                                    dec->active_sps->fps_num)
                       : 40u;
    h264_deblock_frame(dec, &last_sh);
    rc = finalize_output_frame(dec, frame_index, dms, alloc, out_frame);
  } else {
    rc = CAPY_VIDEO_ERR_EOF;
  }
  free_dec_buffers(dec, alloc);
  if (alloc->free) alloc->free(dec, alloc->user_data);
  return rc;
}

int h264_mp4_decode_frame(const uint8_t *data, size_t size,
                          const struct mp4_demux *mp4, uint32_t frame_index,
                          const struct capy_image_allocator *alloc,
                          const struct capy_video_limits *lim,
                          struct capy_video_frame *out_frame) {
  struct h264_dec *dec;
  uint32_t kf, idx, i;
  uint32_t target_delay = mp4->default_delay_ms;
  int rc = CAPY_VIDEO_ERR_CORRUPT_DATA;

  if (frame_index >= mp4->sample_count) return CAPY_VIDEO_ERR_EOF;
  kf = mp4_find_keyframe(data, size, mp4, frame_index);
  if (frame_index - kf > H264_MAX_GOP_DECODE) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }

  dec = (struct h264_dec *)alloc->alloc(sizeof(*dec), alloc->user_data);
  if (!dec) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  h264_zero(dec, sizeof(*dec));

  for (i = 0u; i < mp4->sps_count; ++i) {
    store_sps_pps(dec, data + mp4->sps[i].offset, mp4->sps[i].size);
  }
  for (i = 0u; i < mp4->pps_count; ++i) {
    store_sps_pps(dec, data + mp4->pps[i].offset, mp4->pps[i].size);
  }

  for (idx = kf; idx <= frame_index; ++idx) {
    struct mp4_sample_info samp;
    size_t npos = 0u;
    const uint8_t *nal = 0;
    size_t nlen = 0u;
    struct h264_slice_hdr last_sh;
    int got_slice = 0;

    rc = mp4_get_sample(data, size, mp4, idx, &samp);
    if (rc != CAPY_VIDEO_OK) break;
    target_delay = samp.duration_ms;
    h264_zero(&last_sh, sizeof(last_sh));

    while (h264_next_avcc_nal(data + samp.offset, samp.size, &npos,
                              mp4->nal_length_size, &nal, &nlen)) {
      uint8_t nt = nal[0] & 0x1Fu;
      if (nt == H264_NAL_SPS || nt == H264_NAL_PPS) {
        store_sps_pps(dec, nal, nlen);
      } else if (nt == H264_NAL_SLICE || nt == H264_NAL_IDR_SLICE) {
        rc = decode_slice_nal(dec, nal, nlen, alloc, lim,
                              frame_index > kf ? 1 : 0, &last_sh);
        if (rc != CAPY_VIDEO_OK) goto cleanup;
        got_slice = 1;
      }
    }
    if (!got_slice) {
      rc = CAPY_VIDEO_ERR_CORRUPT_DATA;
      goto cleanup;
    }
    h264_deblock_frame(dec, &last_sh);
    if (idx < frame_index) store_ref_frame(dec, &last_sh);
  }

  if (rc == CAPY_VIDEO_OK) {
    rc = finalize_output_frame(dec, frame_index, target_delay, alloc, out_frame);
  }
cleanup:
  free_dec_buffers(dec, alloc);
  if (alloc->free) alloc->free(dec, alloc->user_data);
  return rc;
}

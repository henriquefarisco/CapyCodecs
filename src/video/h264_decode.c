#include "internal/h264_internal.h"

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

static int32_t compute_poc(struct h264_dec *dec, const struct h264_sps *sps,
                           struct h264_slice_hdr *sh) {
  if (sh->nal_unit_type == H264_NAL_IDR_SLICE) {
    dec->prev_poc_msb = 0;
    dec->prev_poc_lsb = 0u;
    dec->prev_has_mmco5 = 0;
    sh->pic_order_cnt = 0;
    return 0;
  }
  if (sps->poc_type == 0u) {
    int32_t max_lsb = (int32_t)(1u << sps->log2_max_poc_lsb);
    int32_t half_lsb = max_lsb >> 1;
    int32_t prev_msb = dec->prev_has_mmco5 ? 0 : dec->prev_poc_msb;
    int32_t prev_lsb = dec->prev_has_mmco5 ? 0 : (int32_t)dec->prev_poc_lsb;
    int32_t cur_lsb = (int32_t)sh->poc_lsb;
    int32_t msb;
    if (cur_lsb < prev_lsb && (prev_lsb - cur_lsb) >= half_lsb) msb = prev_msb + max_lsb;
    else if (cur_lsb > prev_lsb && (cur_lsb - prev_lsb) > half_lsb) msb = prev_msb - max_lsb;
    else msb = prev_msb;
    sh->pic_order_cnt = msb + cur_lsb;
    return sh->pic_order_cnt;
  }
  sh->pic_order_cnt = (int32_t)(sh->frame_num * 2u);
  return sh->pic_order_cnt;
}

static void apply_ref_reorder(const struct h264_dec *dec,
                              const struct h264_frame **list,
                              uint32_t *cnt_io, uint32_t num_active,
                              const uint32_t *pics, uint8_t rcnt) {
  uint32_t cnt = *cnt_io;
  uint32_t i, j, k;
  if (num_active == 0u || num_active > H264_MAX_REFS) {
    if (num_active > H264_MAX_REFS) num_active = H264_MAX_REFS;
  }
  for (i = 0u; i < (uint32_t)rcnt && i < num_active; ++i) {
    const struct h264_frame *rf = 0;
    uint32_t want = pics[i];
    uint32_t top;
    for (j = 0u; j < dec->dpb_cap; ++j) {
      if (dec->dpb[j].valid && dec->dpb[j].is_ref &&
          dec->dpb[j].frame_num == want) {
        rf = &dec->dpb[j];
        break;
      }
    }
    if (!rf) continue;
    top = (cnt < num_active) ? cnt : num_active;
    if (top < H264_MAX_REFS) {
      for (k = top; k > i; --k) list[k] = list[k - 1u];
      top++;
    } else {
      for (k = top - 1u; k > i; --k) list[k] = list[k - 1u];
    }
    list[i] = rf;
    cnt = i + 1u;
    for (j = i + 1u; j < top; ++j) {
      if (list[j] != rf) list[cnt++] = list[j];
    }
  }
  if (cnt > num_active) cnt = num_active;
  *cnt_io = cnt;
}

static void build_ref_lists(struct h264_dec *dec, const struct h264_slice_hdr *sh) {
  uint32_t i, j, cnt = 0u;
  uint32_t idxs[H264_MAX_REFS];
  uint32_t l0_act = sh->num_ref_idx_l0_active;
  uint32_t l1_act = sh->num_ref_idx_l1_active;
  if (l0_act > H264_MAX_REFS) l0_act = H264_MAX_REFS;
  if (l1_act > H264_MAX_REFS) l1_act = H264_MAX_REFS;
  dec->ref_l0_count = 0u;
  dec->ref_l1_count = 0u;
  for (i = 0u; i < dec->dpb_cap; ++i) {
    if (dec->dpb[i].valid && dec->dpb[i].is_ref) idxs[cnt++] = i;
  }
  if (sh->slice_type == H264_SLICE_P) {
    /* Default P L0 order: newest (largest age) first */
    for (i = 0u; i < cnt; ++i) {
      for (j = i + 1u; j < cnt; ++j) {
        if (dec->dpb[idxs[j]].age > dec->dpb[idxs[i]].age) {
          uint32_t t = idxs[i]; idxs[i] = idxs[j]; idxs[j] = t;
        }
      }
    }
    for (i = 0u; i < cnt; ++i) dec->ref_l0[i] = &dec->dpb[idxs[i]];
    dec->ref_l0_count = cnt;
    if (sh->has_ref_reorder) {
      apply_ref_reorder(dec, dec->ref_l0, &dec->ref_l0_count, l0_act,
                        sh->reorder_pic_num, sh->reorder_count);
    } else if (dec->ref_l0_count > l0_act) {
      dec->ref_l0_count = l0_act;
    }
    return;
  }
  /* B-slice default L0/L1 order (ITU-T H.264 §8.2.4.2.3) */
  {
    uint32_t past[H264_MAX_REFS], fut[H264_MAX_REFS];
    uint32_t np = 0u, nf = 0u;
    for (i = 0u; i < cnt; ++i) {
      if (dec->dpb[idxs[i]].poc < sh->pic_order_cnt) past[np++] = idxs[i];
      else fut[nf++] = idxs[i];
    }
    for (i = 0u; i < np; ++i) {
      for (j = i + 1u; j < np; ++j) {
        if (dec->dpb[past[j]].poc > dec->dpb[past[i]].poc) {
          uint32_t t = past[i]; past[i] = past[j]; past[j] = t;
        }
      }
    }
    for (i = 0u; i < nf; ++i) {
      for (j = i + 1u; j < nf; ++j) {
        if (dec->dpb[fut[j]].poc < dec->dpb[fut[i]].poc) {
          uint32_t t = fut[i]; fut[i] = fut[j]; fut[j] = t;
        }
      }
    }
    for (i = 0u; i < np; ++i) dec->ref_l0[dec->ref_l0_count++] = &dec->dpb[past[i]];
    for (i = 0u; i < nf; ++i) dec->ref_l0[dec->ref_l0_count++] = &dec->dpb[fut[i]];
    for (i = 0u; i < nf; ++i) dec->ref_l1[dec->ref_l1_count++] = &dec->dpb[fut[i]];
    for (i = 0u; i < np; ++i) dec->ref_l1[dec->ref_l1_count++] = &dec->dpb[past[i]];
    if (dec->ref_l1_count > 1u && dec->ref_l0_count == dec->ref_l1_count) {
      int same = 1;
      for (i = 0u; i < dec->ref_l0_count; ++i) {
        if (dec->ref_l0[i] != dec->ref_l1[i]) { same = 0; break; }
      }
      if (same) {
        const struct h264_frame *tmp = dec->ref_l1[0];
        dec->ref_l1[0] = dec->ref_l1[1];
        dec->ref_l1[1] = tmp;
      }
    }
    if (sh->has_ref_reorder) {
      apply_ref_reorder(dec, dec->ref_l0, &dec->ref_l0_count, l0_act,
                        sh->reorder_pic_num, sh->reorder_count);
    } else if (dec->ref_l0_count > l0_act) {
      dec->ref_l0_count = l0_act;
    }
    if (sh->has_ref_reorder_l1) {
      apply_ref_reorder(dec, dec->ref_l1, &dec->ref_l1_count, l1_act,
                        sh->reorder_l1_pic_num, sh->reorder_l1_count);
    } else if (dec->ref_l1_count > l1_act) {
      dec->ref_l1_count = l1_act;
    }
    /* Precompute implicit bipred weights (§8.4.2.3.2) */
    for (i = 0u; i < dec->ref_l0_count && i < H264_MAX_REFS; ++i) {
      for (j = 0u; j < dec->ref_l1_count && j < H264_MAX_REFS; ++j) {
        int32_t tb = h264_clip_i32(sh->pic_order_cnt - dec->ref_l0[i]->poc, -128, 127);
        int32_t td = h264_clip_i32(dec->ref_l1[j]->poc - dec->ref_l0[i]->poc, -128, 127);
        int32_t w0 = 32, w1 = 32;
        if (td != 0) {
          int32_t at = td < 0 ? -td : td;
          int32_t tx = (16384 + (at >> 1)) / td;
          int32_t dsf = h264_clip_i32((tb * tx + 32) >> 6, -1024, 1023);
          int32_t cw1 = dsf >> 2;
          if (cw1 >= -64 && cw1 <= 128) { w1 = cw1; w0 = 64 - w1; }
        }
        dec->imp_w0[i][j] = (int16_t)w0;
        dec->imp_w1[i][j] = (int16_t)w1;
      }
    }
  }
}

static void save_col_info(const struct h264_dec *dec, struct h264_frame *dst) {
  uint32_t mbx, mby;
  uint32_t stride4 = dec->mb_w * 4u;
  if (!dst->col_mv_x || !dst->col_mv_y || !dst->col_ref_poc || !dst->col_is_intra)
    return;
  for (mby = 0u; mby < dec->mb_h; ++mby) {
    for (mbx = 0u; mbx < dec->mb_w; ++mbx) {
      const struct h264_mb_state *mb = &dec->mbs[mby * dec->mb_w + mbx];
      uint32_t x, y;
      for (y = 0u; y < 4u; ++y) {
        for (x = 0u; x < 4u; ++x) {
          size_t ci = ((size_t)mby * 4u + y) * stride4 + (size_t)mbx * 4u + x;
          if (mb->is_intra) {
            dst->col_is_intra[ci] = 1u;
            dst->col_mv_x[ci] = 0;
            dst->col_mv_y[ci] = 0;
            dst->col_ref_poc[ci] = 0;
          } else {
            int p8 = (int)(((y >> 1) << 1) | (x >> 1));
            int use_l = (mb->ref_idx[0][p8] >= 0) ? 0 : (mb->ref_idx[1][p8] >= 0 ? 1 : -1);
            if (use_l < 0) {
              dst->col_is_intra[ci] = 1u;
              dst->col_mv_x[ci] = 0;
              dst->col_mv_y[ci] = 0;
              dst->col_ref_poc[ci] = 0;
            } else {
              uint32_t ri = (uint32_t)mb->ref_idx[use_l][p8];
              const struct h264_frame *rf =
                  use_l ? (ri < dec->ref_l1_count ? dec->ref_l1[ri] : 0)
                        : (ri < dec->ref_l0_count ? dec->ref_l0[ri] : 0);
              dst->col_is_intra[ci] = (ri == 0u) ? 2u : 0u; /* bit0=intra, bit1=refIdx0 */
              dst->col_mv_x[ci] = mb->mv_x[use_l][y * 4u + x];
              dst->col_mv_y[ci] = mb->mv_y[use_l][y * 4u + x];
              dst->col_ref_poc[ci] = rf ? rf->poc : 0;
            }
          }
        }
      }
    }
  }
}

static void store_dpb_frame(struct h264_dec *dec, const struct h264_slice_hdr *sh,
                            uint32_t delay_ms, int mark_pending) {
  uint32_t slot = 0u, i;
  size_t y_sz = (size_t)dec->pic_w * (size_t)dec->pic_h;
  size_t uv_sz = (size_t)dec->uv_w * (size_t)dec->uv_h;
  int is_ref = (sh->nal_ref_idc != 0u);

  if (dec->dpb_cap == 0u) return;
  if (sh->nal_unit_type == H264_NAL_IDR_SLICE || sh->has_mmco_reset) {
    dec->gop_counter++;
    for (i = 0u; i < dec->dpb_cap; ++i) {
      dec->dpb[i].is_ref = 0;
      if (!dec->dpb[i].output_pending) dec->dpb[i].valid = 0;
    }
  }
  if (!is_ref && !mark_pending) return;

  /* ITU-T H.264 §8.2.5.4.1 MMCO=1: unmark specified short-term references
   * before applying sliding window / storing the current picture. */
  if (is_ref && sh->mmco_unmark_count > 0u) {
    uint32_t k;
    for (k = 0u; k < (uint32_t)sh->mmco_unmark_count; ++k) {
      uint32_t want = sh->mmco_unmark_pic_num[k];
      for (i = 0u; i < dec->dpb_cap; ++i) {
        if (dec->dpb[i].valid && dec->dpb[i].is_ref &&
            dec->dpb[i].frame_num == want) {
          dec->dpb[i].is_ref = 0;
          if (!dec->dpb[i].output_pending) dec->dpb[i].valid = 0;
          break;
        }
      }
    }
  }

  /* ITU-T H.264 §8.2.5.3 sliding window for reference frames */
  if (is_ref && sh->mmco_unmark_count == 0u &&
      dec->active_sps && dec->active_sps->max_num_ref_frames > 0u) {
    uint32_t max_r = (uint32_t)dec->active_sps->max_num_ref_frames;
    uint32_t ref_cnt = 0u;
    for (i = 0u; i < dec->dpb_cap; ++i) {
      if (dec->dpb[i].valid && dec->dpb[i].is_ref) ref_cnt++;
    }
    while (ref_cnt >= max_r) {
      uint32_t oldest_age = 0xFFFFFFFFu, victim = dec->dpb_cap;
      for (i = 0u; i < dec->dpb_cap; ++i) {
        if (dec->dpb[i].valid && dec->dpb[i].is_ref &&
            dec->dpb[i].age < oldest_age) {
          oldest_age = dec->dpb[i].age;
          victim = i;
        }
      }
      if (victim >= dec->dpb_cap) break;
      dec->dpb[victim].is_ref = 0;
      if (!dec->dpb[victim].output_pending) dec->dpb[victim].valid = 0;
      ref_cnt--;
    }
  }

  /* 1. Prefer completely free slot; 2. Evict oldest non-pending ref; 3. Oldest ref */
  {
    int found = 0;
    uint32_t oldest_age = 0xFFFFFFFFu;
    for (i = 0u; i < dec->dpb_cap; ++i) {
      if (!dec->dpb[i].valid || (!dec->dpb[i].is_ref && !dec->dpb[i].output_pending)) {
        slot = i; found = 1; break;
      }
    }
    if (!found) {
      for (i = 0u; i < dec->dpb_cap; ++i) {
        if (!dec->dpb[i].output_pending && dec->dpb[i].age < oldest_age) {
          oldest_age = dec->dpb[i].age; slot = i; found = 1;
        }
      }
    }
    if (!found) {
      for (i = 0u; i < dec->dpb_cap; ++i) {
        if (dec->dpb[i].age < oldest_age) { oldest_age = dec->dpb[i].age; slot = i; }
      }
    }
  }
  h264_copy(dec->dpb[slot].y, dec->cur.y, y_sz);
  h264_copy(dec->dpb[slot].cb, dec->cur.cb, uv_sz);
  h264_copy(dec->dpb[slot].cr, dec->cur.cr, uv_sz);
  save_col_info(dec, &dec->dpb[slot]);
  dec->dpb[slot].valid = 1;
  dec->dpb[slot].is_ref = is_ref;
  dec->dpb[slot].output_pending = mark_pending;
  dec->dpb[slot].frame_num = sh->frame_num;
  dec->dpb[slot].poc = sh->pic_order_cnt;
  dec->dpb[slot].delay_ms = delay_ms;
  dec->dpb[slot].pic_seq = ++dec->pic_seq_counter;
  dec->dpb[slot].gop_id = dec->gop_counter;
  dec->dpb[slot].age = ++dec->frame_counter;
  if (is_ref) {
    if (dec->active_sps && dec->active_sps->poc_type == 0u) {
      int32_t max_lsb = (int32_t)(1u << dec->active_sps->log2_max_poc_lsb);
      dec->prev_poc_msb = sh->pic_order_cnt - (int32_t)sh->poc_lsb;
      if (max_lsb > 0) dec->prev_poc_lsb = sh->poc_lsb;
    }
    dec->prev_has_mmco5 = sh->has_mmco_reset ? 1 : 0;
  }
}

static struct h264_frame *pick_lowest_poc_pending(struct h264_dec *dec,
                                                  uint32_t *out_count) {
  struct h264_frame *best = 0;
  uint32_t i, cnt = 0u;
  for (i = 0u; i < dec->dpb_cap; ++i) {
    if (dec->dpb[i].valid && dec->dpb[i].output_pending) {
      cnt++;
      if (!best || dec->dpb[i].gop_id < best->gop_id ||
          (dec->dpb[i].gop_id == best->gop_id &&
           (dec->dpb[i].poc < best->poc ||
            (dec->dpb[i].poc == best->poc && dec->dpb[i].pic_seq < best->pic_seq)))) {
        best = &dec->dpb[i];
      }
    }
  }
  if (out_count) *out_count = cnt;
  return best;
}

static int alloc_dec_buffers(struct h264_dec *dec, const struct h264_sps *sps,
                             const struct capy_image_allocator *alloc,
                             const struct capy_video_limits *lim,
                             int need_refs) {
  size_t mb_cnt, mbs_bytes, y_sz, uv_sz, yuv_sz, blk_cnt, col_bytes, frame_bytes;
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
  blk_cnt = mb_cnt * 16u;
  col_bytes = blk_cnt * (sizeof(int16_t) * 2u + sizeof(int32_t) + sizeof(uint8_t));
  frame_bytes = yuv_sz + col_bytes;

  refs = need_refs ? ((sps->max_num_ref_frames > 0u ? sps->max_num_ref_frames : 1u) + 3u) : 0u;
  if (refs > H264_MAX_REFS) refs = H264_MAX_REFS;
  while (refs > 2u &&
         mbs_bytes + yuv_sz + (size_t)refs * frame_bytes > lim->max_temporary_bytes) {
    refs--;
  }
  if (mbs_bytes + yuv_sz + (size_t)refs * frame_bytes > lim->max_temporary_bytes) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }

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
    uint8_t *buf = (uint8_t *)alloc->alloc(frame_bytes, alloc->user_data);
    if (!buf) { dec->dpb_cap = i; break; }
    dec->dpb[i].y = buf;
    dec->dpb[i].cb = buf + y_sz;
    dec->dpb[i].cr = buf + y_sz + uv_sz;
    dec->dpb[i].col_mv_x = (int16_t *)(buf + yuv_sz);
    dec->dpb[i].col_mv_y = dec->dpb[i].col_mv_x + blk_cnt;
    dec->dpb[i].col_ref_poc = (int32_t *)(dec->dpb[i].col_mv_y + blk_cnt);
    dec->dpb[i].col_is_intra = (uint8_t *)(dec->dpb[i].col_ref_poc + blk_cnt);
    dec->dpb[i].valid = 0;
    dec->dpb[i].is_ref = 0;
    dec->dpb[i].output_pending = 0;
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
  h264_resolve_scaling_lists(dec, sps, pps);
  rc = alloc_dec_buffers(dec, sps, alloc, lim, need_refs);
  if (rc != CAPY_VIDEO_OK) return rc;

  sh.pic_order_cnt = compute_poc(dec, sps, &sh);
  total_mbs = dec->mb_w * dec->mb_h;
  if (sh.first_mb_in_slice >= total_mbs) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (sh.first_mb_in_slice == 0u) dec->cur_slice_id = 1u;
  else dec->cur_slice_id = (uint8_t)((dec->cur_slice_id + 1u) | 1u);
  if (sh.slice_type != H264_SLICE_I) build_ref_lists(dec, &sh);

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

static int emit_frame(const struct h264_frame *f, const struct h264_sps *sps,
                      uint32_t frame_index, uint32_t delay_ms,
                      const struct capy_image_allocator *alloc,
                      struct capy_video_frame *out_frame) {
  size_t out_bytes;
  uint32_t *px;
  if (!f || !sps) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out_bytes = (size_t)sps->width * (size_t)sps->height * sizeof(uint32_t);
  px = (uint32_t *)alloc->alloc(out_bytes, alloc->user_data);
  if (!px) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  h264_yuv420_to_argb32(f, sps, px);
  out_frame->width = sps->width;
  out_frame->height = sps->height;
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

  while (h264_next_annexb_nal(data, size, &pos, &nal, &nlen)) {
    int idr = 0;
    if (is_new_pic_nal(nal, nlen, &idr)) {
      if (idr && cur_pic <= frame_index) kf_pic = cur_pic;
      cur_pic++;
    }
  }
  if (frame_index >= cur_pic) return CAPY_VIDEO_ERR_EOF;
  if (frame_index - kf_pic > H264_MAX_GOP_DECODE) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;

  dec = (struct h264_dec *)alloc->alloc(sizeof(*dec), alloc->user_data);
  if (!dec) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  h264_zero(dec, sizeof(*dec));
  h264_zero(&last_sh, sizeof(last_sh));

  pos = 0u; pic_i = 0u;
  while (h264_next_annexb_nal(data, size, &pos, &nal, &nlen)) {
    uint8_t nt = nal[0] & 0x1Fu;
    if (nt == H264_NAL_SPS || nt == H264_NAL_PPS) {
      store_sps_pps(dec, nal, nlen);
      continue;
    }
    if (nt == H264_NAL_SLICE || nt == H264_NAL_IDR_SLICE) {
      int idr = 0;
      if (is_new_pic_nal(nal, nlen, &idr)) {
        if (have_slice) {
          uint32_t dms = (dec->active_sps && dec->active_sps->fps_num)
                             ? (uint32_t)(((uint64_t)dec->active_sps->fps_den * 1000u) /
                                          dec->active_sps->fps_num)
                             : 40u;
          h264_deblock_frame(dec, &last_sh);
          if (pic_i - 1u == frame_index) {
            rc = emit_frame(&dec->cur, dec->active_sps, frame_index, dms, alloc, out_frame);
            free_dec_buffers(dec, alloc);
            if (alloc->free) alloc->free(dec, alloc->user_data);
            return rc;
          }
          store_dpb_frame(dec, &last_sh, dms, 0);
          have_slice = 0;
        }
        pic_i++;
      }
      if (pic_i > kf_pic && pic_i <= frame_index + 1u) {
        rc = decode_slice_nal(dec, nal, nlen, alloc, lim, 1, &last_sh);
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
    rc = emit_frame(&dec->cur, dec->active_sps, frame_index, dms, alloc, out_frame);
  } else {
    rc = CAPY_VIDEO_ERR_EOF;
  }
  free_dec_buffers(dec, alloc);
  if (alloc->free) alloc->free(dec, alloc->user_data);
  return rc;
}

struct h264_dec *h264_session_create(const uint8_t *data, size_t size,
                                     const struct mp4_demux *mp4,
                                     const struct capy_image_allocator *alloc) {
  struct h264_dec *dec;
  uint32_t i;
  dec = (struct h264_dec *)alloc->alloc(sizeof(*dec), alloc->user_data);
  if (!dec) return 0;
  h264_zero(dec, sizeof(*dec));
  for (i = 0u; i < mp4->sps_count; ++i) {
    if (mp4->sps[i].offset <= size &&
        mp4->sps[i].size <= size - mp4->sps[i].offset) {
      store_sps_pps(dec, data + mp4->sps[i].offset, mp4->sps[i].size);
    }
  }
  for (i = 0u; i < mp4->pps_count; ++i) {
    if (mp4->pps[i].offset <= size &&
        mp4->pps[i].size <= size - mp4->pps[i].offset) {
      store_sps_pps(dec, data + mp4->pps[i].offset, mp4->pps[i].size);
    }
  }
  return dec;
}

void h264_session_reset(struct h264_dec *dec) {
  uint32_t i;
  if (!dec) return;
  for (i = 0u; i < dec->dpb_cap; ++i) {
    dec->dpb[i].valid = 0;
    dec->dpb[i].is_ref = 0;
    dec->dpb[i].output_pending = 0;
  }
  dec->ref_l0_count = 0u;
  dec->ref_l1_count = 0u;
  dec->prev_poc_msb = 0;
  dec->prev_poc_lsb = 0u;
  dec->prev_has_mmco5 = 0;
  dec->last_mb_qp_delta_nz = 0;
}

int h264_session_decode_sample(struct h264_dec *dec, const uint8_t *data,
                               size_t size, const struct mp4_demux *mp4,
                               uint32_t sample_idx,
                               const struct capy_image_allocator *alloc,
                               const struct capy_video_limits *lim,
                               int flush_out,
                               struct capy_video_frame *out_frame,
                               int *got_frame) {
  struct mp4_sample_info samp;
  size_t npos = 0u;
  const uint8_t *nal = 0;
  size_t nlen = 0u;
  struct h264_slice_hdr last_sh;
  int got_slice = 0, rc;
  uint32_t pend = 0u, max_reorder;
  struct h264_frame *out_f;

  *got_frame = 0;
  if (!flush_out) {
    rc = mp4_get_sample(data, size, mp4, sample_idx, &samp);
    if (rc != CAPY_VIDEO_OK) return rc;
    h264_zero(&last_sh, sizeof(last_sh));
    while (h264_next_avcc_nal(data + samp.offset, samp.size, &npos,
                              mp4->nal_length_size, &nal, &nlen)) {
      uint8_t nt = nal[0] & 0x1Fu;
      if (nt == H264_NAL_SPS || nt == H264_NAL_PPS) {
        store_sps_pps(dec, nal, nlen);
      } else if (nt == H264_NAL_SLICE || nt == H264_NAL_IDR_SLICE) {
        rc = decode_slice_nal(dec, nal, nlen, alloc, lim, 1, &last_sh);
        if (rc != CAPY_VIDEO_OK) return rc;
        got_slice = 1;
      }
    }
    if (!got_slice) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    h264_deblock_frame(dec, &last_sh);
    store_dpb_frame(dec, &last_sh, samp.duration_ms, 1);
  }
  max_reorder = (dec->active_sps && dec->active_sps->profile_idc >= 77u) ? 2u : 0u;
  out_f = pick_lowest_poc_pending(dec, &pend);
  if (out_f && (flush_out || pend > max_reorder)) {
    rc = emit_frame(out_f, dec->active_sps, out_f->pic_seq - 1u, out_f->delay_ms,
                    alloc, out_frame);
    if (rc != CAPY_VIDEO_OK) return rc;
    out_f->output_pending = 0;
    if (!out_f->is_ref) out_f->valid = 0;
    *got_frame = 1;
  }
  return CAPY_VIDEO_OK;
}

void h264_session_destroy(struct h264_dec *dec,
                          const struct capy_image_allocator *alloc) {
  if (!dec) return;
  free_dec_buffers(dec, alloc);
  if (alloc && alloc->free) alloc->free(dec, alloc->user_data);
}

int h264_mp4_decode_frame(const uint8_t *data, size_t size,
                          const struct mp4_demux *mp4, uint32_t frame_index,
                          const struct capy_image_allocator *alloc,
                          const struct capy_video_limits *lim,
                          struct capy_video_frame *out_frame) {
  struct h264_dec *dec;
  uint32_t kf, idx, emitted = 0u;
  int rc = CAPY_VIDEO_ERR_EOF;

  if (frame_index >= mp4->sample_count) return CAPY_VIDEO_ERR_EOF;
  kf = mp4_find_keyframe(data, size, mp4, frame_index);
  if (frame_index - kf > H264_MAX_GOP_DECODE) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;

  dec = h264_session_create(data, size, mp4, alloc);
  if (!dec) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;

  for (idx = kf; idx < mp4->sample_count; ++idx) {
    struct capy_video_frame tmp;
    int got = 0;
    rc = h264_session_decode_sample(dec, data, size, mp4, idx, alloc, lim, 0, &tmp, &got);
    if (rc != CAPY_VIDEO_OK) goto cleanup;
    if (got) {
      if (kf + emitted == frame_index) {
        tmp.index = frame_index;
        *out_frame = tmp;
        rc = CAPY_VIDEO_OK;
        goto cleanup;
      }
      capy_video_frame_free(&tmp);
      emitted++;
    }
  }
  while (kf + emitted <= frame_index) {
    struct capy_video_frame tmp;
    int got = 0;
    rc = h264_session_decode_sample(dec, data, size, mp4, 0u, alloc, lim, 1, &tmp, &got);
    if (rc != CAPY_VIDEO_OK || !got) { rc = CAPY_VIDEO_ERR_EOF; break; }
    if (kf + emitted == frame_index) {
      tmp.index = frame_index;
      *out_frame = tmp;
      rc = CAPY_VIDEO_OK;
      break;
    }
    capy_video_frame_free(&tmp);
    emitted++;
  }
cleanup:
  h264_session_destroy(dec, alloc);
  return rc;
}

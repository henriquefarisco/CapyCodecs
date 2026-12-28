#include "internal/h264_internal.h"

void h264_bs_init(struct h264_bs *bs, const uint8_t *data, size_t size) {
  bs->data = data;
  bs->size = size;
  bs->byte_pos = 0u;
  bs->zero_cnt = 0u;
  bs->bit_buf = 0u;
  bs->bit_cnt = 0;
  bs->error = 0;
}

static void bs_refill(struct h264_bs *bs, int need) {
  while (bs->bit_cnt < need && bs->bit_cnt <= 56 && bs->byte_pos < bs->size) {
    uint8_t b = bs->data[bs->byte_pos++];
    if (bs->zero_cnt == 2u && b == 0x03u) {
      bs->zero_cnt = 0u;
      continue;
    }
    if (b == 0x00u) bs->zero_cnt++;
    else bs->zero_cnt = 0u;
    bs->bit_buf = (bs->bit_buf << 8) | (uint64_t)b;
    bs->bit_cnt += 8;
  }
}

uint32_t h264_bs_peek_bits(struct h264_bs *bs, int n) {
  uint64_t mask;
  if (n <= 0 || n > 32) return 0u;
  bs_refill(bs, n);
  mask = (n == 32) ? 0xFFFFFFFFULL : (((uint64_t)1u << n) - 1u);
  if (bs->bit_cnt >= n) {
    return (uint32_t)((bs->bit_buf >> (bs->bit_cnt - n)) & mask);
  }
  if (bs->bit_cnt <= 0) return 0u;
  return (uint32_t)((bs->bit_buf << (n - bs->bit_cnt)) & mask);
}

void h264_bs_skip_bits(struct h264_bs *bs, int n) {
  while (n > 0) {
    int step = (n > 32) ? 32 : n;
    bs_refill(bs, step);
    if (bs->bit_cnt < step) {
      bs->bit_cnt = 0;
      bs->error = 1;
      return;
    }
    bs->bit_cnt -= step;
    n -= step;
  }
}

uint32_t h264_bs_read_bits(struct h264_bs *bs, int n) {
  uint32_t v;
  if (n <= 0 || n > 32) return 0u;
  bs_refill(bs, n);
  if (bs->bit_cnt < n) {
    bs->bit_cnt = 0;
    bs->error = 1;
    return 0u;
  }
  bs->bit_cnt -= n;
  if (n == 32) return (uint32_t)(bs->bit_buf >> bs->bit_cnt);
  v = (uint32_t)((bs->bit_buf >> bs->bit_cnt) & (((uint64_t)1u << n) - 1u));
  return v;
}

uint32_t h264_bs_read_u1(struct h264_bs *bs) {
  return h264_bs_read_bits(bs, 1);
}

uint32_t h264_bs_read_ue(struct h264_bs *bs) {
  int lz = 0;
  uint32_t info;
  while (lz < 30 && !bs->error) {
    if (h264_bs_read_u1(bs) != 0u) break;
    lz++;
  }
  if (bs->error || lz >= 30) {
    bs->error = 1;
    return 0u;
  }
  if (lz == 0) return 0u;
  info = h264_bs_read_bits(bs, lz);
  return (((uint32_t)1u << lz) - 1u) + info;
}

int32_t h264_bs_read_se(struct h264_bs *bs) {
  uint32_t u = h264_bs_read_ue(bs);
  if (u == 0u) return 0;
  if (u & 1u) return (int32_t)((u + 1u) >> 1);
  return -(int32_t)(u >> 1);
}

uint32_t h264_bs_read_te(struct h264_bs *bs, uint32_t max_val) {
  if (max_val == 0u) return 0u;
  if (max_val == 1u) return 1u - h264_bs_read_u1(bs);
  return h264_bs_read_ue(bs);
}

void h264_bs_align_byte(struct h264_bs *bs) {
  int rem = bs->bit_cnt & 7;
  if (rem > 0) bs->bit_cnt -= rem;
}

int h264_bs_read_aligned_bytes(struct h264_bs *bs, uint8_t *dst, size_t n) {
  size_t i;
  h264_bs_align_byte(bs);
  for (i = 0u; i < n; ++i) {
    dst[i] = (uint8_t)h264_bs_read_bits(bs, 8);
    if (bs->error) return 0;
  }
  return 1;
}

int h264_bs_next_rbsp_byte(struct h264_bs *bs, uint8_t *out) {
  if (bs->bit_cnt >= 8) {
    bs->bit_cnt -= 8;
    *out = (uint8_t)((bs->bit_buf >> bs->bit_cnt) & 0xFFu);
    return 1;
  }
  while (bs->byte_pos < bs->size) {
    uint8_t b = bs->data[bs->byte_pos++];
    if (bs->zero_cnt == 2u && b == 0x03u) {
      bs->zero_cnt = 0u;
      continue;
    }
    if (b == 0x00u) bs->zero_cnt++;
    else bs->zero_cnt = 0u;
    *out = b;
    return 1;
  }
  return 0;
}

int h264_next_annexb_nal(const uint8_t *data, size_t size, size_t *pos,
                         const uint8_t **nal_out, size_t *nal_len_out) {
  while (*pos < size) {
    size_t p = *pos;
    size_t start = 0u, end;
    int found = 0;
    while (p + 3u <= size) {
      if (data[p] == 0x00u && data[p + 1u] == 0x00u) {
        if (data[p + 2u] == 0x01u) {
          start = p + 3u;
          found = 1;
          break;
        }
        if (p + 4u <= size && data[p + 2u] == 0x00u && data[p + 3u] == 0x01u) {
          start = p + 4u;
          found = 1;
          break;
        }
      }
      p++;
    }
    if (!found || start >= size) {
      *pos = size;
      return 0;
    }
    end = start;
    while (end + 3u <= size) {
      if (data[end] == 0x00u && data[end + 1u] == 0x00u &&
          (data[end + 2u] == 0x01u ||
           (end + 4u <= size && data[end + 2u] == 0x00u &&
            data[end + 3u] == 0x01u))) {
        break;
      }
      end++;
    }
    if (end + 3u > size) end = size;
    *pos = end;
    while (end > start && data[end - 1u] == 0x00u) end--;
    if (end > start) {
      *nal_out = data + start;
      *nal_len_out = end - start;
      return 1;
    }
  }
  return 0;
}

int h264_next_avcc_nal(const uint8_t *data, size_t size, size_t *pos,
                       uint8_t nal_length_size, const uint8_t **nal_out,
                       size_t *nal_len_out) {
  size_t p = *pos;
  uint32_t nlen = 0u;
  uint8_t i;
  if (nal_length_size < 1u || nal_length_size > 4u) return 0;
  if (p >= size || size - p < (size_t)nal_length_size) return 0;
  for (i = 0u; i < nal_length_size; ++i) {
    nlen = (nlen << 8) | (uint32_t)data[p + i];
  }
  p += (size_t)nal_length_size;
  if (nlen == 0u || (size_t)nlen > size - p) return 0;
  *nal_out = data + p;
  *nal_len_out = (size_t)nlen;
  *pos = p + (size_t)nlen;
  return 1;
}

static int h264_bs_more_rbsp_data(struct h264_bs *bs) {
  int rem = bs->bit_cnt;
  uint64_t mask = (rem >= 64) ? ~0ULL : (((uint64_t)1u << rem) - 1u);
  uint64_t v = (rem > 0) ? (bs->bit_buf & mask) : 0ULL;
  int ones = 0;
  size_t pos = bs->byte_pos;
  uint32_t zcnt = bs->zero_cnt;
  if (bs->error) return 0;
  while (v != 0ULL && ones < 2) {
    v &= (v - 1ULL);
    ones++;
  }
  while (pos < bs->size && ones < 2) {
    uint8_t b = bs->data[pos++];
    if (zcnt == 2u && b == 0x03u) { zcnt = 0u; continue; }
    if (b == 0x00u) zcnt++; else zcnt = 0u;
    while (b != 0u && ones < 2) {
      b = (uint8_t)(b & (uint8_t)(b - 1u));
      ones++;
    }
  }
  return ones >= 2;
}

static void h264_parse_vui(struct h264_bs *bs, struct h264_sps *s) {
  if (h264_bs_read_u1(bs)) { /* aspect_ratio_info_present_flag */
    uint32_t idc = h264_bs_read_bits(bs, 8);
    if (idc == 255u) h264_bs_skip_bits(bs, 32);
  }
  if (h264_bs_read_u1(bs)) (void)h264_bs_read_u1(bs); /* overscan */
  if (h264_bs_read_u1(bs)) { /* video_signal_type_present_flag */
    h264_bs_skip_bits(bs, 3);
    s->full_range = (uint8_t)h264_bs_read_u1(bs);
    if (h264_bs_read_u1(bs)) { /* colour_description_present_flag */
      h264_bs_skip_bits(bs, 16);
      s->matrix_coeffs = (uint8_t)h264_bs_read_bits(bs, 8);
    }
  }
  if (h264_bs_read_u1(bs)) { /* chroma_loc_info */
    (void)h264_bs_read_ue(bs);
    (void)h264_bs_read_ue(bs);
  }
  if (h264_bs_read_u1(bs)) { /* timing_info_present_flag */
    uint32_t num_units = h264_bs_read_bits(bs, 32);
    uint32_t time_scale = h264_bs_read_bits(bs, 32);
    (void)h264_bs_read_u1(bs);
    if (!bs->error && num_units > 0u && time_scale > 0u) {
      s->fps_num = time_scale;
      s->fps_den = (num_units <= 0x7FFFFFFFu) ? (num_units * 2u) : num_units;
    }
  }
}

int h264_parse_sps(const uint8_t *nal, size_t len, struct h264_sps *out) {
  struct h264_bs bs;
  uint32_t id, log2_fn, poc_type, mb_w, mb_h, max_ref;
  if (!nal || !out || len < 4u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if ((nal[0] & 0x80u) != 0u || (nal[0] & 0x1Fu) != H264_NAL_SPS) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  out->valid = 0;
  out->chroma_format_idc = 1u;
  out->full_range = 0u;
  out->matrix_coeffs = 6u; /* BT.601 default */
  out->fps_num = 25u;
  out->fps_den = 1u;
  out->has_scaling_matrix = 0u;
  out->scaling_list_present = 0u;
  h264_fill_flat_scaling(out->scaling_list_4x4, out->scaling_list_8x8);
  out->crop_left = 0u;
  out->crop_right = 0u;
  out->crop_top = 0u;
  out->crop_bottom = 0u;

  h264_bs_init(&bs, nal + 1u, len - 1u);
  out->profile_idc = (uint8_t)h264_bs_read_bits(&bs, 8);
  h264_bs_skip_bits(&bs, 8); /* constraint flags + reserved */
  out->level_idc = (uint8_t)h264_bs_read_bits(&bs, 8);
  id = h264_bs_read_ue(&bs);
  if (bs.error || id > 31u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->sps_id = (uint8_t)id;

  if (out->profile_idc == 100u || out->profile_idc == 110u ||
      out->profile_idc == 122u || out->profile_idc == 244u ||
      out->profile_idc == 44u || out->profile_idc == 83u ||
      out->profile_idc == 86u || out->profile_idc == 118u ||
      out->profile_idc == 128u || out->profile_idc == 138u ||
      out->profile_idc == 139u || out->profile_idc == 134u) {
    uint32_t cf = h264_bs_read_ue(&bs);
    if (cf == 3u) (void)h264_bs_read_u1(&bs);
    {
      uint32_t bdl = h264_bs_read_ue(&bs);
      uint32_t bdc = h264_bs_read_ue(&bs);
      uint32_t qpb = h264_bs_read_u1(&bs);
      if (bs.error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      if (cf != 1u || bdl != 0u || bdc != 0u || qpb != 0u) {
        return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
      }
      out->chroma_format_idc = (uint8_t)cf;
    }
    if (h264_bs_read_u1(&bs)) { /* seq_scaling_matrix_present_flag */
      int i;
      out->has_scaling_matrix = 1u;
      for (i = 0; i < 8 && !bs.error; ++i) {
        if (h264_bs_read_u1(&bs)) {
          int use_def = 0;
          out->scaling_list_present |= (uint8_t)(1u << i);
          if (i < 6) {
            h264_parse_scaling_list(&bs, out->scaling_list_4x4[i], 16, i >= 3, &use_def);
          } else {
            h264_parse_scaling_list(&bs, out->scaling_list_8x8[i - 6], 64, i == 7, &use_def);
          }
        } else {
          h264_apply_scaling_fallback(out->scaling_list_4x4, out->scaling_list_8x8,
                                      i, 0, 0, 0);
        }
      }
    }
  }

  log2_fn = h264_bs_read_ue(&bs);
  if (bs.error || log2_fn > 12u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->log2_max_frame_num = (uint8_t)(log2_fn + 4u);

  poc_type = h264_bs_read_ue(&bs);
  if (bs.error || poc_type > 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->poc_type = (uint8_t)poc_type;
  out->log2_max_poc_lsb = 4u;
  out->delta_pic_order_always_zero = 0u;
  if (poc_type == 0u) {
    uint32_t lp = h264_bs_read_ue(&bs);
    if (bs.error || lp > 12u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    out->log2_max_poc_lsb = (uint8_t)(lp + 4u);
  } else if (poc_type == 1u) {
    uint32_t ncyc, i;
    out->delta_pic_order_always_zero = (uint8_t)h264_bs_read_u1(&bs);
    (void)h264_bs_read_se(&bs);
    (void)h264_bs_read_se(&bs);
    ncyc = h264_bs_read_ue(&bs);
    if (bs.error || ncyc > 255u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    for (i = 0u; i < ncyc && !bs.error; ++i) (void)h264_bs_read_se(&bs);
  }

  max_ref = h264_bs_read_ue(&bs);
  if (bs.error || max_ref > 16u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->max_num_ref_frames = (uint8_t)max_ref;
  (void)h264_bs_read_u1(&bs); /* gaps_in_frame_num_value_allowed_flag */

  mb_w = h264_bs_read_ue(&bs) + 1u;
  mb_h = h264_bs_read_ue(&bs) + 1u;
  if (bs.error || mb_w == 0u || mb_h == 0u || mb_w > 256u || mb_h > 256u) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  out->mb_width = mb_w;
  out->mb_height = mb_h;

  out->frame_mbs_only = (uint8_t)h264_bs_read_u1(&bs);
  if (bs.error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (!out->frame_mbs_only) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  out->direct_8x8_inference = (uint8_t)h264_bs_read_u1(&bs);

  if (h264_bs_read_u1(&bs)) { /* frame_cropping_flag */
    out->crop_left = h264_bs_read_ue(&bs);
    out->crop_right = h264_bs_read_ue(&bs);
    out->crop_top = h264_bs_read_ue(&bs);
    out->crop_bottom = h264_bs_read_ue(&bs);
    if (bs.error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  {
    uint32_t raw_w = mb_w * 16u;
    uint32_t raw_h = mb_h * 16u;
    uint32_t cx = (out->crop_left + out->crop_right) * 2u;
    uint32_t cy = (out->crop_top + out->crop_bottom) * 2u;
    if (cx >= raw_w || cy >= raw_h) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    out->width = raw_w - cx;
    out->height = raw_h - cy;
  }
  if (h264_bs_read_u1(&bs)) { /* vui_parameters_present_flag */
    h264_parse_vui(&bs, out);
  }
  out->valid = 1;
  return CAPY_VIDEO_OK;
}

int h264_parse_pps(const uint8_t *nal, size_t len, struct h264_pps *out) {
  struct h264_bs bs;
  uint32_t pid, sid, nsg, l0, l1;
  int32_t qp, cqp;
  if (!nal || !out || len < 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if ((nal[0] & 0x80u) != 0u || (nal[0] & 0x1Fu) != H264_NAL_PPS) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  out->valid = 0;
  h264_bs_init(&bs, nal + 1u, len - 1u);
  pid = h264_bs_read_ue(&bs);
  sid = h264_bs_read_ue(&bs);
  if (bs.error || pid > 255u || sid > 31u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->pps_id = (uint8_t)pid;
  out->sps_id = (uint8_t)sid;
  out->entropy_coding_mode = (uint8_t)h264_bs_read_u1(&bs);
  if (bs.error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->bottom_field_pic_order_present = (uint8_t)h264_bs_read_u1(&bs);
  nsg = h264_bs_read_ue(&bs);
  if (bs.error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (nsg != 0u) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  l0 = h264_bs_read_ue(&bs);
  l1 = h264_bs_read_ue(&bs);
  if (bs.error || l0 > 31u || l1 > 31u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  out->num_ref_idx_l0_default_active = (uint8_t)(l0 + 1u);
  out->num_ref_idx_l1_default_active = (uint8_t)(l1 + 1u);
  out->weighted_pred = (uint8_t)h264_bs_read_u1(&bs);
  out->weighted_bipred_idc = (uint8_t)h264_bs_read_bits(&bs, 2);
  qp = h264_bs_read_se(&bs);
  (void)h264_bs_read_se(&bs); /* pic_init_qs_minus26 */
  cqp = h264_bs_read_se(&bs);
  if (bs.error || qp < -26 || qp > 25 || cqp < -12 || cqp > 12) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  out->pic_init_qp_minus26 = (int8_t)qp;
  out->chroma_qp_index_offset = (int8_t)cqp;
  out->second_chroma_qp_index_offset = (int8_t)cqp;
  out->transform_8x8_mode_flag = 0u;
  out->has_scaling_matrix = 0u;
  out->scaling_list_present = 0u;
  h264_fill_flat_scaling(out->scaling_list_4x4, out->scaling_list_8x8);
  out->deblocking_control_present = (uint8_t)h264_bs_read_u1(&bs);
  out->constrained_intra_pred = (uint8_t)h264_bs_read_u1(&bs);
  out->redundant_pic_cnt_present = (uint8_t)h264_bs_read_u1(&bs);
  if (bs.error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (h264_bs_more_rbsp_data(&bs)) {
    out->transform_8x8_mode_flag = (uint8_t)h264_bs_read_u1(&bs);
    if (h264_bs_read_u1(&bs)) { /* pic_scaling_matrix_present_flag */
      int n = 6 + (out->transform_8x8_mode_flag ? 2 : 0);
      int i;
      out->has_scaling_matrix = 1u;
      for (i = 0; i < n && !bs.error; ++i) {
        if (h264_bs_read_u1(&bs)) {
          int use_def = 0;
          out->scaling_list_present |= (uint8_t)(1u << i);
          if (i < 6) {
            h264_parse_scaling_list(&bs, out->scaling_list_4x4[i], 16, i >= 3, &use_def);
          } else {
            h264_parse_scaling_list(&bs, out->scaling_list_8x8[i - 6], 64, i == 7, &use_def);
          }
        }
      }
    }
    {
      int32_t cqp2 = h264_bs_read_se(&bs);
      if (bs.error || cqp2 < -12 || cqp2 > 12) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      out->second_chroma_qp_index_offset = (int8_t)cqp2;
    }
  }
  out->valid = 1;
  return CAPY_VIDEO_OK;
}

static const struct h264_pps *find_pps(const struct h264_pps *arr, uint32_t id) {
  uint32_t i;
  for (i = 0u; i < H264_MAX_PPS; ++i) {
    if (arr[i].valid && arr[i].pps_id == id) return &arr[i];
  }
  return 0;
}

static const struct h264_sps *find_sps(const struct h264_sps *arr, uint32_t id) {
  uint32_t i;
  for (i = 0u; i < H264_MAX_SPS; ++i) {
    if (arr[i].valid && arr[i].sps_id == id) return &arr[i];
  }
  return 0;
}

static void h264_parse_ref_reorder(struct h264_bs *bs, uint32_t frame_num,
                                   uint32_t log2_max_fn, int *has_out,
                                   uint32_t *pics_out, uint8_t *cnt_out) {
  uint32_t pic_num = frame_num;
  uint32_t max_fn = (uint32_t)1u << log2_max_fn;
  int guard = 0;
  *has_out = 1;
  *cnt_out = 0u;
  while (guard++ < 32 && !bs->error) {
    uint32_t idc = h264_bs_read_ue(bs);
    if (idc == 3u) break;
    if (idc == 0u || idc == 1u) {
      uint32_t diff = h264_bs_read_ue(bs) + 1u;
      if (idc == 0u) pic_num = (pic_num + max_fn - (diff % max_fn)) % max_fn;
      else pic_num = (pic_num + diff) % max_fn;
      if (*cnt_out < H264_MAX_REFS) pics_out[(*cnt_out)++] = pic_num;
    } else if (idc == 2u) {
      (void)h264_bs_read_ue(bs);
    } else {
      bs->error = 1;
      break;
    }
  }
}

static void h264_parse_pwt(struct h264_bs *bs, struct h264_slice_hdr *out,
                           uint32_t chroma_idc) {
  int list;
  uint32_t i, lnum;
  out->has_pwt = 1;
  out->pwt.luma_log2_denom = (uint8_t)h264_bs_read_ue(bs);
  out->pwt.chroma_log2_denom = chroma_idc ? (uint8_t)h264_bs_read_ue(bs) : 0u;
  if (out->pwt.luma_log2_denom > 7u) out->pwt.luma_log2_denom = 7u;
  if (out->pwt.chroma_log2_denom > 7u) out->pwt.chroma_log2_denom = 7u;
  for (list = 0; list < (out->slice_type == H264_SLICE_B ? 2 : 1); ++list) {
    lnum = list == 0 ? (uint32_t)out->num_ref_idx_l0_active
                     : (uint32_t)out->num_ref_idx_l1_active;
    for (i = 0u; i < lnum && !bs->error; ++i) {
      int def_lw = 1 << out->pwt.luma_log2_denom;
      int def_cw = 1 << out->pwt.chroma_log2_denom;
      uint32_t lu = h264_bs_read_u1(bs);
      int32_t lw = def_lw, lo = 0;
      if (lu) {
        lw = h264_bs_read_se(bs);
        lo = h264_bs_read_se(bs);
      }
      if (i < H264_MAX_REFS) {
        out->pwt.luma_used[list][i] = (uint8_t)lu;
        out->pwt.luma_w[list][i] = (int8_t)h264_clip_i32(lw, -128, 127);
        out->pwt.luma_o[list][i] = (int8_t)h264_clip_i32(lo, -128, 127);
      }
      if (chroma_idc) {
        uint32_t cu = h264_bs_read_u1(bs);
        int32_t cw0 = def_cw, co0 = 0, cw1 = def_cw, co1 = 0;
        if (cu) {
          cw0 = h264_bs_read_se(bs); co0 = h264_bs_read_se(bs);
          cw1 = h264_bs_read_se(bs); co1 = h264_bs_read_se(bs);
        }
        if (i < H264_MAX_REFS) {
          out->pwt.chroma_used[list][i] = (uint8_t)cu;
          out->pwt.chroma_w[list][i][0] = (int8_t)h264_clip_i32(cw0, -128, 127);
          out->pwt.chroma_o[list][i][0] = (int8_t)h264_clip_i32(co0, -128, 127);
          out->pwt.chroma_w[list][i][1] = (int8_t)h264_clip_i32(cw1, -128, 127);
          out->pwt.chroma_o[list][i][1] = (int8_t)h264_clip_i32(co1, -128, 127);
        }
      }
    }
  }
}

int h264_parse_slice_header(struct h264_bs *bs, uint8_t nal_hdr,
                            const struct h264_sps *sps_arr,
                            const struct h264_pps *pps_arr,
                            struct h264_slice_hdr *out,
                            const struct h264_sps **out_sps,
                            const struct h264_pps **out_pps) {
  uint32_t stype, pid;
  const struct h264_pps *pps;
  const struct h264_sps *sps;
  int32_t qp_delta;

  {
    uint8_t *p = (uint8_t *)out;
    size_t z;
    for (z = 0u; z < sizeof(*out); ++z) p[z] = 0u;
  }
  out->nal_ref_idc = (uint8_t)((nal_hdr >> 5) & 0x03u);
  out->nal_unit_type = (uint8_t)(nal_hdr & 0x1Fu);

  out->first_mb_in_slice = h264_bs_read_ue(bs);
  stype = h264_bs_read_ue(bs);
  pid = h264_bs_read_ue(bs);
  if (bs->error || stype > 9u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  stype %= 5u;
  if (stype != H264_SLICE_I && stype != H264_SLICE_P && stype != H264_SLICE_B) {
    return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
  }
  out->slice_type = (uint8_t)stype;
  out->pps_id = (uint8_t)pid;
  pps = find_pps(pps_arr, pid);
  if (!pps) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  sps = find_sps(sps_arr, pps->sps_id);
  if (!sps) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  *out_sps = sps;
  *out_pps = pps;

  out->frame_num = h264_bs_read_bits(bs, (int)sps->log2_max_frame_num);
  if (out->nal_unit_type == H264_NAL_IDR_SLICE) {
    out->idr_pic_id = h264_bs_read_ue(bs);
  }
  if (sps->poc_type == 0u) {
    out->poc_lsb = h264_bs_read_bits(bs, (int)sps->log2_max_poc_lsb);
    if (pps->bottom_field_pic_order_present) (void)h264_bs_read_se(bs);
  } else if (sps->poc_type == 1u && !sps->delta_pic_order_always_zero) {
    (void)h264_bs_read_se(bs);
    if (pps->bottom_field_pic_order_present) (void)h264_bs_read_se(bs);
  }
  if (pps->redundant_pic_cnt_present) (void)h264_bs_read_ue(bs);

  if (out->slice_type == H264_SLICE_B) {
    out->direct_spatial_mv_pred_flag = (uint8_t)h264_bs_read_u1(bs);
  }
  out->num_ref_idx_l0_active = pps->num_ref_idx_l0_default_active;
  out->num_ref_idx_l1_active = pps->num_ref_idx_l1_default_active;
  if (out->slice_type == H264_SLICE_P || out->slice_type == H264_SLICE_B) {
    if (h264_bs_read_u1(bs)) { /* num_ref_idx_active_override_flag */
      uint32_t n0 = h264_bs_read_ue(bs);
      if (bs->error || n0 > 31u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      out->num_ref_idx_l0_active = (uint8_t)(n0 + 1u);
      if (out->slice_type == H264_SLICE_B) {
        uint32_t n1 = h264_bs_read_ue(bs);
        if (bs->error || n1 > 31u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
        out->num_ref_idx_l1_active = (uint8_t)(n1 + 1u);
      }
    }
    if (h264_bs_read_u1(bs)) { /* ref_pic_list_modification_flag_l0 */
      h264_parse_ref_reorder(bs, out->frame_num, sps->log2_max_frame_num,
                             &out->has_ref_reorder, out->reorder_pic_num,
                             &out->reorder_count);
    }
    if (out->slice_type == H264_SLICE_B && h264_bs_read_u1(bs)) {
      h264_parse_ref_reorder(bs, out->frame_num, sps->log2_max_frame_num,
                             &out->has_ref_reorder_l1, out->reorder_l1_pic_num,
                             &out->reorder_l1_count);
    }
    if (bs->error) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }

  /* pred_weight_table */
  if ((pps->weighted_pred && out->slice_type == H264_SLICE_P) ||
      (pps->weighted_bipred_idc == 1u && out->slice_type == H264_SLICE_B)) {
    h264_parse_pwt(bs, out, sps->chroma_format_idc);
  }

  /* dec_ref_pic_marking */
  if (out->nal_ref_idc != 0u) {
    if (out->nal_unit_type == H264_NAL_IDR_SLICE) {
      (void)h264_bs_read_u1(bs); /* no_output_of_prior_pics_flag */
      (void)h264_bs_read_u1(bs); /* long_term_reference_flag */
    } else if (h264_bs_read_u1(bs)) { /* adaptive_ref_pic_marking_mode_flag */
      int guard = 0;
      while (guard++ < 32 && !bs->error) {
        uint32_t op = h264_bs_read_ue(bs);
        if (op == 0u) break;
        if (op == 1u) {
          uint32_t diff = h264_bs_read_ue(bs) + 1u;
          uint32_t max_fn = 1u << sps->log2_max_frame_num;
          uint32_t pic_num = (out->frame_num + max_fn - (diff % max_fn)) % max_fn;
          if (out->mmco_unmark_count < H264_MAX_REFS) {
            out->mmco_unmark_pic_num[out->mmco_unmark_count++] = pic_num;
          }
        } else if (op == 2u || op == 4u) (void)h264_bs_read_ue(bs);
        else if (op == 3u || op == 6u) {
          (void)h264_bs_read_ue(bs);
          (void)h264_bs_read_ue(bs);
        } else if (op == 5u) {
          out->has_mmco_reset = 1;
        } else {
          return CAPY_VIDEO_ERR_CORRUPT_DATA;
        }
      }
    }
  }

  if (pps->entropy_coding_mode && out->slice_type != H264_SLICE_I) {
    uint32_t ci = h264_bs_read_ue(bs);
    if (bs->error || ci > 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    out->cabac_init_idc = (uint8_t)ci;
  }

  qp_delta = h264_bs_read_se(bs);
  out->slice_qp = 26 + (int32_t)pps->pic_init_qp_minus26 + qp_delta;
  if (bs->error || out->slice_qp < 0 || out->slice_qp > 51) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  if (pps->deblocking_control_present) {
    uint32_t idc = h264_bs_read_ue(bs);
    if (bs->error || idc > 2u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    out->disable_deblocking_idc = (uint8_t)idc;
    if (idc != 1u) {
      int32_t a = h264_bs_read_se(bs);
      int32_t b = h264_bs_read_se(bs);
      if (bs->error || a < -6 || a > 6 || b < -6 || b > 6) {
        return CAPY_VIDEO_ERR_CORRUPT_DATA;
      }
      out->alpha_c0_offset = (int8_t)(a * 2);
      out->beta_offset = (int8_t)(b * 2);
    }
  }
  return bs->error ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
}

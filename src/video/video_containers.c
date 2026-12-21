#include "internal/video_internal.h"

#define VID_GIF_LZW_MAX 4096u

struct vid_gif_tmp {
  uint16_t prefix[VID_GIF_LZW_MAX];
  uint8_t suffix[VID_GIF_LZW_MAX];
  uint8_t stack[VID_GIF_LZW_MAX];
};


int vid_y4m_parse_header(const uint8_t *data, size_t size,
                                uint32_t *w, uint32_t *h, uint32_t *fn,
                                uint32_t *fd, size_t *data_pos) {
  size_t pos = 9u;
  size_t nl = 0u;
  *w = 0u;
  *h = 0u;
  *fn = 25u;
  *fd = 1u;
  while (pos < size && data[pos] != '\n') pos++;
  if (pos >= size) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  nl = pos;
  pos = 10u;
  while (pos < nl) {
    while (pos < nl && data[pos] == ' ') pos++;
    if (pos >= nl) break;
    {
      uint8_t tag = data[pos++];
      if (tag == 'W' || tag == 'H') {
        uint32_t v = 0u;
        while (pos < nl && data[pos] >= '0' && data[pos] <= '9') {
          if (v > 100000u) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
          v = v * 10u + (uint32_t)(data[pos++] - '0');
        }
        if (tag == 'W') *w = v;
        else *h = v;
      } else if (tag == 'F') {
        uint32_t a = 0u, b = 0u;
        while (pos < nl && data[pos] >= '0' && data[pos] <= '9') {
          if (a > 1000000u) break;
          a = a * 10u + (uint32_t)(data[pos++] - '0');
        }
        if (pos < nl && data[pos] == ':') {
          pos++;
          while (pos < nl && data[pos] >= '0' && data[pos] <= '9') {
            if (b > 1000000u) break;
            b = b * 10u + (uint32_t)(data[pos++] - '0');
          }
        }
        if (a > 0u && b > 0u) { *fn = a; *fd = b; }
      } else if (tag == 'C') {
        if (pos + 3u > nl || data[pos] != '4' || data[pos + 1u] != '2' ||
            data[pos + 2u] != '0') {
          return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
        }
      }
      while (pos < nl && data[pos] != ' ') pos++;
    }
  }
  if (*w == 0u || *h == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  *data_pos = nl + 1u;
  return CAPY_VIDEO_OK;
}

size_t vid_y4m_frame_bytes(uint32_t w, uint32_t h) {
  size_t y = (size_t)w * (size_t)h;
  size_t uvw = ((size_t)w + 1u) / 2u;
  size_t uvh = ((size_t)h + 1u) / 2u;
  return y + 2u * uvw * uvh;
}

int vid_y4m_next_frame(const uint8_t *data, size_t size, size_t *pos,
                              size_t fbytes, const uint8_t **out_payload) {
  if (*pos >= size) return CAPY_VIDEO_ERR_EOF;
  if (!vid_prefix(data + *pos, size - *pos, "FRAME", 5u)) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  *pos += 5u;
  while (*pos < size && data[*pos] != '\n') (*pos)++;
  if (*pos >= size) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  (*pos)++;
  if (fbytes > size - *pos) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  *out_payload = data + *pos;
  *pos += fbytes;
  return CAPY_VIDEO_OK;
}

int vid_avi_walk(const uint8_t *data, size_t size, uint32_t target_idx,
                        uint32_t max_frames, uint32_t *out_w, uint32_t *out_h,
                        uint32_t *out_us_frame, uint32_t *out_count,
                        const uint8_t **out_jpg, size_t *out_jpg_len) {
  size_t pos = 12u;
  uint32_t count = 0u;
  *out_w = 0u;
  *out_h = 0u;
  *out_us_frame = 40000u;
  if (out_jpg) *out_jpg = 0;
  if (out_jpg_len) *out_jpg_len = 0u;
  if (size < 12u || !vid_eq4(data, "RIFF") || !vid_eq4(data + 8u, "AVI ")) {
    return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  while (pos + 8u <= size) {
    uint32_t csz = vid_u32le(data + pos + 4u);
    const uint8_t *cid = data + pos;
    pos += 8u;
    if ((size_t)csz > size - pos) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    if (vid_eq4(cid, "LIST") && csz >= 4u) {
      const uint8_t *ltype = data + pos;
      size_t lend = pos + csz;
      size_t lp = pos + 4u;
      if (vid_eq4(ltype, "hdrl")) {
        while (lp + 8u <= lend) {
          uint32_t hsz = vid_u32le(data + lp + 4u);
          if (hsz > lend - (lp + 8u)) break;
          if (vid_eq4(data + lp, "avih") && hsz >= 40u) {
            uint32_t us = vid_u32le(data + lp + 8u);
            if (us > 0u) *out_us_frame = us;
            *out_w = vid_u32le(data + lp + 8u + 32u);
            *out_h = vid_u32le(data + lp + 8u + 36u);
          }
          lp += 8u + (((size_t)hsz + 1u) & ~(size_t)1u);
        }
      } else if (vid_eq4(ltype, "movi")) {
        while (lp + 8u <= lend) {
          uint32_t msz = vid_u32le(data + lp + 4u);
          if (msz > lend - (lp + 8u)) break;
          if (data[lp + 2u] == 'd' &&
              (data[lp + 3u] == 'c' || data[lp + 3u] == 'b') && msz > 0u) {
            if (out_jpg && count == target_idx) {
              *out_jpg = data + lp + 8u;
              *out_jpg_len = msz;
            }
            if (count < max_frames) count++;
          }
          lp += 8u + (((size_t)msz + 1u) & ~(size_t)1u);
        }
      }
    }
    pos += ((size_t)csz + 1u) & ~(size_t)1u;
  }
  *out_count = count;
  return (count == 0u) ? CAPY_VIDEO_ERR_CORRUPT_DATA : CAPY_VIDEO_OK;
}

int vid_gif_walk(const uint8_t *data, size_t size, uint32_t target_idx,
                        const struct capy_video_limits *lim,
                        const struct capy_image_allocator *alloc, int decode,
                        struct capy_video_info *info,
                        struct capy_video_frame *out_frame) {
  uint32_t w, h, gct_cnt = 0u, count = 0u;
  const uint8_t *gct = 0;
  size_t pos = 13u;
  uint8_t gflags, bg_idx;
  int has_trans = 0;
  uint8_t trans_idx = 0u, disposal = 0u;
  uint32_t delay_ms = 100u;
  uint32_t *canvas = 0;
  struct vid_gif_tmp *tmp = 0;
  size_t i, out_bytes;

  if (size < 13u) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
  w = vid_u16le(data + 6u);
  h = vid_u16le(data + 8u);
  gflags = data[10];
  bg_idx = data[11];
  if (w == 0u || h == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (w > lim->max_width || h > lim->max_height) {
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  }
  out_bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
  if (out_bytes > lim->max_output_bytes) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  if (gflags & 0x80u) {
    gct_cnt = 1u << ((gflags & 0x07u) + 1u);
    if ((size_t)gct_cnt * 3u > size - pos) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    gct = data + pos;
    pos += (size_t)gct_cnt * 3u;
  }
  if (decode) {
    if (sizeof(*tmp) > lim->max_temporary_bytes) {
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    }
    canvas = (uint32_t *)alloc->alloc(out_bytes, alloc->user_data);
    if (!canvas) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    tmp = (struct vid_gif_tmp *)alloc->alloc(sizeof(*tmp), alloc->user_data);
    if (!tmp) {
      if (alloc->free) alloc->free(canvas, alloc->user_data);
      return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
    {
      uint32_t bg = 0xFF000000u;
      if (gct && bg_idx < gct_cnt) {
        bg = 0xFF000000u | ((uint32_t)gct[bg_idx * 3u] << 16) |
             ((uint32_t)gct[bg_idx * 3u + 1u] << 8) | gct[bg_idx * 3u + 2u];
      }
      for (i = 0u; i < (size_t)w * (size_t)h; ++i) canvas[i] = bg;
    }
  }

  while (pos < size) {
    uint8_t tag = data[pos++];
    if (tag == 0x3Bu) break;
    if (tag == 0x21u) {
      uint8_t label;
      if (pos >= size) break;
      label = data[pos++];
      if (label == 0xF9u && pos + 6u <= size && data[pos] == 4u) {
        uint8_t pf = data[pos + 1u];
        disposal = (pf >> 2) & 0x07u;
        has_trans = (pf & 0x01u) ? 1 : 0;
        delay_ms = (uint32_t)vid_u16le(data + pos + 2u) * 10u;
        if (delay_ms == 0u) delay_ms = 100u;
        trans_idx = data[pos + 4u];
      }
      while (pos < size) {
        uint8_t n = data[pos++];
        if (n == 0u) break;
        if ((size_t)n > size - pos) { pos = size; break; }
        pos += n;
      }
      continue;
    }
    if (tag == 0x2Cu) {
      uint32_t ileft, itop, iw, ih, lct_cnt = 0u;
      uint8_t lflags, min_cs;
      const uint8_t *lct = 0, *pal;
      uint32_t pal_cnt;
      if (pos + 10u > size) break;
      ileft = vid_u16le(data + pos);
      itop = vid_u16le(data + pos + 2u);
      iw = vid_u16le(data + pos + 4u);
      ih = vid_u16le(data + pos + 6u);
      lflags = data[pos + 8u];
      pos += 9u;
      if (lflags & 0x80u) {
        lct_cnt = 1u << ((lflags & 0x07u) + 1u);
        if ((size_t)lct_cnt * 3u > size - pos) break;
        lct = data + pos;
        pos += (size_t)lct_cnt * 3u;
      }
      if (pos >= size) break;
      min_cs = data[pos++];
      if (min_cs < 2u || min_cs > 8u) break;
      pal = lct ? lct : gct;
      pal_cnt = lct ? lct_cnt : gct_cnt;

      if (decode && count <= target_idx) {
        uint32_t clear = 1u << min_cs, eoi = clear + 1u, next_c = eoi + 1u;
        uint32_t cs = (uint32_t)min_cs + 1u, old_c = VID_GIF_LZW_MAX, first = 0u;
        uint32_t bit_buf = 0u, bit_cnt = 0u;
        uint8_t brem = 0u;
        uint64_t total_px = (uint64_t)iw * (uint64_t)ih, px_i = 0u;
        uint32_t ci;
        if (disposal == 2u) {
          for (i = 0u; i < (size_t)w * h; ++i) {
            uint32_t x = (uint32_t)(i % w), y = (uint32_t)(i / w);
            if (x >= ileft && x < ileft + iw && y >= itop && y < itop + ih) {
              canvas[i] = has_trans ? 0x00000000u : 0xFF000000u;
            }
          }
        }
        for (ci = 0u; ci < clear; ++ci) {
          tmp->prefix[ci] = VID_GIF_LZW_MAX;
          tmp->suffix[ci] = (uint8_t)ci;
        }
        while (px_i < total_px) {
          uint32_t code, in_c, cur, sp = 0u;
          while (bit_cnt < cs) {
            if (brem == 0u) {
              if (pos >= size) { px_i = total_px; break; }
              brem = data[pos++];
              if (brem == 0u) { px_i = total_px; break; }
            }
            if (pos >= size) { px_i = total_px; break; }
            bit_buf |= (uint32_t)data[pos++] << bit_cnt;
            bit_cnt += 8u;
            brem--;
          }
          if (bit_cnt < cs) break;
          code = bit_buf & ((1u << cs) - 1u);
          bit_buf >>= cs;
          bit_cnt -= cs;
          if (code == eoi) break;
          if (code == clear) { cs = (uint32_t)min_cs + 1u; next_c = eoi + 1u; old_c = VID_GIF_LZW_MAX; continue; }
          if (code > next_c || (code == next_c && old_c == VID_GIF_LZW_MAX)) break;
          in_c = code;
          cur = code;
          if (cur == next_c) { tmp->stack[sp++] = (uint8_t)first; cur = old_c; }
          while (cur >= clear && sp < VID_GIF_LZW_MAX) {
            tmp->stack[sp++] = tmp->suffix[cur];
            cur = tmp->prefix[cur];
          }
          if (sp >= VID_GIF_LZW_MAX) break;
          first = cur;
          tmp->stack[sp++] = (uint8_t)first;
          if (old_c != VID_GIF_LZW_MAX && next_c < VID_GIF_LZW_MAX) {
            tmp->prefix[next_c] = (uint16_t)old_c;
            tmp->suffix[next_c] = (uint8_t)first;
            next_c++;
            if (next_c == (1u << cs) && cs < 12u) cs++;
          }
          old_c = in_c;
          while (sp > 0u && px_i < total_px) {
            uint8_t cidx = tmp->stack[--sp];
            uint32_t cx = ileft + (uint32_t)(px_i % iw);
            uint32_t cy = itop + (uint32_t)(px_i / iw);
            if (cx < w && cy < h && (!has_trans || cidx != trans_idx) &&
                pal && cidx < pal_cnt) {
              canvas[(size_t)cy * w + cx] =
                  0xFF000000u | ((uint32_t)pal[cidx * 3u] << 16) |
                  ((uint32_t)pal[cidx * 3u + 1u] << 8) | pal[cidx * 3u + 2u];
            }
            px_i++;
          }
        }
        if (brem > 0u && (size_t)brem <= size - pos) pos += brem;
        while (pos < size) { uint8_t n = data[pos++]; if (n == 0u || (size_t)n > size - pos) break; pos += n; }
        if (count == target_idx) {
          if (alloc->free) alloc->free(tmp, alloc->user_data);
          out_frame->width = w;
          out_frame->height = h;
          out_frame->delay_ms = delay_ms;
          out_frame->index = target_idx;
          out_frame->pixels = canvas;
          out_frame->allocator = *alloc;
          return CAPY_VIDEO_OK;
        }
      } else {
        while (pos < size) {
          uint8_t n = data[pos++];
          if (n == 0u || (size_t)n > size - pos) break;
          pos += n;
        }
      }
      if (count < lim->max_frames) count++;
      if (!decode && count == 1u && info) info->default_delay_ms = delay_ms;
      has_trans = 0;
      disposal = 0u;
      continue;
    }
    break;
  }
  if (decode) {
    if (alloc->free) alloc->free(tmp, alloc->user_data);
    if (alloc->free) alloc->free(canvas, alloc->user_data);
    return CAPY_VIDEO_ERR_EOF;
  }
  if (count == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (info) {
    info->format = CAPY_VIDEO_FORMAT_GIF_ANIM;
    info->width = w;
    info->height = h;
    info->fps_num = (info->default_delay_ms > 0u) ? (1000u / info->default_delay_ms) : 10u;
    if (info->fps_num == 0u) info->fps_num = 1u;
    info->fps_den = 1u;
    info->frame_count = count;
  }
  return CAPY_VIDEO_OK;
}

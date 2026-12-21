#include "capy_video.h"
#include "h264_internal.h"
#include "mp4_demux.h"
#include "webm_demux.h"

#define VID_GIF_LZW_MAX 4096u

struct vid_gif_tmp {
  uint16_t prefix[VID_GIF_LZW_MAX];
  uint8_t suffix[VID_GIF_LZW_MAX];
  uint8_t stack[VID_GIF_LZW_MAX];
};

static uint16_t vid_u16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t vid_u32le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static int vid_eq4(const uint8_t *p, const char *s) {
  return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1] &&
         p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

static int vid_prefix(const uint8_t *data, size_t size, const char *s,
                      size_t len) {
  size_t i;
  if (size < len) return 0;
  for (i = 0u; i < len; ++i) {
    if (data[i] != (uint8_t)s[i]) return 0;
  }
  return 1;
}

static void vid_frame_reset(struct capy_video_frame *f) {
  if (!f) return;
  f->width = 0u;
  f->height = 0u;
  f->delay_ms = 0u;
  f->index = 0u;
  f->pixels = 0;
  f->allocator.alloc = 0;
  f->allocator.free = 0;
  f->allocator.user_data = 0;
}

static int vid_from_img_err(int rc) {
  switch (rc) {
    case CAPY_IMAGE_OK: return CAPY_VIDEO_OK;
    case CAPY_IMAGE_ERR_INVALID_ARGUMENT: return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
    case CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT: return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
    case CAPY_IMAGE_ERR_CORRUPT_DATA: return CAPY_VIDEO_ERR_CORRUPT_DATA;
    case CAPY_IMAGE_ERR_TRUNCATED_DATA: return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    case CAPY_IMAGE_ERR_OUT_OF_MEMORY: return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    case CAPY_IMAGE_ERR_RESOURCE_LIMIT: return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    default: return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
}

uint32_t capy_video_abi_version(void) { return CAPY_VIDEO_ABI_VERSION; }

void capy_video_default_limits(struct capy_video_limits *limits) {
  if (!limits) return;
  limits->max_width = CAPY_VIDEO_MAX_WIDTH;
  limits->max_height = CAPY_VIDEO_MAX_HEIGHT;
  limits->max_frames = CAPY_VIDEO_MAX_FRAMES;
  limits->max_output_bytes = (size_t)CAPY_VIDEO_MAX_WIDTH *
                             (size_t)CAPY_VIDEO_MAX_HEIGHT * sizeof(uint32_t);
  limits->max_temporary_bytes = limits->max_output_bytes;
}

const char *capy_video_format_name(enum capy_video_format format) {
  switch (format) {
    case CAPY_VIDEO_FORMAT_UNKNOWN: return "unknown";
    case CAPY_VIDEO_FORMAT_MJPEG: return "MJPEG";
    case CAPY_VIDEO_FORMAT_AVI_MJPEG: return "AVI-MJPEG";
    case CAPY_VIDEO_FORMAT_Y4M: return "Y4M";
    case CAPY_VIDEO_FORMAT_GIF_ANIM: return "GIF-ANIM";
    case CAPY_VIDEO_FORMAT_MP4_H264: return "MP4-H264";
    case CAPY_VIDEO_FORMAT_MP4_MJPEG: return "MP4-MJPEG";
    case CAPY_VIDEO_FORMAT_ANNEXB_H264: return "H264-ANNEXB";
    case CAPY_VIDEO_FORMAT_WEBM: return "WEBM";
  }
  return "unknown";
}

void capy_video_frame_free(struct capy_video_frame *frame) {
  if (!frame) return;
  if (frame->pixels && frame->allocator.free) {
    frame->allocator.free(frame->pixels, frame->allocator.user_data);
  }
  vid_frame_reset(frame);
}

static const uint8_t *vid_find_mjpeg_start(const uint8_t *data, size_t size,
                                           size_t pos) {
  while (pos + 1u < size) {
    if (data[pos] == 0xFFu && data[pos + 1u] == 0xD8u) return data + pos;
    pos++;
  }
  return 0;
}

static size_t vid_find_jpeg_end(const uint8_t *data, size_t size,
                                size_t soi_pos) {
  size_t pos = soi_pos + 2u;
  int in_scan = 0;
  while (pos + 1u < size) {
    uint8_t marker;
    if (!in_scan) {
      if (data[pos] != 0xFFu) {
        pos++;
        continue;
      }
      while (pos < size && data[pos] == 0xFFu) pos++;
      if (pos >= size) return 0u;
      marker = data[pos++];
      if (marker == 0xD8u || marker == 0x01u ||
          (marker >= 0xD0u && marker <= 0xD7u)) {
        continue;
      }
      if (marker == 0xD9u) return pos;
      if (pos + 2u > size) return 0u;
      {
        size_t slen = ((size_t)data[pos] << 8) | (size_t)data[pos + 1u];
        if (slen < 2u || slen > size - pos) return 0u;
        pos += slen;
        if (marker == 0xDAu) in_scan = 1;
      }
    } else {
      if (data[pos] == 0xFFu) {
        uint8_t next = data[pos + 1u];
        if (next == 0xD9u) return pos + 2u;
        if (next == 0x00u || (next >= 0xD0u && next <= 0xD7u) || next == 0xFFu) {
          pos += (next == 0xFFu) ? 1u : 2u;
          continue;
        }
        pos += 2u;
        continue;
      }
      pos++;
    }
  }
  return 0u;
}

int capy_video_detect_memory(const uint8_t *data, size_t size,
                             enum capy_video_format *out_format) {
  if (!data || !out_format) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out_format = CAPY_VIDEO_FORMAT_UNKNOWN;
  if (size >= 12u && vid_eq4(data, "RIFF") && vid_eq4(data + 8u, "AVI ")) {
    *out_format = CAPY_VIDEO_FORMAT_AVI_MJPEG;
    return CAPY_VIDEO_OK;
  }
  if (vid_prefix(data, size, "YUV4MPEG2 ", 10u)) {
    *out_format = CAPY_VIDEO_FORMAT_Y4M;
    return CAPY_VIDEO_OK;
  }
  if (size >= 6u && (vid_prefix(data, size, "GIF87a", 6u) ||
                     vid_prefix(data, size, "GIF89a", 6u))) {
    *out_format = CAPY_VIDEO_FORMAT_GIF_ANIM;
    return CAPY_VIDEO_OK;
  }
  if (webm_detect_memory(data, size) == CAPY_VIDEO_OK) {
    *out_format = CAPY_VIDEO_FORMAT_WEBM;
    return CAPY_VIDEO_OK;
  }
  {
    enum mp4_video_codec mc = MP4_CODEC_NONE;
    if (mp4_detect_memory(data, size, &mc) == CAPY_VIDEO_OK) {
      if (mc == MP4_CODEC_H264) {
        *out_format = CAPY_VIDEO_FORMAT_MP4_H264;
        return CAPY_VIDEO_OK;
      }
      if (mc == MP4_CODEC_MJPEG) {
        *out_format = CAPY_VIDEO_FORMAT_MP4_MJPEG;
        return CAPY_VIDEO_OK;
      }
      return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
    }
  }
  if (h264_annexb_detect(data, size) == CAPY_VIDEO_OK) {
    *out_format = CAPY_VIDEO_FORMAT_ANNEXB_H264;
    return CAPY_VIDEO_OK;
  }
  if (vid_find_mjpeg_start(data, size, 0u) != 0) {
    *out_format = CAPY_VIDEO_FORMAT_MJPEG;
    return CAPY_VIDEO_OK;
  }
  return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
}

static int vid_y4m_parse_header(const uint8_t *data, size_t size,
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

static size_t vid_y4m_frame_bytes(uint32_t w, uint32_t h) {
  size_t y = (size_t)w * (size_t)h;
  size_t uvw = ((size_t)w + 1u) / 2u;
  size_t uvh = ((size_t)h + 1u) / 2u;
  return y + 2u * uvw * uvh;
}

static int vid_y4m_next_frame(const uint8_t *data, size_t size, size_t *pos,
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

static uint32_t vid_clamp_u8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint32_t)v;
}

static int vid_avi_walk(const uint8_t *data, size_t size, uint32_t target_idx,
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

static int vid_gif_walk(const uint8_t *data, size_t size, uint32_t target_idx,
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

int capy_video_probe_memory(const uint8_t *data, size_t size,
                            const struct capy_video_limits *limits,
                            struct capy_video_info *out_info) {
  struct capy_video_limits def_lim;
  const struct capy_video_limits *lim;
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  int rc;
  if (!data || !out_info) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  capy_video_default_limits(&def_lim);
  lim = limits ? limits : &def_lim;
  out_info->format = CAPY_VIDEO_FORMAT_UNKNOWN;
  out_info->width = 0u;
  out_info->height = 0u;
  out_info->fps_num = 0u;
  out_info->fps_den = 1u;
  out_info->frame_count = 0u;
  out_info->default_delay_ms = 40u;

  rc = capy_video_detect_memory(data, size, &fmt);
  if (rc != CAPY_VIDEO_OK) return rc;
  out_info->format = fmt;
  if (fmt == CAPY_VIDEO_FORMAT_Y4M) {
    size_t pos = 0u, fb;
    const uint8_t *dummy = 0;
    rc = vid_y4m_parse_header(data, size, &out_info->width, &out_info->height,
                              &out_info->fps_num, &out_info->fps_den, &pos);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (out_info->width > lim->max_width || out_info->height > lim->max_height) {
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    }
    fb = vid_y4m_frame_bytes(out_info->width, out_info->height);
    while (out_info->frame_count < lim->max_frames &&
           vid_y4m_next_frame(data, size, &pos, fb, &dummy) == CAPY_VIDEO_OK) {
      out_info->frame_count++;
    }
    out_info->default_delay_ms =
        out_info->fps_num ? (uint32_t)(((uint64_t)out_info->fps_den * 1000u) /
                                       out_info->fps_num)
                          : 40u;
    if (out_info->default_delay_ms == 0u) out_info->default_delay_ms = 40u;
    return out_info->frame_count ? CAPY_VIDEO_OK : CAPY_VIDEO_ERR_CORRUPT_DATA;
  }
  if (fmt == CAPY_VIDEO_FORMAT_AVI_MJPEG) {
    uint32_t us = 40000u;
    rc = vid_avi_walk(data, size, 0u, lim->max_frames, &out_info->width,
                      &out_info->height, &us, &out_info->frame_count, 0, 0);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (out_info->width > lim->max_width || out_info->height > lim->max_height) {
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    }
    out_info->default_delay_ms = (us >= 1000u) ? (us / 1000u) : 40u;
    out_info->fps_num = (out_info->default_delay_ms > 0u) ? (1000u / out_info->default_delay_ms) : 25u;
    return CAPY_VIDEO_OK;
  }
  if (fmt == CAPY_VIDEO_FORMAT_GIF_ANIM) {
    return vid_gif_walk(data, size, 0u, lim, 0, 0, out_info, 0);
  }
  if (fmt == CAPY_VIDEO_FORMAT_MP4_H264 || fmt == CAPY_VIDEO_FORMAT_MP4_MJPEG) {
    struct mp4_demux m;
    rc = mp4_parse_memory(data, size, lim->max_frames, &m);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (m.codec == MP4_CODEC_H264 && m.sps_count > 0u) {
      struct h264_sps sps;
      if (h264_parse_sps(data + m.sps[0].offset, m.sps[0].size, &sps) == CAPY_VIDEO_OK) {
        m.width = sps.width;
        m.height = sps.height;
      }
    }
    if (m.width == 0u || m.height == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (m.width > lim->max_width || m.height > lim->max_height) {
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    }
    out_info->width = m.width;
    out_info->height = m.height;
    out_info->fps_num = m.fps_num;
    out_info->fps_den = m.fps_den;
    out_info->frame_count = m.sample_count;
    out_info->default_delay_ms = m.default_delay_ms;
    return CAPY_VIDEO_OK;
  }
  if (fmt == CAPY_VIDEO_FORMAT_ANNEXB_H264) {
    return h264_annexb_probe(data, size, lim, out_info);
  }
  if (fmt == CAPY_VIDEO_FORMAT_WEBM) {
    struct webm_demux w;
    rc = webm_parse_memory(data, size, lim->max_frames, &w);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (w.width > lim->max_width || w.height > lim->max_height) {
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    }
    out_info->width = w.width;
    out_info->height = w.height;
    out_info->fps_num = w.fps_num;
    out_info->fps_den = w.fps_den;
    out_info->frame_count = w.frame_count;
    out_info->default_delay_ms = w.default_delay_ms;
    return CAPY_VIDEO_OK;
  }
  if (fmt == CAPY_VIDEO_FORMAT_MJPEG) {
    size_t pos = 0u;
    const uint8_t *first_jpg = 0;
    size_t first_len = 0u;
    while (out_info->frame_count < lim->max_frames) {
      const uint8_t *s = vid_find_mjpeg_start(data, size, pos);
      size_t end;
      if (!s) break;
      end = vid_find_jpeg_end(data, size, (size_t)(s - data));
      if (end == 0u) break;
      if (!first_jpg) {
        first_jpg = s;
        first_len = end - (size_t)(s - data);
      }
      out_info->frame_count++;
      pos = end;
    }
    if (!first_jpg) return CAPY_VIDEO_ERR_CORRUPT_DATA;
    {
      struct capy_image_metadata im;
      rc = vid_from_img_err(capy_image_query_memory(first_jpg, first_len, &im));
      if (rc != CAPY_VIDEO_OK) return rc;
      out_info->width = im.width;
      out_info->height = im.height;
    }
    out_info->fps_num = 15u;
    out_info->default_delay_ms = 66u;
    return CAPY_VIDEO_OK;
  }
  return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
}

int capy_video_decode_frame(const uint8_t *data, size_t size,
                            uint32_t frame_index,
                            const struct capy_image_allocator *allocator,
                            const struct capy_video_limits *limits,
                            struct capy_video_frame *out_frame) {
  struct capy_video_limits def_lim;
  const struct capy_video_limits *lim;
  enum capy_video_format fmt = CAPY_VIDEO_FORMAT_UNKNOWN;
  int rc;
  vid_frame_reset(out_frame);
  if (!data || !allocator || !allocator->alloc || !out_frame) {
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  }
  capy_video_default_limits(&def_lim);
  lim = limits ? limits : &def_lim;
  if (frame_index >= lim->max_frames) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  rc = capy_video_detect_memory(data, size, &fmt);
  if (rc != CAPY_VIDEO_OK) return rc;

  if (fmt == CAPY_VIDEO_FORMAT_Y4M) {
    uint32_t w = 0u, h = 0u, fn = 25u, fd = 1u, idx = 0u, y, x;
    size_t pos = 0u, fb, uvw, out_bytes;
    const uint8_t *plane = 0;
    uint32_t *px;
    rc = vid_y4m_parse_header(data, size, &w, &h, &fn, &fd, &pos);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (w > lim->max_width || h > lim->max_height) {
      return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    }
    out_bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
    if (out_bytes > lim->max_output_bytes) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
    fb = vid_y4m_frame_bytes(w, h);
    for (idx = 0u; idx <= frame_index; ++idx) {
      rc = vid_y4m_next_frame(data, size, &pos, fb, &plane);
      if (rc != CAPY_VIDEO_OK) return rc;
    }
    px = (uint32_t *)allocator->alloc(out_bytes, allocator->user_data);
    if (!px) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    uvw = ((size_t)w + 1u) / 2u;
    {
      const uint8_t *yp = plane;
      const uint8_t *up = plane + (size_t)w * (size_t)h;
      const uint8_t *vp = up + uvw * (((size_t)h + 1u) / 2u);
      for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
          int32_t c = (int32_t)yp[(size_t)y * w + x] - 16;
          int32_t d = (int32_t)up[(size_t)(y / 2u) * uvw + (x / 2u)] - 128;
          int32_t e = (int32_t)vp[(size_t)(y / 2u) * uvw + (x / 2u)] - 128;
          uint32_t r = vid_clamp_u8((298 * c + 409 * e + 128) >> 8);
          uint32_t g = vid_clamp_u8((298 * c - 100 * d - 208 * e + 128) >> 8);
          uint32_t b = vid_clamp_u8((298 * c + 516 * d + 128) >> 8);
          px[(size_t)y * w + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
      }
    }
    out_frame->width = w;
    out_frame->height = h;
    out_frame->delay_ms = fn ? (uint32_t)(((uint64_t)fd * 1000u) / fn) : 40u;
    if (out_frame->delay_ms == 0u) out_frame->delay_ms = 40u;
    out_frame->index = frame_index;
    out_frame->pixels = px;
    out_frame->allocator = *allocator;
    return CAPY_VIDEO_OK;
  }

  if (fmt == CAPY_VIDEO_FORMAT_GIF_ANIM) {
    return vid_gif_walk(data, size, frame_index, lim, allocator, 1, 0, out_frame);
  }
  if (fmt == CAPY_VIDEO_FORMAT_MP4_H264) {
    struct mp4_demux m;
    rc = mp4_parse_memory(data, size, lim->max_frames, &m);
    if (rc != CAPY_VIDEO_OK) return rc;
    return h264_mp4_decode_frame(data, size, &m, frame_index, allocator, lim,
                                 out_frame);
  }
  if (fmt == CAPY_VIDEO_FORMAT_ANNEXB_H264) {
    return h264_annexb_decode_frame(data, size, frame_index, allocator, lim,
                                    out_frame);
  }

  {
    const uint8_t *jpg = 0;
    size_t jpg_len = 0u;
    uint32_t delay_ms = 66u;
    struct capy_image_limits ilim;
    struct capy_image_rgba32 rgba;
    if (fmt == CAPY_VIDEO_FORMAT_MP4_MJPEG) {
      struct mp4_demux m;
      struct mp4_sample_info samp;
      rc = mp4_parse_memory(data, size, lim->max_frames, &m);
      if (rc != CAPY_VIDEO_OK) return rc;
      rc = mp4_get_sample(data, size, &m, frame_index, &samp);
      if (rc != CAPY_VIDEO_OK) return rc;
      jpg = data + samp.offset;
      jpg_len = samp.size;
      delay_ms = samp.duration_ms;
    } else if (fmt == CAPY_VIDEO_FORMAT_WEBM) {
      struct webm_demux w;
      struct webm_frame_info fi;
      rc = webm_parse_memory(data, size, lim->max_frames, &w);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (w.codec != WEBM_CODEC_MJPEG) return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
      rc = webm_get_frame(data, size, &w, frame_index, &fi);
      if (rc != CAPY_VIDEO_OK) return rc;
      jpg = data + fi.offset;
      jpg_len = fi.size;
      delay_ms = fi.delay_ms;
    } else if (fmt == CAPY_VIDEO_FORMAT_AVI_MJPEG) {
      uint32_t aw, ah, us, cnt;
      rc = vid_avi_walk(data, size, frame_index, lim->max_frames, &aw, &ah, &us,
                        &cnt, &jpg, &jpg_len);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (!jpg || jpg_len == 0u) return CAPY_VIDEO_ERR_EOF;
      delay_ms = (us >= 1000u) ? (us / 1000u) : 40u;
    } else if (fmt == CAPY_VIDEO_FORMAT_MJPEG) {
      size_t pos = 0u;
      uint32_t idx = 0u;
      while (pos < size) {
        const uint8_t *s = vid_find_mjpeg_start(data, size, pos);
        size_t end;
        if (!s) break;
        end = vid_find_jpeg_end(data, size, (size_t)(s - data));
        if (end == 0u) break;
        if (idx == frame_index) {
          jpg = s;
          jpg_len = end - (size_t)(s - data);
          break;
        }
        idx++;
        pos = end;
      }
      if (!jpg) return CAPY_VIDEO_ERR_EOF;
    }
    ilim.max_width = lim->max_width;
    ilim.max_height = lim->max_height;
    ilim.max_output_bytes = lim->max_output_bytes;
    ilim.max_temporary_bytes = lim->max_temporary_bytes;
    rc = vid_from_img_err(
        capy_jpeg_decode_memory_limited(jpg, jpg_len, allocator, &ilim, &rgba));
    if (rc != CAPY_VIDEO_OK) return rc;
    out_frame->width = rgba.width;
    out_frame->height = rgba.height;
    out_frame->delay_ms = delay_ms;
    out_frame->index = frame_index;
    out_frame->pixels = rgba.pixels;
    out_frame->allocator = rgba.allocator;
    return CAPY_VIDEO_OK;
  }
}

struct capy_video_session {
  const uint8_t *data;
  size_t size;
  enum capy_video_format format;
  struct capy_image_allocator allocator;
  struct capy_video_limits limits;
  struct capy_video_info info;
  struct mp4_demux mp4;
  struct h264_dec *h264;
  uint32_t next_sample;
  uint32_t output_index;
  int flushing;
};

int capy_video_session_open(const uint8_t *data, size_t size,
                            const struct capy_image_allocator *allocator,
                            const struct capy_video_limits *limits,
                            struct capy_video_info *out_info,
                            struct capy_video_session **out_session) {
  struct capy_video_session *s;
  struct capy_video_info info;
  struct capy_video_limits def_lim;
  const struct capy_video_limits *lim;
  int rc;
  if (!data || !allocator || !allocator->alloc || !out_session)
    return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  *out_session = 0;
  capy_video_default_limits(&def_lim);
  lim = limits ? limits : &def_lim;
  rc = capy_video_probe_memory(data, size, lim, &info);
  if (rc != CAPY_VIDEO_OK) return rc;
  s = (struct capy_video_session *)allocator->alloc(sizeof(*s), allocator->user_data);
  if (!s) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  s->data = data;
  s->size = size;
  s->format = info.format;
  s->allocator = *allocator;
  s->limits = *lim;
  s->info = info;
  s->h264 = 0;
  s->next_sample = 0u;
  s->output_index = 0u;
  s->flushing = 0;
  if (info.format == CAPY_VIDEO_FORMAT_MP4_H264) {
    rc = mp4_parse_memory(data, size, lim->max_frames, &s->mp4);
    if (rc != CAPY_VIDEO_OK) {
      if (allocator->free) allocator->free(s, allocator->user_data);
      return rc;
    }
    s->h264 = h264_session_create(data, size, &s->mp4, allocator);
    if (!s->h264) {
      if (allocator->free) allocator->free(s, allocator->user_data);
      return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
    }
  }
  if (out_info) *out_info = info;
  *out_session = s;
  return CAPY_VIDEO_OK;
}

int capy_video_session_next_frame(struct capy_video_session *session,
                                  struct capy_video_frame *out_frame) {
  if (!session || !out_frame) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  vid_frame_reset(out_frame);
  if (session->format == CAPY_VIDEO_FORMAT_MP4_H264 && session->h264) {
    int got = 0, rc;
    while (!got) {
      if (session->next_sample < session->mp4.sample_count) {
        rc = h264_session_decode_sample(session->h264, session->data,
                                        session->size, &session->mp4,
                                        session->next_sample++,
                                        &session->allocator, &session->limits,
                                        0, out_frame, &got);
        if (rc != CAPY_VIDEO_OK) return rc;
      } else {
        rc = h264_session_decode_sample(session->h264, session->data,
                                        session->size, &session->mp4, 0u,
                                        &session->allocator, &session->limits,
                                        1, out_frame, &got);
        if (rc != CAPY_VIDEO_OK) return rc;
        if (!got) return CAPY_VIDEO_ERR_EOF;
      }
    }
    out_frame->index = session->output_index++;
    return CAPY_VIDEO_OK;
  }
  if (session->output_index >= session->info.frame_count)
    return CAPY_VIDEO_ERR_EOF;
  {
    int rc = capy_video_decode_frame(session->data, session->size,
                                     session->output_index, &session->allocator,
                                     &session->limits, out_frame);
    if (rc == CAPY_VIDEO_OK) session->output_index++;
    return rc;
  }
}

int capy_video_session_seek(struct capy_video_session *session,
                            uint32_t target_frame) {
  if (!session) return CAPY_VIDEO_ERR_INVALID_ARGUMENT;
  if (target_frame >= session->info.frame_count) target_frame = 0u;
  if (session->format == CAPY_VIDEO_FORMAT_MP4_H264 && session->h264) {
    uint32_t kf = mp4_find_keyframe(session->data, session->size,
                                    &session->mp4, target_frame);
    h264_session_reset(session->h264);
    session->next_sample = kf;
    session->output_index = target_frame;
    while (kf < target_frame) {
      struct capy_video_frame tmp;
      int got = 0, rc;
      rc = h264_session_decode_sample(session->h264, session->data,
                                      session->size, &session->mp4,
                                      session->next_sample++,
                                      &session->allocator, &session->limits,
                                      0, &tmp, &got);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (got) { capy_video_frame_free(&tmp); kf++; }
      if (session->next_sample >= session->mp4.sample_count) break;
    }
    return CAPY_VIDEO_OK;
  }
  session->output_index = target_frame;
  return CAPY_VIDEO_OK;
}

void capy_video_session_close(struct capy_video_session *session) {
  struct capy_image_allocator alloc;
  if (!session) return;
  alloc = session->allocator;
  if (session->h264) h264_session_destroy(session->h264, &alloc);
  if (alloc.free) alloc.free(session, alloc.user_data);
}

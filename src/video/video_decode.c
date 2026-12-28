#include "capy_video.h"
#include "internal/video_internal.h"
#include "internal/h264_internal.h"
#include "internal/mp4_demux.h"
#include "internal/webm_demux.h"
#include "internal/vp8_internal.h"
#include "internal/webp_internal.h"
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
#include "vp9_decoder.h"
#include "vp9_hbd.h"

static int vid_vp9_to_frame(const struct vp9_kf_frame *kf, uint32_t delay_ms,
                            uint32_t index, const struct capy_image_allocator *alloc,
                            const struct capy_video_limits *lim,
                            struct capy_video_frame *out_frame) {
  size_t out_bytes;
  uint32_t *px;
  int rc;
  if (!kf || !alloc || !alloc->alloc || !out_frame ||
      kf->width == 0u || kf->height == 0u) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (kf->width > lim->max_width || kf->height > lim->max_height)
    return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  out_bytes = (size_t)kf->width * (size_t)kf->height * sizeof(uint32_t);
  if (out_bytes > lim->max_output_bytes) return CAPY_VIDEO_ERR_RESOURCE_LIMIT;
  px = (uint32_t *)alloc->alloc(out_bytes, alloc->user_data);
  if (!px) return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
  rc = vp9_frame_to_argb32(kf, px);
  if (rc != CAPY_VIDEO_OK) {
    if (alloc->free) alloc->free(px, alloc->user_data);
    return rc;
  }
  out_frame->width = kf->width; out_frame->height = kf->height;
  out_frame->delay_ms = delay_ms; out_frame->index = index;
  out_frame->pixels = px; out_frame->allocator = *alloc;
  return CAPY_VIDEO_OK;
}

static int vid_vp9_get_sample(const uint8_t *data, size_t size, int is_mp4,
                              const struct mp4_demux *mp4,
                              const struct webm_demux *webm, uint32_t idx,
                              size_t *off, size_t *sz, uint32_t *dms) {
  if (is_mp4) {
    struct mp4_sample_info si;
    int rc = mp4_get_sample(data, size, mp4, idx, &si);
    if (rc != CAPY_VIDEO_OK) return rc;
    *off = si.offset; *sz = si.size; *dms = si.duration_ms;
  } else {
    struct webm_frame_info fi;
    int rc = webm_get_frame(data, size, webm, idx, &fi);
    if (rc != CAPY_VIDEO_OK) return rc;
    *off = fi.offset; *sz = fi.size; *dms = fi.delay_ms;
  }
  return (*off > size || *sz > size - *off || *sz == 0u)
             ? CAPY_VIDEO_ERR_TRUNCATED_DATA : CAPY_VIDEO_OK;
}

static int vid_vp9_decode_sample(const uint8_t *data, size_t size, int is_mp4,
                                 const struct mp4_demux *mp4,
                                 const struct webm_demux *webm, uint32_t frame_idx,
                                 const struct capy_image_allocator *alloc,
                                 const struct capy_video_limits *lim,
                                 struct capy_video_frame *out_frame) {
  struct vp9_decoder *v9 = 0;
  uint32_t kf = is_mp4 ? mp4_find_keyframe(data, size, mp4, frame_idx)
                       : webm_find_keyframe(data, size, webm, frame_idx);
  int rc = vp9_decoder_open(&v9, alloc, lim->max_width, lim->max_height);
  if (rc != CAPY_VIDEO_OK) return rc;
  for (uint32_t i = kf; i <= frame_idx && rc == CAPY_VIDEO_OK; ++i) {
    size_t off = 0u, sz = 0u;
    uint32_t dms = 0u;
    struct vp9_kf_frame pf;
    int show = 0;
    rc = vid_vp9_get_sample(data, size, is_mp4, mp4, webm, i, &off, &sz, &dms);
    if (rc != CAPY_VIDEO_OK) break;
    rc = vp9_decoder_decode_packet(v9, data + off, sz, &pf, &show);
    if (rc != CAPY_VIDEO_OK) break;
    if (i == frame_idx)
      rc = show ? vid_vp9_to_frame(&pf, dms, frame_idx, alloc, lim, out_frame)
                : CAPY_VIDEO_ERR_CORRUPT_DATA;
    if (show) vp9_kf_frame_free(&pf);
  }
  vp9_decoder_close(v9);
  return rc;
}
#endif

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
    case CAPY_VIDEO_FORMAT_MP4_VP9: return "MP4-VP9";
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
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
      if (mc == MP4_CODEC_VP9) {
        *out_format = CAPY_VIDEO_FORMAT_MP4_VP9;
        return CAPY_VIDEO_OK;
      }
#endif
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
  if (fmt == CAPY_VIDEO_FORMAT_MP4_H264 || fmt == CAPY_VIDEO_FORMAT_MP4_MJPEG ||
      fmt == CAPY_VIDEO_FORMAT_MP4_VP9) {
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
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  if (fmt == CAPY_VIDEO_FORMAT_MP4_VP9) {
    struct mp4_demux m;
    rc = mp4_parse_memory(data, size, lim->max_frames, &m);
    if (rc != CAPY_VIDEO_OK) return rc;
    return vid_vp9_decode_sample(data, size, 1, &m, 0, frame_index,
                                 allocator, lim, out_frame);
  }
#endif
  if (fmt == CAPY_VIDEO_FORMAT_ANNEXB_H264) {
    return h264_annexb_decode_frame(data, size, frame_index, allocator, lim,
                                    out_frame);
  }
  if (fmt == CAPY_VIDEO_FORMAT_WEBM) {
    struct webm_demux w;
    struct webm_frame_info fi;
    struct capy_image_limits ilim;
    struct capy_image_rgba32 rgba;
    rc = webm_parse_memory(data, size, lim->max_frames, &w);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (w.codec != WEBM_CODEC_VP8 && w.codec != WEBM_CODEC_MJPEG
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
        && w.codec != WEBM_CODEC_VP9
#endif
        ) {
      return CAPY_VIDEO_ERR_UNSUPPORTED_FORMAT;
    }
    rc = webm_get_frame(data, size, &w, frame_index, &fi);
    if (rc != CAPY_VIDEO_OK) return rc;
    if (fi.offset > size || fi.size > size - fi.offset || fi.size == 0u) {
      return CAPY_VIDEO_ERR_TRUNCATED_DATA;
    }
    ilim.max_width = lim->max_width;
    ilim.max_height = lim->max_height;
    ilim.max_output_bytes = lim->max_output_bytes;
    ilim.max_temporary_bytes = lim->max_temporary_bytes;
    if (w.codec == WEBM_CODEC_VP8) {
      if (frame_index == 0u && vp8_frame_is_keyframe(data + fi.offset, fi.size)) {
        rc = vid_from_img_err(wp_decode_vp8_chunk(data + fi.offset, fi.size,
                                                  allocator, &ilim, &rgba));
        if (rc != CAPY_VIDEO_OK) return rc;
        out_frame->width = rgba.width;
        out_frame->height = rgba.height;
        out_frame->delay_ms = fi.delay_ms;
        out_frame->index = frame_index;
        out_frame->pixels = rgba.pixels;
        out_frame->allocator = rgba.allocator;
        return CAPY_VIDEO_OK;
      }
      {
        struct vp8_video_dec *vdec = 0;
        uint32_t kf = webm_find_keyframe(data, size, &w, frame_index);
        uint32_t idx;
        rc = vp8_video_dec_create(&vdec, allocator);
        if (rc != CAPY_VIDEO_OK) return rc;
        for (idx = kf; idx <= frame_index; ++idx) {
          struct webm_frame_info sfi;
          int show = 0;
          rc = webm_get_frame(data, size, &w, idx, &sfi);
          if (rc != CAPY_VIDEO_OK) break;
          if (sfi.offset > size || sfi.size > size - sfi.offset || sfi.size == 0u) {
            rc = CAPY_VIDEO_ERR_TRUNCATED_DATA;
            break;
          }
          if (idx == frame_index) {
            rc = vp8_video_dec_decode(vdec, data + sfi.offset, sfi.size, lim,
                                      out_frame, &show);
            if (rc == CAPY_VIDEO_OK && !show) {
              rc = CAPY_VIDEO_ERR_CORRUPT_DATA;
            } else if (rc == CAPY_VIDEO_OK) {
              out_frame->delay_ms = sfi.delay_ms;
              out_frame->index = frame_index;
            }
          } else {
            rc = vp8_video_dec_decode(vdec, data + sfi.offset, sfi.size, lim, 0, &show);
          }
          if (rc != CAPY_VIDEO_OK) break;
        }
        vp8_video_dec_destroy(vdec);
        return rc;
      }
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
    } else if (w.codec == WEBM_CODEC_VP9) {
      return vid_vp9_decode_sample(data, size, 0, 0, &w, frame_index,
                                   allocator, lim, out_frame);
#endif
    } else {
      rc = vid_from_img_err(capy_jpeg_decode_memory_limited(
          data + fi.offset, fi.size, allocator, &ilim, &rgba));
    }
    if (rc != CAPY_VIDEO_OK) return rc;
    out_frame->width = rgba.width;
    out_frame->height = rgba.height;
    out_frame->delay_ms = fi.delay_ms;
    out_frame->index = frame_index;
    out_frame->pixels = rgba.pixels;
    out_frame->allocator = rgba.allocator;
    return CAPY_VIDEO_OK;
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
  struct webm_demux webm;
  struct h264_dec *h264;
  struct vp8_video_dec *vp8;
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  struct vp9_decoder *vp9;
#endif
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
  s->vp8 = 0;
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  s->vp9 = 0;
#endif
  s->next_sample = 0u;
  s->output_index = 0u;
  s->flushing = 0;
  if (info.format == CAPY_VIDEO_FORMAT_MP4_H264 ||
      info.format == CAPY_VIDEO_FORMAT_MP4_VP9) {
    rc = mp4_parse_memory(data, size, lim->max_frames, &s->mp4);
    if (rc != CAPY_VIDEO_OK) {
      if (allocator->free) allocator->free(s, allocator->user_data);
      return rc;
    }
    if (info.format == CAPY_VIDEO_FORMAT_MP4_H264) {
      s->h264 = h264_session_create(data, size, &s->mp4, allocator);
      if (!s->h264) {
        if (allocator->free) allocator->free(s, allocator->user_data);
        return CAPY_VIDEO_ERR_OUT_OF_MEMORY;
      }
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
    } else {
      rc = vp9_decoder_open(&s->vp9, allocator, lim->max_width, lim->max_height);
      if (rc != CAPY_VIDEO_OK) {
        if (allocator->free) allocator->free(s, allocator->user_data);
        return rc;
      }
#endif
    }
  } else if (info.format == CAPY_VIDEO_FORMAT_WEBM) {
    rc = webm_parse_memory(data, size, lim->max_frames, &s->webm);
    if (rc != CAPY_VIDEO_OK) {
      if (allocator->free) allocator->free(s, allocator->user_data);
      return rc;
    }
    if (s->webm.codec == WEBM_CODEC_VP8) {
      rc = vp8_video_dec_create(&s->vp8, allocator);
      if (rc != CAPY_VIDEO_OK) {
        if (allocator->free) allocator->free(s, allocator->user_data);
        return rc;
      }
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
    } else if (s->webm.codec == WEBM_CODEC_VP9) {
      rc = vp9_decoder_open(&s->vp9, allocator, lim->max_width, lim->max_height);
      if (rc != CAPY_VIDEO_OK) {
        if (allocator->free) allocator->free(s, allocator->user_data);
        return rc;
      }
#endif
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
  if (session->format == CAPY_VIDEO_FORMAT_WEBM && session->vp8) {
    while (session->next_sample < session->webm.frame_count) {
      struct webm_frame_info fi;
      int show = 0, rc;
      rc = webm_get_frame(session->data, session->size, &session->webm,
                          session->next_sample++, &fi);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (fi.offset > session->size || fi.size > session->size - fi.offset ||
          fi.size == 0u)
        return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      rc = vp8_video_dec_decode(session->vp8, session->data + fi.offset,
                                fi.size, &session->limits, out_frame, &show);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (show) {
        out_frame->delay_ms = fi.delay_ms;
        out_frame->index = session->output_index++;
        return CAPY_VIDEO_OK;
      }
    }
    return CAPY_VIDEO_ERR_EOF;
  }
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  if ((session->format == CAPY_VIDEO_FORMAT_WEBM ||
       session->format == CAPY_VIDEO_FORMAT_MP4_VP9) && session->vp9) {
    int is_mp4 = (session->format == CAPY_VIDEO_FORMAT_MP4_VP9);
    uint32_t total = is_mp4 ? session->mp4.sample_count : session->webm.frame_count;
    while (session->next_sample < total) {
      size_t off = 0u, sz = 0u;
      uint32_t dms = 0u;
      struct vp9_kf_frame pf;
      int show = 0, rc;
      rc = vid_vp9_get_sample(session->data, session->size, is_mp4,
                              &session->mp4, &session->webm,
                              session->next_sample++, &off, &sz, &dms);
      if (rc != CAPY_VIDEO_OK) return rc;
      rc = vp9_decoder_decode_packet(session->vp9, session->data + off, sz, &pf, &show);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (show) {
        rc = vid_vp9_to_frame(&pf, dms, session->output_index++,
                              &session->allocator, &session->limits, out_frame);
        vp9_kf_frame_free(&pf);
        return rc;
      }
    }
    return CAPY_VIDEO_ERR_EOF;
  }
#endif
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
  if (session->format == CAPY_VIDEO_FORMAT_WEBM && session->vp8) {
    uint32_t kf = webm_find_keyframe(session->data, session->size,
                                     &session->webm, target_frame);
    vp8_video_dec_reset(session->vp8);
    session->next_sample = kf;
    session->output_index = kf;
    while (session->next_sample < target_frame) {
      struct webm_frame_info fi;
      int show = 0, rc;
      rc = webm_get_frame(session->data, session->size, &session->webm,
                          session->next_sample++, &fi);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (fi.offset > session->size || fi.size > session->size - fi.offset ||
          fi.size == 0u)
        return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      rc = vp8_video_dec_decode(session->vp8, session->data + fi.offset,
                                fi.size, &session->limits, 0, &show);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (show) session->output_index++;
    }
    return CAPY_VIDEO_OK;
  }
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  if ((session->format == CAPY_VIDEO_FORMAT_WEBM ||
       session->format == CAPY_VIDEO_FORMAT_MP4_VP9) && session->vp9) {
    int is_mp4 = (session->format == CAPY_VIDEO_FORMAT_MP4_VP9);
    uint32_t kf = is_mp4
        ? mp4_find_keyframe(session->data, session->size, &session->mp4, target_frame)
        : webm_find_keyframe(session->data, session->size, &session->webm, target_frame);
    int rc;
    vp9_decoder_close(session->vp9);
    session->vp9 = 0;
    rc = vp9_decoder_open(&session->vp9, &session->allocator,
                          session->limits.max_width, session->limits.max_height);
    if (rc != CAPY_VIDEO_OK) return rc;
    session->next_sample = kf;
    session->output_index = kf;
    while (session->next_sample < target_frame) {
      size_t off = 0u, sz = 0u;
      uint32_t dms = 0u;
      struct vp9_kf_frame pf;
      int show = 0;
      rc = vid_vp9_get_sample(session->data, session->size, is_mp4,
                              &session->mp4, &session->webm,
                              session->next_sample++, &off, &sz, &dms);
      if (rc != CAPY_VIDEO_OK) return rc;
      rc = vp9_decoder_decode_packet(session->vp9, session->data + off, sz, &pf, &show);
      if (rc != CAPY_VIDEO_OK) return rc;
      if (show) { vp9_kf_frame_free(&pf); session->output_index++; }
    }
    return CAPY_VIDEO_OK;
  }
#endif
  session->output_index = target_frame;
  return CAPY_VIDEO_OK;
}

void capy_video_session_close(struct capy_video_session *session) {
  struct capy_image_allocator alloc;
  if (!session) return;
  alloc = session->allocator;
  if (session->h264) h264_session_destroy(session->h264, &alloc);
  if (session->vp8) vp8_video_dec_destroy(session->vp8);
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  if (session->vp9) vp9_decoder_close(session->vp9);
#endif
  if (alloc.free) alloc.free(session, alloc.user_data);
}

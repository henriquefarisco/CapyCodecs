/*
 * Streaming error classifier & honest codec/MIME support queries.
 * Only codecs/profiles with full verified decode paths return supported (1/2).
 */
#include "capy_video.h"

static char vc_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static const char *vc_skip_ws(const char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  return s;
}

static int vc_ieq_n(const char *a, size_t alen, const char *lit) {
  size_t i = 0u;
  while (lit[i] != '\0') {
    if (i >= alen || vc_lower(a[i]) != vc_lower(lit[i])) return 0;
    i++;
  }
  return i == alen;
}

static int vc_iprefix_n(const char *a, size_t alen, const char *lit) {
  size_t i = 0u;
  while (lit[i] != '\0') {
    if (i >= alen || vc_lower(a[i]) != vc_lower(lit[i])) return 0;
    i++;
  }
  return 1;
}

static size_t vc_token_len(const char *s, char stop1, char stop2) {
  size_t n = 0u;
  while (s[n] != '\0' && s[n] != stop1 && s[n] != stop2) n++;
  while (n > 0u && (s[n - 1u] == ' ' || s[n - 1u] == '\t' || s[n - 1u] == '"')) n--;
  return n;
}

int capy_video_stream_classify(int err) {
  switch (err) {
    case CAPY_VIDEO_OK: return CAPY_VIDEO_STREAM_OK;
    case CAPY_VIDEO_ERR_TRUNCATED_DATA: return CAPY_VIDEO_STREAM_NEED_DATA;
    case CAPY_VIDEO_ERR_EOF: return CAPY_VIDEO_STREAM_EOF;
    case CAPY_VIDEO_ERR_RESOURCE_LIMIT: return CAPY_VIDEO_STREAM_QUOTA;
    default: return CAPY_VIDEO_STREAM_INVALID;
  }
}

static int vc_codec_token_ok(const char *tok, size_t len, int container_kind,
                             uint32_t extra_audio_mask) {
  if (len == 0u) return 0;
  /* container_kind: 1=mp4, 2=webm, 3=mjpeg/avi, 4=y4m, 5=gif, 6=audio/mp4, 7=audio/ogg, 8=audio/wav */
  if (vc_ieq_n(tok, len, "h264") || vc_ieq_n(tok, len, "mp4-h264") ||
      vc_ieq_n(tok, len, "avc1") || vc_ieq_n(tok, len, "avc3")) {
    return container_kind == 1 || container_kind == 0;
  }
  if (vc_iprefix_n(tok, len, "avc1.") || vc_iprefix_n(tok, len, "avc3.")) {
    /* Baseline/Constrained Baseline (42xxxx), Main (4Dxxxx), and High 4:2:0
     * 8-bit (64xxxx) are verified against real ffmpeg fixtures. */
    if (len >= 7u &&
        ((vc_lower(tok[5]) == '4' && vc_lower(tok[6]) == '2') ||
         (vc_lower(tok[5]) == '4' && vc_lower(tok[6]) == 'd') ||
         (vc_lower(tok[5]) == '6' && vc_lower(tok[6]) == '4'))) {
      return container_kind == 1 || container_kind == 0;
    }
    return 0;
  }
  if (vc_ieq_n(tok, len, "vp8") || vc_ieq_n(tok, len, "v_vp8")) {
    return container_kind == 2 || container_kind == 0;
  }
#ifdef CAPYOS_HAVE_CAPYCODECS_VP9
  if (vc_ieq_n(tok, len, "vp9") || vc_ieq_n(tok, len, "v_vp9")) {
    return container_kind == 2 || container_kind == 0;
  }
  if (vc_iprefix_n(tok, len, "vp09.")) {
    /* Verified profiles: P0 8-bit 4:2:0, P1 8-bit 4:2:0/4:2:2/4:4:4, P2 10/12-bit 4:2:0, P3 10/12-bit 4:2:2/4:4:4. */
    if (len >= 7u && tok[5] == '0' &&
        (tok[6] >= '0' && tok[6] <= '3')) {
      int prof = (int)(tok[6] - '0');
      int ok = (len == 7u);
      if (!ok && len >= 13u && tok[7] == '.' && tok[10] == '.' &&
          tok[8] >= '0' && tok[8] <= '9' && tok[9] >= '0' && tok[9] <= '9') {
        int bd_ok = (prof >= 2) ? (tok[11] == '1' && (tok[12] == '0' || tok[12] == '2'))
                                : (tok[11] == '0' && tok[12] == '8');
        if (bd_ok) {
          if (len == 13u) {
            ok = 1;
          } else if (tok[13] == '.' &&
                     (len < 16u ||
                      (tok[14] == '0' &&
                       (((prof == 1 || prof == 3) && tok[15] >= '0' && tok[15] <= '3') ||
                        ((prof == 0 || prof == 2) && (tok[15] == '0' || tok[15] == '1'))) &&
                       (len == 16u || tok[16] == '.')))) {
            ok = 1;
          }
        }
      }
      if (ok) return container_kind == 1 || container_kind == 2 || container_kind == 0;
    }
    return 0;
  }
#endif
  if (vc_ieq_n(tok, len, "mjpeg") || vc_ieq_n(tok, len, "mp4-mjpeg") ||
      vc_ieq_n(tok, len, "avi-mjpeg")) {
    return container_kind == 1 || container_kind == 2 || container_kind == 3 ||
           container_kind == 0;
  }
  if (vc_ieq_n(tok, len, "y4m")) return container_kind == 4 || container_kind == 0;
  if (vc_ieq_n(tok, len, "gif")) return container_kind == 5 || container_kind == 0;

  /* Audio codecs: honest gating on linked/verified container decode paths. */
  if (vc_ieq_n(tok, len, "mp4a.40.2")) {
    return (extra_audio_mask & CAPY_VIDEO_EXT_AUDIO_AAC_LC) != 0u &&
           (container_kind == 1 || container_kind == 6);
  }
  if (vc_ieq_n(tok, len, "vorbis")) {
    /* Ogg/Vorbis is always verified; WebM A_VORBIS requires linked userland bridge. */
    return container_kind == 7 ||
           (container_kind == 2 &&
            (extra_audio_mask & CAPY_VIDEO_EXT_AUDIO_VORBIS_WEBM) != 0u);
  }
  if (vc_ieq_n(tok, len, "pcm") || vc_ieq_n(tok, len, "wav")) {
    return container_kind == 8;
  }
  /* AV1, HEVC, HE-AAC, Opus, MP3, FLAC (and VP9 without build flag) are NOT claimed. */
  return 0;
}

int capy_video_codec_supported(const char *codec_name) {
  size_t len;
  if (!codec_name) return 0;
  codec_name = vc_skip_ws(codec_name);
  len = vc_token_len(codec_name, '\0', ',');
  return vc_codec_token_ok(codec_name, len, 0, 0u);
}

int capy_video_can_play_mime_ex(const char *mime, const char *codecs,
                                uint32_t extra_audio_mask) {
  int kind = 0;
  const char *p, *cptr = codecs;
  size_t tlen;
  if (!mime) return 0;
  p = vc_skip_ws(mime);
  tlen = vc_token_len(p, ';', '\0');
  if (vc_ieq_n(p, tlen, "video/mp4")) kind = 1;
  else if (vc_ieq_n(p, tlen, "video/webm")) kind = 2;
  else if (vc_ieq_n(p, tlen, "video/x-motion-jpeg") ||
           vc_ieq_n(p, tlen, "video/avi") ||
           vc_ieq_n(p, tlen, "video/x-msvideo")) kind = 3;
  else if (vc_ieq_n(p, tlen, "video/y4m")) kind = 4;
  else if (vc_ieq_n(p, tlen, "image/gif")) kind = 5;
  else if (vc_ieq_n(p, tlen, "audio/mp4")) kind = 6;
  else if (vc_ieq_n(p, tlen, "audio/ogg")) kind = 7;
  else if (vc_ieq_n(p, tlen, "audio/wav") || vc_ieq_n(p, tlen, "audio/x-wav")) kind = 8;
  else return 0;

  if (!cptr && p[tlen] == ';') {
    const char *q = vc_skip_ws(p + tlen + 1u);
    if (vc_iprefix_n(q, 7u, "codecs=") ||
        (vc_iprefix_n(q, 6u, "codecs") && *vc_skip_ws(q + 6u) == '=')) {
      while (*q != '\0' && *q != '=') q++;
      if (*q == '=') {
        q = vc_skip_ws(q + 1u);
        if (*q == '"') q++;
        cptr = q;
      }
    }
  }
  if (!cptr || *vc_skip_ws(cptr) == '\0' || *vc_skip_ws(cptr) == '"') return 1;

  int count = 0;
  p = cptr;
  while (*p != '\0' && *p != '"' && *p != ';') {
    p = vc_skip_ws(p);
    if (*p == '"' || *p == ';' || *p == '\0') break;
    size_t clen = vc_token_len(p, ',', '"');
    size_t semi = vc_token_len(p, ';', ',');
    if (semi < clen) clen = semi;
    if (!vc_codec_token_ok(p, clen, kind, extra_audio_mask)) return 0;
    count++;
    while (*p != '\0' && *p != ',' && *p != '"' && *p != ';') p++;
    if (*p == ',') p++;
  }
  return count > 0 ? 2 : 1;
}

int capy_video_can_play_mime(const char *mime, const char *codecs) {
  return capy_video_can_play_mime_ex(mime, codecs, 0u);
}

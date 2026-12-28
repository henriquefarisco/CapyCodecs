/*
 * src/audio/opus_decode.c — High-level freestanding Opus decoder (Ogg-Opus &
 * WebM A_OPUS). Pure C11, injected allocator only, fail-closed on SILK/Hybrid.
 */
#include "opus_decode.h"
#include "internal/opus_math.h"

#define OPUS_DEFAULT_SCRATCH 8192u
#define OPUS_MAX_PACKETS 65536u

static float opus_gain_q8_to_lin(int16_t q8_db) {
  /* 10^(dB / 20) = 2^(dB * log2(10) / 20). */
  float db = (float)q8_db / 256.0f;
  float ex = db * (3.32192809f / 20.0f);
  return capy_opus_exp2f(capy_opus_fclamp(ex, -40.0f, 40.0f));
}

static int16_t float_to_s16(float x) {
  float s = x * 32767.0f;
  if (!capy_opus_is_finite(s)) return 0;
  if (s >= 32767.0f) return 32767;
  if (s <= -32768.0f) return -32768;
  return (int16_t)(s + (s >= 0.0f ? 0.5f : -0.5f));
}

int capy_opus_codec_supported(void) { return 1; }

int capy_opus_decoder_create(struct capy_opus_decoder **out,
                             int channels,
                             int16_t output_gain_q8,
                             const struct capy_audio_allocator *alloc) {
  struct capy_opus_decoder *dec;
  size_t fbuf_bytes;
  int rc;
  if (!out || !alloc || !alloc->alloc || !alloc->free)
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  if (channels < 1 || channels > 2) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;

  dec = (struct capy_opus_decoder *)alloc->alloc(sizeof(*dec), alloc->user_data);
  if (!dec) return CAPY_AUDIO_ERR_OUT_OF_MEMORY;
  capy_opus_memset(dec, 0u, sizeof(*dec));
  dec->alloc = *alloc;
  dec->channels = channels;
  dec->output_gain_q8 = output_gain_q8;
  dec->output_gain_lin = opus_gain_q8_to_lin(output_gain_q8);

  rc = capy_opus_celt_init(&dec->celt, channels, alloc);
  if (rc != CAPY_AUDIO_OK) {
    alloc->free(dec, alloc->user_data);
    return rc;
  }
  fbuf_bytes = (size_t)CAPY_OPUS_MAX_PKT_SAMPLES * (size_t)channels * sizeof(float);
  dec->frame_buf = (float *)alloc->alloc(fbuf_bytes, alloc->user_data);
  if (!dec->frame_buf) {
    capy_opus_celt_destroy(dec->celt);
    alloc->free(dec, alloc->user_data);
    return CAPY_AUDIO_ERR_OUT_OF_MEMORY;
  }
  capy_opus_memset(dec->frame_buf, 0u, fbuf_bytes);
  *out = dec;
  return CAPY_AUDIO_OK;
}

void capy_opus_decoder_destroy(struct capy_opus_decoder *dec) {
  struct capy_audio_allocator alloc;
  if (!dec) return;
  alloc = dec->alloc;
  if (dec->frame_buf) alloc.free(dec->frame_buf, alloc.user_data);
  if (dec->celt) capy_opus_celt_destroy(dec->celt);
  alloc.free(dec, alloc.user_data);
}

int capy_opus_decoder_decode_s16(struct capy_opus_decoder *dec,
                                 const uint8_t *packet, size_t packet_len,
                                 int16_t *pcm_out, size_t max_frames) {
  struct capy_opus_packet pkt;
  uint32_t f, produced = 0u;
  int rc;
  size_t i, total_samples;

  if (!dec || !packet || !pcm_out) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  rc = capy_opus_parse_packet(packet, packet_len, &pkt);
  if (rc != CAPY_AUDIO_OK) return rc;
  /* Fail closed on SILK / Hybrid: never silently emit fake decoded speech. */
  if (pkt.toc.mode != CAPY_OPUS_MODE_CELT) {
    return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
  }
  if ((size_t)pkt.total_samples > max_frames) {
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  }

  for (f = 0u; f < pkt.frame_count; ++f) {
    rc = capy_opus_celt_decode_frame(
        dec->celt,
        pkt.frames[f], pkt.frame_lens[f],
        pkt.toc.frame_samples,
        pkt.toc.stereo ? 2 : 1,
        pkt.toc.bw,
        dec->channels,
        dec->frame_buf + (size_t)produced * (size_t)dec->channels);
    if (rc != CAPY_AUDIO_OK) return rc;
    produced += pkt.toc.frame_samples;
  }

  total_samples = (size_t)produced * (size_t)dec->channels;
  for (i = 0u; i < total_samples; ++i) {
    pcm_out[i] = float_to_s16(dec->frame_buf[i] * dec->output_gain_lin);
  }
  return (int)produced;
}

/* ---- Dynamic PCM accumulator for container decode ---- */

struct opus_pcm_accum {
  struct capy_audio_allocator alloc;
  struct capy_opus_decoder *dec;
  const struct capy_audio_limits *limits;
  int channels;
  uint32_t pre_skip;
  uint32_t skipped;
  uint64_t frames;
  uint64_t cap_frames;
  int16_t *samples;
  int16_t *tmp_pkt;
  int err;
};

static int accum_grow(struct opus_pcm_accum *a, uint64_t need_frames) {
  uint64_t new_cap;
  size_t new_bytes, old_bytes;
  int16_t *np;
  if (need_frames <= a->cap_frames) return CAPY_AUDIO_OK;
  if (a->limits && need_frames > a->limits->max_frames)
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  new_cap = a->cap_frames ? a->cap_frames : 4800u;
  while (new_cap < need_frames) {
    if (new_cap > UINT64_MAX / 2u) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
    new_cap *= 2u;
  }
  if (a->limits && new_cap > a->limits->max_frames) new_cap = a->limits->max_frames;
  if (new_cap > (size_t)-1 / ((size_t)a->channels * sizeof(int16_t)))
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  new_bytes = (size_t)new_cap * (size_t)a->channels * sizeof(int16_t);
  if (a->limits && new_bytes > a->limits->max_output_bytes)
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  np = (int16_t *)a->alloc.alloc(new_bytes, a->alloc.user_data);
  if (!np) return CAPY_AUDIO_ERR_OUT_OF_MEMORY;
  if (a->samples && a->frames > 0u) {
    old_bytes = (size_t)a->frames * (size_t)a->channels * sizeof(int16_t);
    capy_opus_memcpy(np, a->samples, old_bytes);
  }
  if (a->samples) a->alloc.free(a->samples, a->alloc.user_data);
  a->samples = np;
  a->cap_frames = new_cap;
  return CAPY_AUDIO_OK;
}

static int accum_push_packet(struct opus_pcm_accum *a, const uint8_t *pkt,
                             size_t pkt_len, int64_t discard_ns) {
  int nframes, start = 0, keep, rc;
  if (a->err != CAPY_AUDIO_OK) return a->err;
  nframes = capy_opus_decoder_decode_s16(a->dec, pkt, pkt_len,
                                         a->tmp_pkt, CAPY_OPUS_MAX_PKT_SAMPLES);
  if (nframes < 0) { a->err = nframes; return nframes; }
  if (a->skipped < a->pre_skip) {
    uint32_t rem = a->pre_skip - a->skipped;
    if (rem >= (uint32_t)nframes) {
      a->skipped += (uint32_t)nframes;
      return CAPY_AUDIO_OK;
    }
    start = (int)rem;
    a->skipped = a->pre_skip;
  }
  keep = nframes - start;
  if (discard_ns > 0) {
    uint64_t drop = ((uint64_t)discard_ns * 48u + 500000u) / 1000000u;
    if (drop >= (uint64_t)keep) keep = 0;
    else keep -= (int)drop;
  }
  if (keep <= 0) return CAPY_AUDIO_OK;
  rc = accum_grow(a, a->frames + (uint64_t)keep);
  if (rc != CAPY_AUDIO_OK) { a->err = rc; return rc; }
  capy_opus_memcpy(a->samples + (size_t)a->frames * (size_t)a->channels,
                   a->tmp_pkt + (size_t)start * (size_t)a->channels,
                   (size_t)keep * (size_t)a->channels * sizeof(int16_t));
  a->frames += (uint64_t)keep;
  return CAPY_AUDIO_OK;
}

static int webm_pkt_cb(const uint8_t *pkt, size_t len,
                       int64_t discard_ns, void *ctx) {
  return accum_push_packet((struct opus_pcm_accum *)ctx, pkt, len, discard_ns);
}

int capy_opus_query_memory(const uint8_t *data, size_t size,
                           const struct capy_audio_limits *limits,
                           struct capy_audio_metadata *out_metadata) {
  int kind;
  if (!data || !out_metadata) return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  capy_opus_memset(out_metadata, 0u, sizeof(*out_metadata));
  if (limits && size > limits->max_input_bytes)
    return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  if (size < 12u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;
  kind = capy_opus_probe_container(data, size);
  if (kind == 1) {
    uint8_t scratch[512];
    struct capy_opus_ogg r;
    int rc = capy_opus_ogg_init(&r, data, size, limits, scratch, sizeof(scratch));
    if (rc != CAPY_AUDIO_OK) return rc;
    out_metadata->container = CAPY_AUDIO_CONTAINER_UNKNOWN;
    out_metadata->sample_format = CAPY_AUDIO_SAMPLE_S16_LE;
    out_metadata->sample_rate = 48000u;
    out_metadata->channels = r.head.channels;
    out_metadata->bits_per_sample = 16u;
    out_metadata->block_align = (uint16_t)(r.head.channels * 2u);
    return CAPY_AUDIO_OK;
  }
  if (kind == 2) {
    struct capy_opus_webm_info info;
    int rc = capy_opus_webm_parse(data, size, limits, &info);
    if (rc != CAPY_AUDIO_OK) return rc;
    out_metadata->container = CAPY_AUDIO_CONTAINER_UNKNOWN;
    out_metadata->sample_format = CAPY_AUDIO_SAMPLE_S16_LE;
    out_metadata->sample_rate = 48000u;
    out_metadata->channels = info.head.channels;
    out_metadata->bits_per_sample = 16u;
    out_metadata->block_align = (uint16_t)(info.head.channels * 2u);
    return CAPY_AUDIO_OK;
  }
  return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
}

int capy_opus_decode_memory(const uint8_t *data, size_t size,
                            const struct capy_audio_allocator *allocator,
                            const struct capy_audio_limits *limits,
                            struct capy_audio_pcm *out) {
  struct capy_audio_limits lim;
  struct opus_pcm_accum acc;
  int kind, rc;
  struct capy_opus_head head;
  uint32_t pre_skip = 0u;

  if (!data || !allocator || !allocator->alloc || !allocator->free || !out)
    return CAPY_AUDIO_ERR_INVALID_ARGUMENT;
  capy_opus_memset(out, 0u, sizeof(*out));
  if (limits) lim = *limits;
  else capy_audio_default_limits(&lim);
  if (size > lim.max_input_bytes) return CAPY_AUDIO_ERR_RESOURCE_LIMIT;
  if (size < 12u) return CAPY_AUDIO_ERR_TRUNCATED_DATA;

  kind = capy_opus_probe_container(data, size);
  if (kind == 0) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;

  capy_opus_memset(&acc, 0u, sizeof(acc));
  acc.alloc = *allocator;
  acc.limits = &lim;

  if (kind == 1) {
    struct capy_opus_ogg r;
    uint8_t *scratch = (uint8_t *)allocator->alloc(OPUS_DEFAULT_SCRATCH,
                                                     allocator->user_data);
    if (!scratch) return CAPY_AUDIO_ERR_OUT_OF_MEMORY;
    rc = capy_opus_ogg_init(&r, data, size, &lim, scratch, OPUS_DEFAULT_SCRATCH);
    if (rc != CAPY_AUDIO_OK) {
      allocator->free(scratch, allocator->user_data);
      return rc;
    }
    head = r.head;
    pre_skip = head.pre_skip;
    if (head.channels > 2u) {
      allocator->free(scratch, allocator->user_data);
      return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
    }
    acc.channels = (int)head.channels;
    acc.pre_skip = pre_skip;
    rc = capy_opus_decoder_create(&acc.dec, acc.channels, head.output_gain, allocator);
    if (rc != CAPY_AUDIO_OK) {
      allocator->free(scratch, allocator->user_data);
      return rc;
    }
    acc.tmp_pkt = (int16_t *)allocator->alloc(
        (size_t)CAPY_OPUS_MAX_PKT_SAMPLES * (size_t)acc.channels * sizeof(int16_t),
        allocator->user_data);
    if (!acc.tmp_pkt) {
      rc = CAPY_AUDIO_ERR_OUT_OF_MEMORY;
    } else {
      for (;;) {
        size_t pkt_len = 0u;
        uint64_t gran = 0u;
        int has_g = 0;
        rc = capy_opus_ogg_next(&r, scratch, OPUS_DEFAULT_SCRATCH,
                                &pkt_len, &gran, &has_g);
        if (rc == 0) break;
        if (rc < 0) break;
        rc = accum_push_packet(&acc, scratch, pkt_len, 0);
        if (rc != CAPY_AUDIO_OK) break;
      }
      if (rc == CAPY_AUDIO_OK && r.has_end_granule && r.end_granule > r.head.pre_skip) {
        uint64_t max_out = r.end_granule - r.head.pre_skip;
        if (acc.frames > max_out) acc.frames = max_out;
      }
    }
    allocator->free(scratch, allocator->user_data);
  } else {
    struct capy_opus_webm_info info;
    rc = capy_opus_webm_parse(data, size, &lim, &info);
    if (rc != CAPY_AUDIO_OK) return rc;
    head = info.head;
    if (head.channels > 2u) return CAPY_AUDIO_ERR_UNSUPPORTED_FORMAT;
    acc.channels = (int)head.channels;
    acc.pre_skip = info.pre_skip_48k;
    rc = capy_opus_decoder_create(&acc.dec, acc.channels, head.output_gain, allocator);
    if (rc != CAPY_AUDIO_OK) return rc;
    acc.tmp_pkt = (int16_t *)allocator->alloc(
        (size_t)CAPY_OPUS_MAX_PKT_SAMPLES * (size_t)acc.channels * sizeof(int16_t),
        allocator->user_data);
    if (!acc.tmp_pkt) {
      rc = CAPY_AUDIO_ERR_OUT_OF_MEMORY;
    } else {
      rc = capy_opus_webm_iterate(data, size, &info, OPUS_MAX_PACKETS,
                                  webm_pkt_cb, &acc);
    }
  }

  if (acc.tmp_pkt) allocator->free(acc.tmp_pkt, allocator->user_data);
  if (acc.dec) capy_opus_decoder_destroy(acc.dec);

  if (rc != CAPY_AUDIO_OK) {
    if (acc.samples) allocator->free(acc.samples, allocator->user_data);
    return rc;
  }

  out->metadata.container = CAPY_AUDIO_CONTAINER_UNKNOWN;
  out->metadata.sample_format = CAPY_AUDIO_SAMPLE_S16_LE;
  out->metadata.sample_rate = 48000u;
  out->metadata.channels = (uint16_t)acc.channels;
  out->metadata.bits_per_sample = 16u;
  out->metadata.block_align = (uint16_t)(acc.channels * 2u);
  out->metadata.frame_count = acc.frames;
  out->metadata.pcm_bytes = (size_t)acc.frames * (size_t)acc.channels * sizeof(int16_t);
  out->samples = (uint8_t *)acc.samples;
  out->allocator = *allocator;
  return CAPY_AUDIO_OK;
}

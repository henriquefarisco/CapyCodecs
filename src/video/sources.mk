# Owned build-time inventory for capy-codec-video v1.
CAPY_VIDEO_SOURCE_NAMES := video_decode.c video_containers.c video_caps.c mp4_demux.c \
 mp4_audio_demux.c mp4_frag.c mp4_stream.c webm_demux.c webm_stream.c vp8_pred.c vp8_decode.c \
 vp9_opus_probe.c h264_bitstream.c h264_cavlc.c h264_cabac.c \
 h264_pred.c h264_mb.c h264_mb_intra.c h264_mb_inter.c h264_tx8x8.c h264_decode.c
# Standalone VP9 Profile 0/1/2/3 decoder (kept out of kernel capyos64.bin budget).
CAPY_VIDEO_VP9_SRCS := vp9_probs.c vp9_bool.c vp9_header.c vp9_txfm.c vp9_intra.c vp9_tile.c vp9_loopfilter.c vp9_inter.c vp9_prob_adapt.c vp9_dec_mode.c vp9_hbd.c vp9_decoder.c
# Standalone AV1 Phase 1/2 foundation (kept out of kernel capyos64.bin budget).
CAPY_VIDEO_AV1_SRCS := av1_obu.c av1_entropy.c av1_frame.c

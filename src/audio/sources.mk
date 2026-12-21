# Owned build-time inventory for capy-codec-audio v1 (additive Vorbis feature).
CAPY_AUDIO_SOURCE_NAMES := audio.c wav_decode.c ogg_reader.c vorbis_decode.c vorbis_query.c \
 vorbis_headers.c vorbis_codebook.c vorbis_setup.c vorbis_huffman.c vorbis_vq.c \
 vorbis_floor1.c vorbis_floor1_packet.c vorbis_residue.c vorbis_coupling.c \
 vorbis_floor1_gain.c vorbis_mapping.c vorbis_residue_decode.c vorbis_packet.c \
 vorbis_window.c vorbis_mdct.c vorbis_synthesis.c vorbis_audio_packet.c
# Browser/userland-only AAC-LC decoder (kept out of kernel capyos64.bin budget).
CAPY_AUDIO_AAC_SRCS := aac_decode.c aac_syntax.c

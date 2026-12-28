# CapyCodecs

Version: 0.2.3

> **Status:** `0.2.3-alpha` (abaixo da `1.0`).

---

## 🇧🇷 Português

**CapyCodecs** define e implementa os codecs portáteis de imagem, áudio e vídeo do ecossistema CapyOS (PNG, JPEG, WebP/animado, QOI, WAV/PCM, Ogg/Vorbis S16LE, FLAC, WebM/Vorbis, H.264/MP4/fMP4, AAC-LC, VP8 intra, VP9 Perfis 0–3 e AV1 Fase 1–2), com alocador injetado e sem acesso direto a disco, rede ou dispositivos de áudio.

## 🇺🇸 English

**CapyCodecs** owns portable image, audio, and video codec contracts for CapyOS (`capy-codec-image`, `capy-codec-audio`, `capy-codec-video`), including bounded WAV/PCM and Ogg/Vorbis S16LE decoders using an injected allocator with no file, network, or device access.

## 🇪🇸 Español

**CapyCodecs** implementa los códecs portátiles de imagen, audio y video para CapyOS (PNG, JPEG, WebP, QOI, WAV/PCM, Ogg/Vorbis S16LE, H.264/MP4/fMP4, AAC-LC y VP8 intra), sin acceso directo a archivos, red ni dispositivos.

---

## Validação / Validation

```sh
make validate
make vorbis-decode-test
```

Documentação de contratos: [`docs/compatibility.md`](docs/compatibility.md).

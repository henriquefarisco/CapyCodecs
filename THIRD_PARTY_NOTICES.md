# Third-party notices

## Xiph.Org libvorbis MDCT

`src/audio/vorbis_mdct.c` adapts the backward-MDCT structure from libvorbis
1.3.7. The original project is available at https://github.com/xiph/vorbis.

Copyright (c) 2002-2020 Xiph.org Foundation

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

- Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.
- Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.
- Neither the name of the Xiph.org Foundation nor the names of its contributors
  may be used to endorse or promote products derived from this software without
  specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## ITU-T H.264 CABAC numeric tables (Cisco OpenH264)

`src/video/h264_cabac_tables.h` contains ITU-T H.264 standard numeric CABAC
context and range-LPS tables (Tables 9-11 through 9-23, 9-44, 9-45),
cross-checked against Cisco OpenH264 `common_tables.cpp` (BSD-2-Clause).
Project: https://github.com/cisco/openh264

Copyright (c) 2013, Cisco Systems. All rights reserved.
Redistribution and use in source and binary forms, with or without
modification, are permitted under the BSD 2-Clause License provided the
copyright notice, conditions, and disclaimer are retained.

## RFC 6386 VP8 default probability tables (WebM libwebp)

`src/image/webp_vp8_tables.h` contains RFC 6386 standard VP8 default token
and mode probability tables, cross-checked against WebM libwebp `tree_dec.c`
(BSD-3-Clause). Project: https://chromium.googlesource.com/webm/libwebp

Copyright (c) 2010, Google Inc. All rights reserved.
Redistribution and use in source and binary forms, with or without
modification, are permitted under the BSD 3-Clause License provided the
copyright notice, conditions, and disclaimer are retained.

## ISO/IEC 14496-3 AAC-LC Huffman and SWB tables (Symphonia)

`src/audio/aac_tables.h` contains ISO/IEC 14496-3 standard AAC-LC Huffman
codebook and scalefactor-band offset numeric constants, cross-checked against
Symphonia (MPL-2.0). Project: https://github.com/pdeljanov/Symphonia

Only normative numeric tables are derived; the decoder implementation in
`src/audio/aac_decode.c` is original CapyOS C11 code.

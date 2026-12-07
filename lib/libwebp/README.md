# libwebp (decoder only)

The WebP decoder from [libwebp](https://chromium.googlesource.com/webm/libwebp) 1.4.0, unmodified:
`src/dec`, `src/webp` (plus an empty `config.h`), the headers of `src/enc` (included by `src/dsp/lossless.h`), and the parts of `src/dsp` and `src/utils` that the decoder uses (plain C,
without the SSE/NEON/MIPS variants). Used by `src/term/picture.cpp` for `.webp` pictures.

BSD-3-Clause, see `COPYING`; patent grant in `PATENTS`.

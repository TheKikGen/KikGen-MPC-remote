# Third-party notices

Everything below is vendored in `third_party/` and compiled into the executable.
No system library beyond the platform APIs (X11, ALSA, Win32, WASAPI) is needed
at run time.

| Component | Version | Licence | Used for |
|---|---|---|---|
| stb_image | 2.34 | public domain (MIT alternative) | JPEG/PNG decoding |
| stb_image_write | 1.16 | public domain | PNG encoding, MJPEG frames |
| stb_truetype | 1.28 | public domain | TrueType text rasterisation |
| zstd (decoder subset) | 1.5.5 | BSD-3-Clause | Zstandard frame decompression of tile payloads |
| DejaVuSans | 2.37 | Bitstream Vera / DejaVu licence | embedded UI font (`src/app/ui_font_data.c`) |

The LZ4 block decoder in `src/core/image.cpp` is an original implementation of
the LZ4 block format (Yann Collet, BSD-2-Clause); no LZ4 source code is
included.

## Full texts

* **stb** — `stb_image.h`, `stb_image_write.h`, `stb_truetype.h`:
  "This software is available under two licenses, choose whichever you prefer:
  MIT License (MIT) or Public Domain (Unlicense)". See the headers in
  `third_party/stb/`.
* **zstd** — BSD-3-Clause, Copyright (c) Meta Platforms, Inc. and affiliates.
  See `third_party/zstd/LICENSE`.
* **DejaVu fonts** — based on Bitstream Vera Fonts copyright (c) 2003 Bitstream,
  Inc.; DejaVu changes are in the public domain. See the DejaVu licence at
  <https://dejavu-fonts.github.io/License.html>.

## dr_flac

`third_party/dr_flac.h` — FLAC decoder, v0.13.5, by David Reid (mackron).
Released under a choice of public domain (Unlicense) or MIT No Attribution.
Used to decode the device's "Lossless" audio format.

## JUCE

`src/core/juce_resampler.h` is a reimplementation of the behaviour of
`juce::ResamplingAudioSource` and `juce::Interpolators::LagrangeTraits`, written
from the JUCE 8.0.8 sources (https://github.com/juce-framework/JUCE) which are
published under the GPLv3 or a commercial licence. It is kept in its own file so
the licensing of the audio resampler can be decided separately from the rest of
this MIT-licensed project; replace it or obtain a JUCE licence before shipping a
binary that includes it.

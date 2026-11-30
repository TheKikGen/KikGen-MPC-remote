# third_party/stb

Vendored single-header libraries by Sean Barrett and contributors:

| file | purpose | license |
|---|---|---|
| `stb/stb_image.h` (v2.34) | JPEG/PNG decoding | public domain (MIT alternative available) |
| `stb/stb_image_write.h` | PNG/JPG encoding (screenshots, MJPEG frames) | public domain |
| `stb/stb_truetype.h` (v1.28) | TrueType rasterisation for the UI text | public domain |

Sources: https://github.com/nothings/stb — kept unmodified.

The UI font is DejaVuSans (Bitstream Vera licence), compiled into the binary as
`src/app/ui_font_data.c`.

Only these are used; no third-party UI framework, no Qt, no SDL.

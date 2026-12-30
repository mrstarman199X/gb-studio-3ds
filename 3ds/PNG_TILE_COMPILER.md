# Native PNG-to-Game-Boy tile conversion

This module is the first deterministic asset-compiler unit on the native 3DS path. It uses the upstream GB Studio grayscale tile index rule (green-channel thresholds), row-major 8x8 extraction, and the Game Boy two-bitplane tile layout. Common-tileset reuse and CGB horizontal/vertical tile-flip flags follow the same lookup order as GB Studio's background image compiler.

It vendors stb_image v2.34 for PNG decoding. stb_image is public domain (the source also offers MIT terms); its original header and license notice are retained at `3ds/include/stb_image.h`. The loader is compiled PNG-only and does not use stdio internally; the wrapper limits imported PNG files to 16 MiB and dimensions to 2040x2040 before converting them.

The converter can now write a GBVM-compatible generated background resource set into `PROJECT_BUILD_ROOT/src/data` and `PROJECT_BUILD_ROOT/include/data`: tileset(s), tilemap, optional CGB attributes, and the `background_t` record. Generated C structure names and fields follow the pinned GBVM runtime's types.

Current scope is grayscale/manual 2bpp backgrounds. It does not yet implement GB Studio auto-color palette extraction, mixed-color palette generation, scene compressed tilemap decoding, sprite metasprites/animation, fonts, avatars, emotes, music, or the full `compileData` stage. Those remain separate compiler tasks.

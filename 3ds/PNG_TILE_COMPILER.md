# Native PNG-to-Game-Boy tile conversion

This is the first deterministic asset-compiler stage on the native 3DS path. It uses GB Studio's grayscale tile index rule (green-channel thresholds), row-major 8x8 extraction, Game Boy two-bitplane tile layout, common-tile reuse, and CGB horizontal/vertical tile-flip lookup order.

It vendors stb_image v2.34 as a PNG-only decoder. stb_image is public domain (the source also offers MIT terms); its original header and notice are retained at `3ds/include/stb_image.h`. The loader caps PNG imports at 16 MiB and dimensions at 2040x2040.

The converter can write the GBVM-compatible generated C data files for one background: tileset C/header, tilemap C/header, and a `background_t` resource record, with optional CGB bank/attribute files. The project-level entry point currently walks the project's indexed background resources and generates these files for monochrome projects with manually defined grayscale tiles. It rejects color-mode projects and auto-color backgrounds rather than losing palette information.

This is only the background image stage, not `compileData` or a ROM compiler. A native monochrome scene tilemap pass now decodes GB Studio's base-36 run-length encoding, flattens visible layers in order, resolves tile references across source tilesets, preserves common-tileset order, and emits a GBVM background_t data set. CGB scene attributes, palette extraction, and autotile metadata still require additional work. CGB palette extraction, sprite metasprites and animation, fonts, avatars, emotes, music, sounds, script/event compilation, engine settings/plugin ejection, and full GBVM link integration also remain to be ported.

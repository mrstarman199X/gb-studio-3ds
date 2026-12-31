#ifndef GB_STUDIO_PNG_TILES_H
#define GB_STUDIO_PNG_TILES_H

#include <stddef.h>
#include <stdint.h>

#define GBS_GB_TILE_BYTES 16u
#define GBS_TILE_SCREEN_MAX 192u
#define GBS_TILE_COLOR_MAX 384u
#define GBS_TILE_VRAM_BANK_FLAG 0x08u
#define GBS_TILE_FLIP_X_FLAG 0x20u
#define GBS_TILE_FLIP_Y_FLAG 0x40u

typedef struct {
    const uint8_t *common_tiles; /* Packed sequence: common_count * 16 bytes. */
    size_t common_count;
    const uint8_t *tile_attributes; /* Optional one byte per source tile. */
    size_t tile_attribute_count;
    int color_only;
    int auto_tile_flip;
} GbsPngTileOptions;

typedef struct {
    uint16_t image_width;
    uint16_t image_height;
    uint16_t tiles_wide;
    uint16_t tiles_high;
    uint16_t source_tile_count;
    uint16_t unique_tile_count;
    uint16_t vram_bank_tiles[2];
    uint8_t *vram_bank_data[2]; /* Packed 2bpp tiles; one entry is 16 bytes. */
    uint8_t *tilemap;           /* Final Game Boy tile indices, row-major. */
    uint8_t *attributes;        /* CGB tile attributes, row-major. */
} GbsCompiledPngTiles;

/*
 * Convert a PNG into GB Studio-compatible row-major 8x8 2bpp tiles.
 * This matches GB Studio's grayscale tileDataIndexFn (green-channel thresholds),
 * tile packing order, common-tile lookup, and CGB tile-flip flags. The returned
 * bank buffers, tilemap and attributes are owned by the output until destroyed.
 *
 * Returns 1 on success, 0 on failure. A concise reason is written to error when
 * supplied. This first native converter handles the grayscale/manual-palette path;
 * GB Studio auto-color/palette extraction and sprite metasprites are separate work.
 */
int gbs_compile_png_tiles(const char *png_path, const GbsPngTileOptions *options,
                          GbsCompiledPngTiles *output,
                          char *error, size_t error_capacity);
void gbs_compiled_png_tiles_destroy(GbsCompiledPngTiles *output);


/* Decode a GB Studio sprite PNG to transparent/light/mid/dark pixel indexes. */
int gbs_read_png_sprite_pixels(const char *png_path, uint16_t *width,
                               uint16_t *height, uint8_t **pixels,
                               char *error, size_t error_capacity);

/* Load a tileset image as raw row-major 2bpp tiles without deduplication. */
int gbs_read_png_tile_sheet(const char *png_path, uint16_t *tiles_wide,
                            uint16_t *tiles_high, uint8_t **tile_data,
                            size_t *tile_count,
                            char *error, size_t error_capacity);

/*
 * Write GBVM-compatible src/data and include/data files for one converted
 * background image. Symbol must be a valid C identifier. If is_color is zero,
 * color attributes and bank-2 data are not emitted.
 */
int gbs_write_png_background_data(const char *build_root, const char *symbol,
                                  const char *name,
                                  const GbsCompiledPngTiles *tiles,
                                  int is_color,
                                  char *error, size_t error_capacity);

/* Emit one GBVM tileset_t resource from an unchanged row-major tile stream. */
int gbs_write_png_tileset_data(const char *build_root, const char *symbol,
                               const char *name, const uint8_t *tile_data,
                               size_t tile_count,
                               char *error, size_t error_capacity);

/* Emit one GBVM const unsigned char[] resource and its matching header. */
int gbs_write_png_byte_array_data(const char *build_root, const char *symbol,
                                  const char *name, const uint8_t *data,
                                  size_t length,
                                  char *error, size_t error_capacity);

/* Emit one indexed GBVM palette_t with its matching C/header pair. */
int gbs_write_gbvm_palette_data(const char *build_root, unsigned palette_index,
                                const char *name,
                                const char dmg[2][4][24], size_t dmg_count,
                                const uint16_t cgb[8][4], size_t cgb_count,
                                char *error, size_t error_capacity);

#endif

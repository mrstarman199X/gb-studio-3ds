#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_FAILURE_STRINGS
#define STBI_NO_THREAD_LOCALS
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "png_tiles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define GBS_PNG_MAX_FILE_BYTES (16u * 1024u * 1024u)
#define GBS_MAX_TILE_COUNT 16380u
#define GBS_TILEMAP_OFFSET 192u
#define GBS_TILE_FIRST_CHUNK 128u

typedef struct {
    uint32_t hash;
    uint16_t index_plus_one;
} TileHashEntry;

static void set_error(char *error, size_t capacity, const char *message) {
    if (!error || !capacity) return;
    snprintf(error, capacity, "%s", message ? message : "Unknown image error");
}

static uint32_t tile_hash(const uint8_t *tile) {
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < GBS_GB_TILE_BYTES; i++) {
        hash ^= tile[i];
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

static int tile_equal(const uint8_t *a, const uint8_t *b) {
    return memcmp(a, b, GBS_GB_TILE_BYTES) == 0;
}

static size_t table_slot(uint32_t hash, size_t mask) {
    return (size_t)(hash * 2654435761u) & mask;
}

static int lookup_tile(const TileHashEntry *table, size_t mask,
                       const uint8_t *tiles, const uint8_t *tile,
                       uint16_t *index) {
    uint32_t hash = tile_hash(tile);
    size_t slot = table_slot(hash, mask);
    for (size_t probes = 0; probes <= mask; probes++) {
        const TileHashEntry *entry = &table[slot];
        if (!entry->index_plus_one) return 0;
        if (entry->hash == hash) {
            uint16_t found = (uint16_t)(entry->index_plus_one - 1u);
            if (tile_equal(tiles + (size_t)found * GBS_GB_TILE_BYTES, tile)) {
                *index = found;
                return 1;
            }
        }
        slot = (slot + 1u) & mask;
    }
    return 0;
}

static int insert_tile(TileHashEntry *table, size_t mask, uint8_t *tiles,
                       size_t *tile_count, size_t tile_capacity,
                       const uint8_t *tile, uint16_t *index) {
    uint32_t hash = tile_hash(tile);
    size_t slot = table_slot(hash, mask);
    for (size_t probes = 0; probes <= mask; probes++) {
        TileHashEntry *entry = &table[slot];
        if (!entry->index_plus_one) {
            if (*tile_count >= tile_capacity || *tile_count >= UINT16_MAX)
                return 0;
            size_t at = *tile_count;
            memcpy(tiles + at * GBS_GB_TILE_BYTES, tile, GBS_GB_TILE_BYTES);
            *tile_count = at + 1u;
            entry->hash = hash;
            entry->index_plus_one = (uint16_t)(at + 1u);
            *index = (uint16_t)at;
            return 1;
        }
        if (entry->hash == hash) {
            uint16_t found = (uint16_t)(entry->index_plus_one - 1u);
            if (tile_equal(tiles + (size_t)found * GBS_GB_TILE_BYTES, tile)) {
                *index = found;
                return 1;
            }
        }
        slot = (slot + 1u) & mask;
    }
    return 0;
}

static void convert_pixels_to_tile(const stbi_uc *rgba, int image_width,
                                   unsigned tile_x, unsigned tile_y,
                                   uint8_t output[GBS_GB_TILE_BYTES]) {
    memset(output, 0, GBS_GB_TILE_BYTES);
    for (unsigned y = 0; y < 8; y++) {
        uint8_t bitplane_hi = 0;
        uint8_t bitplane_lo = 0;
        for (unsigned x = 0; x < 8; x++) {
            size_t pixel = ((size_t)(tile_y * 8u + y) * (size_t)image_width +
                            (size_t)(tile_x * 8u + x)) * 4u;
            unsigned green = rgba[pixel + 1u];
            unsigned shade = green < 65u ? 3u :
                             green < 130u ? 2u :
                             green < 205u ? 1u : 0u;
            uint8_t bit = (uint8_t)(1u << (7u - x));
            if (shade & 2u) bitplane_hi |= bit;
            if (shade & 1u) bitplane_lo |= bit;
        }
        output[y * 2u] = bitplane_hi;
        output[y * 2u + 1u] = bitplane_lo;
    }
}

static void flip_tile_x(const uint8_t in[16], uint8_t out[16]) {
    for (unsigned i = 0; i < 16; i++) {
        uint8_t v = in[i];
        v = (uint8_t)(((v & 0xf0u) >> 4) | ((v & 0x0fu) << 4));
        v = (uint8_t)(((v & 0xccu) >> 2) | ((v & 0x33u) << 2));
        out[i] = (uint8_t)(((v & 0xaau) >> 1) | ((v & 0x55u) << 1));
    }
}

static void flip_tile_y(const uint8_t in[16], uint8_t out[16]) {
    for (unsigned row = 0; row < 8; row++) {
        out[row * 2u] = in[(7u - row) * 2u];
        out[row * 2u + 1u] = in[(7u - row) * 2u + 1u];
    }
}

static void allocate_background_tile(size_t tile_index, size_t total_tiles,
                                     int color_only, size_t *bank,
                                     size_t *bank_index) {
    *bank = 0;
    *bank_index = tile_index;
    if (!color_only) return;
    if (tile_index < 128u) return;
    if (tile_index < 256u) {
        *bank = 1;
        *bank_index = tile_index - 128u;
        return;
    }
    *bank_index = 128u + (tile_index - 256u) / 2u;
    *bank = ((tile_index & 1u) != 0u) ? 1u : 0u;
    (void)total_tiles;
}

void gbs_compiled_png_tiles_destroy(GbsCompiledPngTiles *output) {
    if (!output) return;
    free(output->vram_bank_data[0]);
    free(output->vram_bank_data[1]);
    free(output->tilemap);
    free(output->attributes);
    memset(output, 0, sizeof(*output));
}

int gbs_compile_png_tiles(const char *png_path, const GbsPngTileOptions *options,
                          GbsCompiledPngTiles *output,
                          char *error, size_t error_capacity) {
    if (!png_path || !output) {
        set_error(error, error_capacity, "Missing PNG path or output buffer");
        return 0;
    }
    memset(output, 0, sizeof(*output));

    FILE *file = fopen(png_path, "rb");
    if (!file) {
        set_error(error, error_capacity, "Could not open PNG file");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        set_error(error, error_capacity, "Could not seek PNG file");
        return 0;
    }
    long file_length = ftell(file);
    if (file_length < 8 || (unsigned long)file_length > GBS_PNG_MAX_FILE_BYTES ||
        file_length > INT_MAX || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        set_error(error, error_capacity, "PNG file is empty or exceeds the 16 MiB import limit");
        return 0;
    }
    stbi_uc *file_data = (stbi_uc *)malloc((size_t)file_length);
    if (!file_data) {
        fclose(file);
        set_error(error, error_capacity, "Not enough memory to read PNG");
        return 0;
    }
    size_t bytes_read = fread(file_data, 1, (size_t)file_length, file);
    int io_ok = bytes_read == (size_t)file_length && !ferror(file);
    fclose(file);
    if (!io_ok) {
        free(file_data);
        set_error(error, error_capacity, "Could not read complete PNG file");
        return 0;
    }

    int width = 0, height = 0, source_channels = 0;
    stbi_uc *rgba = stbi_load_from_memory(file_data, (int)file_length,
                                          &width, &height, &source_channels, 4);
    free(file_data);
    if (!rgba) {
        set_error(error, error_capacity, "PNG decoder rejected this image");
        return 0;
    }
    if (width <= 0 || height <= 0 || width > 2040 || height > 2040) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Image dimensions must be between 1 and 2040 pixels");
        return 0;
    }

    unsigned tiles_wide = (unsigned)width / 8u;
    unsigned tiles_high = (unsigned)height / 8u;
    size_t source_count = (size_t)tiles_wide * tiles_high;
    if (!tiles_wide || !tiles_high || source_count > GBS_MAX_TILE_COUNT) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Image must contain 1 to 16,380 complete 8x8 tiles");
        return 0;
    }

    size_t common_count = options ? options->common_count : 0;
    const uint8_t *common = options ? options->common_tiles : NULL;
    if (common_count && !common) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Common tileset data is missing");
        return 0;
    }
    if (options && options->tile_attributes &&
        options->tile_attribute_count < source_count) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Tile attribute array is shorter than the image tilemap");
        return 0;
    }

    size_t tile_capacity = common_count + source_count;
    if (tile_capacity > UINT16_MAX) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Combined common and image tile count is too large");
        return 0;
    }
    size_t table_capacity = 256u;
    while (table_capacity < tile_capacity * 2u) table_capacity <<= 1;
    TileHashEntry *table = (TileHashEntry *)calloc(table_capacity, sizeof(*table));
    uint8_t *tiles = (uint8_t *)malloc(tile_capacity * GBS_GB_TILE_BYTES);
    uint16_t *source_map = (uint16_t *)malloc(source_count * sizeof(uint16_t));
    uint8_t *source_attrs = (uint8_t *)calloc(source_count, 1);
    if (!table || !tiles || !source_map || !source_attrs) {
        free(table); free(tiles); free(source_map); free(source_attrs);
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Not enough memory for tile conversion");
        return 0;
    }

    size_t unique_count = 0;
    size_t mask = table_capacity - 1u;
    uint16_t found_index = 0;
    for (size_t i = 0; i < common_count; i++) {
        if (!insert_tile(table, mask, tiles, &unique_count, tile_capacity,
                         common + i * GBS_GB_TILE_BYTES, &found_index)) {
            free(table); free(tiles); free(source_map); free(source_attrs);
            stbi_image_free(rgba);
            set_error(error, error_capacity, "Could not index common tileset data");
            return 0;
        }
    }

    uint8_t transformed_x[16], transformed_y[16], transformed_xy[16];
    int allow_flip = options && options->color_only && options->auto_tile_flip;
    for (size_t i = 0; i < source_count; i++) {
        unsigned tx = (unsigned)(i % tiles_wide);
        unsigned ty = (unsigned)(i / tiles_wide);
        uint8_t tile[16];
        convert_pixels_to_tile(rgba, width, tx, ty, tile);
        source_attrs[i] = options && options->tile_attributes
            ? options->tile_attributes[i] : 0;

        int matched = 0;
        if (allow_flip) {
            flip_tile_x(tile, transformed_x);
            flip_tile_y(tile, transformed_y);
            flip_tile_x(transformed_y, transformed_xy);
            const uint8_t *variants[4] = {tile, transformed_x, transformed_y, transformed_xy};
            const uint8_t masks[4] = {0, GBS_TILE_FLIP_X_FLAG, GBS_TILE_FLIP_Y_FLAG,
                                      GBS_TILE_FLIP_X_FLAG | GBS_TILE_FLIP_Y_FLAG};
            uint8_t base_attr = (uint8_t)(source_attrs[i] &
                (uint8_t)~(GBS_TILE_FLIP_X_FLAG | GBS_TILE_FLIP_Y_FLAG));
            for (unsigned v = 0; v < 4; v++) {
                if (lookup_tile(table, mask, tiles, variants[v], &found_index)) {
                    source_map[i] = found_index;
                    source_attrs[i] = (uint8_t)(base_attr | masks[v]);
                    matched = 1;
                    break;
                }
            }
            if (!matched) {
                if (!insert_tile(table, mask, tiles, &unique_count, tile_capacity,
                                 tile, &found_index)) {
                    free(table); free(tiles); free(source_map); free(source_attrs);
                    stbi_image_free(rgba);
                    set_error(error, error_capacity, "Could not add converted tile");
                    return 0;
                }
                source_map[i] = found_index;
                source_attrs[i] = base_attr;
            }
        } else {
            if (lookup_tile(table, mask, tiles, tile, &found_index)) {
                source_map[i] = found_index;
            } else if (!insert_tile(table, mask, tiles, &unique_count, tile_capacity,
                                    tile, &source_map[i])) {
                free(table); free(tiles); free(source_map); free(source_attrs);
                stbi_image_free(rgba);
                set_error(error, error_capacity, "Could not add converted tile");
                return 0;
            }
        }
    }
    stbi_image_free(rgba);
    free(table);

    int color_only = options && options->color_only;
    size_t max_tiles = color_only ? GBS_TILE_COLOR_MAX : GBS_TILE_SCREEN_MAX;
    if (unique_count > max_tiles) {
        free(tiles); free(source_map); free(source_attrs);
        set_error(error, error_capacity, color_only
            ? "Unique tiles exceed the Game Boy Color background limit of 384"
            : "Unique tiles exceed the Game Boy background limit of 192");
        return 0;
    }

    size_t bank_sizes[2] = {0, 0};
    size_t allocated_bank[GBS_TILE_COLOR_MAX];
    size_t allocated_index[GBS_TILE_COLOR_MAX];
    for (size_t i = 0; i < unique_count; i++) {
        allocate_background_tile(i, unique_count, color_only,
                                 &allocated_bank[i], &allocated_index[i]);
        bank_sizes[allocated_bank[i]]++;
    }

    output->vram_bank_data[0] = (uint8_t *)malloc(bank_sizes[0] * GBS_GB_TILE_BYTES);
    output->vram_bank_data[1] = bank_sizes[1]
        ? (uint8_t *)malloc(bank_sizes[1] * GBS_GB_TILE_BYTES) : NULL;
    output->tilemap = (uint8_t *)malloc(source_count);
    output->attributes = (uint8_t *)malloc(source_count);
    if (!output->vram_bank_data[0] ||
        (bank_sizes[1] && !output->vram_bank_data[1]) ||
        !output->tilemap || !output->attributes) {
        free(tiles); free(source_map); free(source_attrs);
        gbs_compiled_png_tiles_destroy(output);
        set_error(error, error_capacity, "Not enough memory for final Game Boy tiles");
        return 0;
    }

    size_t bank_write[2] = {0, 0};
    for (size_t i = 0; i < unique_count; i++) {
        size_t bank = allocated_bank[i];
        size_t slot = bank_write[bank]++;
        memcpy(output->vram_bank_data[bank] + slot * GBS_GB_TILE_BYTES,
               tiles + i * GBS_GB_TILE_BYTES, GBS_GB_TILE_BYTES);
    }
    for (size_t i = 0; i < source_count; i++) {
        size_t bank = allocated_bank[source_map[i]];
        size_t index = allocated_index[source_map[i]];
        size_t mapped = index;
        if (index >= GBS_TILE_FIRST_CHUNK) {
            size_t offset = GBS_TILEMAP_OFFSET > bank_sizes[bank]
                ? GBS_TILEMAP_OFFSET - bank_sizes[bank] : 0;
            mapped += offset;
        }
        if (mapped > 255u) {
            free(tiles); free(source_map); free(source_attrs);
            gbs_compiled_png_tiles_destroy(output);
            set_error(error, error_capacity, "Compiled tile index exceeds the Game Boy map range");
            return 0;
        }
        output->tilemap[i] = (uint8_t)mapped;
        output->attributes[i] = (uint8_t)(source_attrs[i] |
            (bank ? GBS_TILE_VRAM_BANK_FLAG : 0u));
    }

    output->image_width = (uint16_t)width;
    output->image_height = (uint16_t)height;
    output->tiles_wide = (uint16_t)tiles_wide;
    output->tiles_high = (uint16_t)tiles_high;
    output->source_tile_count = (uint16_t)source_count;
    output->unique_tile_count = (uint16_t)unique_count;
    output->vram_bank_tiles[0] = (uint16_t)bank_sizes[0];
    output->vram_bank_tiles[1] = (uint16_t)bank_sizes[1];

    free(tiles);
    free(source_map);
    free(source_attrs);
    set_error(error, error_capacity, "");
    return 1;
}

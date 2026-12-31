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
    (void)source_channels;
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


#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>

#define GBS_BUILD_PATH_CAP 1024

static int valid_symbol(const char *symbol) {
    if (!symbol || !*symbol) return 0;
    if (!(isalpha((unsigned char)*symbol) || *symbol == '_')) return 0;
    for (size_t i = 1; symbol[i]; i++) {
        if (!(isalnum((unsigned char)symbol[i]) || symbol[i] == '_')) return 0;
    }
    return 1;
}
static int make_directory(const char *path) {
    if (mkdir(path, 0777) == 0) return 1;
    if (errno != EEXIST) return 0;
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}
static int ensure_directory_tree(const char *path) {
    char copy[GBS_BUILD_PATH_CAP];
    size_t length = strlen(path);
    if (!length || length >= sizeof(copy)) return 0;
    memcpy(copy, path, length + 1u);
    for (char *p = copy; *p; p++) {
        if (*p != '/' || p == copy || p[-1] == ':') continue;
        char saved = *p;
        *p = '\0';
        if (*copy && !make_directory(copy)) return 0;
        *p = saved;
    }
    return make_directory(copy);
}
static void write_comment_text(FILE *file, const char *text) {
    if (!text) text = "";
    for (size_t i = 0; text[i]; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\n' || c == '\r' || c < 0x20 || c > 0x7e) c = ' ';
        fputc(c, file);
    }
}
static int write_array(FILE *file, const uint8_t *data, size_t length) {
    if (!file || (!data && length)) return 0;
    for (size_t i = 0; i < length; i++) {
        if (i % 16u == 0u && fputs("    ", file) == EOF) return 0;
        if (fprintf(file, "0x%02X%s", data[i],
                    i + 1u == length ? "" : ",") < 0) return 0;
        if (i % 16u == 15u || i + 1u == length) {
            if (fputc('\n', file) == EOF) return 0;
        } else if (fputc(' ', file) == EOF) return 0;
    }
    return 1;
}
static int write_atomic_file(const char *path, int (*writer)(FILE *, void *),
                             void *context) {
    char temporary[GBS_BUILD_PATH_CAP + 8];
    if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >=
        (int)sizeof(temporary)) return 0;
    FILE *file = fopen(temporary, "wb");
    if (!file) return 0;
    int ok = writer(file, context);
    if (fflush(file) != 0) ok = 0;
    if (fclose(file) != 0) ok = 0;
    if (ok) ok = rename(temporary, path) == 0;
    if (!ok) remove(temporary);
    return ok;
}
typedef struct {
    const char *symbol;
    const char *name;
    const uint8_t *data;
    size_t length;
    size_t tile_count;
    int type;
} GeneratedDataContext;
/* type 0: tileset struct, 1: byte array, 2: header */
static int write_generated_data(FILE *file, void *opaque) {
    GeneratedDataContext *ctx = (GeneratedDataContext *)opaque;
    if (ctx->type == 2) {
        char guard[160];
        size_t w = 0;
        for (size_t i = 0; ctx->symbol[i] && w + 3 < sizeof(guard); i++)
            guard[w++] = (char)toupper((unsigned char)ctx->symbol[i]);
        memcpy(guard + w, "_H", 3);
        if (fprintf(file,
            "#ifndef %s\n#define %s\n\n// ", guard, guard) < 0) return 0;
        write_comment_text(file, ctx->name ? ctx->name : ctx->symbol);
        if (fprintf(file,
            "\n\n#include \"gbs_types.h\"\n\n"
            "BANKREF_EXTERN(%s)\nextern %s %s%s;\n\n#endif\n",
            ctx->symbol,
            ctx->length == SIZE_MAX ? "const struct background_t" :
            ctx->length == SIZE_MAX - 1u ? "const struct tileset_t" :
            "const unsigned char",
            ctx->symbol,
            ctx->length == SIZE_MAX || ctx->length == SIZE_MAX - 1u ? "" : "[]") < 0)
            return 0;
        return 1;
    }
    if (ctx->type == 0) {
        if (fputs("#pragma bank 255\n\n// Tileset: ", file) == EOF) return 0;
        write_comment_text(file, ctx->name ? ctx->name : ctx->symbol);
        if (fprintf(file,
            "\n\n#include \"gbs_types.h\"\n\n"
            "BANKREF(%s)\n\nconst struct tileset_t %s = {\n"
            "    .n_tiles = %lu,\n    .tiles = {\n",
            ctx->symbol, ctx->symbol, (unsigned long)ctx->tile_count) < 0) return 0;
        if (!write_array(file, ctx->data, ctx->length)) return 0;
        return fputs("    }\n};\n", file) != EOF;
    }
    if (fputs("#pragma bank 255\n\n// ", file) == EOF) return 0;
    write_comment_text(file, ctx->name ? ctx->name : ctx->symbol);
    if (fprintf(file,
        "\n\n#include \"gbs_types.h\"\n\n"
        "BANKREF(%s)\n\nconst unsigned char %s[] = {\n",
        ctx->symbol, ctx->symbol) < 0) return 0;
    if (!write_array(file, ctx->data, ctx->length)) return 0;
    return fputs("};\n", file) != EOF;
}
typedef struct {
    const char *symbol;
    const char *name;
    const GbsCompiledPngTiles *tiles;
    int is_color;
    int type;
} BackgroundContext;
/* Emit a GBVM background_t struct and dependency includes. */
static int write_background_struct(FILE *file, void *opaque) {
    BackgroundContext *ctx = (BackgroundContext *)opaque;
    const char *symbol = ctx->symbol;
    const GbsCompiledPngTiles *tiles = ctx->tiles;
    int color = ctx->is_color;
    if (fputs("#pragma bank 255\n\n// Background: ", file) == EOF) return 0;
    write_comment_text(file, ctx->name ? ctx->name : symbol);
    if (fprintf(file,
        "\n\n#include \"gbs_types.h\"\n"
        "#include \"data/%s_tileset.h\"\n"
        "#include \"data/%s_tilemap.h\"\n",
        symbol, symbol) < 0) return 0;
    if (color && tiles->vram_bank_tiles[1] > 0 &&
        fprintf(file, "#include \"data/%s_cgb_tileset.h\"\n", symbol) < 0) return 0;
    if (color && fprintf(file, "#include \"data/%s_tilemap_attr.h\"\n", symbol) < 0)
        return 0;
    if (fprintf(file,
        "\nBANKREF(%s)\n\nconst struct background_t %s = {\n"
        "    .width = %u,\n    .height = %u,\n"
        "    .tileset = TO_FAR_PTR_T(%s_tileset),\n",
        symbol, symbol, tiles->tiles_wide, tiles->tiles_high, symbol) < 0) return 0;
    if (color && tiles->vram_bank_tiles[1] > 0) {
        if (fprintf(file, "    .cgb_tileset = TO_FAR_PTR_T(%s_cgb_tileset),\n", symbol) < 0)
            return 0;
    } else if (fputs("    .cgb_tileset = { NULL, NULL },\n", file) == EOF) return 0;
    if (fprintf(file, "    .tilemap = TO_FAR_PTR_T(%s_tilemap),\n", symbol) < 0)
        return 0;
    if (color) {
        if (fprintf(file, "    .cgb_tilemap_attr = TO_FAR_PTR_T(%s_tilemap_attr)\n", symbol) < 0)
            return 0;
    } else if (fputs("    .cgb_tilemap_attr = { NULL, NULL }\n", file) == EOF) return 0;
    return fputs("};\n", file) != EOF;
}
static int build_output_path(char *out, size_t capacity, const char *root,
                             const char *folder, const char *symbol,
                             const char *extension) {
    int n = snprintf(out, capacity, "%s/%s/%s.%s", root, folder, symbol, extension);
    return n >= 0 && (size_t)n < capacity;
}
int gbs_write_png_background_data(const char *build_root, const char *symbol,
                                  const char *name,
                                  const GbsCompiledPngTiles *tiles,
                                  int is_color,
                                  char *error, size_t error_capacity) {
    if (!build_root || !valid_symbol(symbol) || !tiles ||
        !tiles->tilemap || !tiles->attributes || !tiles->vram_bank_data[0]) {
        set_error(error, error_capacity, "Invalid background writer arguments");
        return 0;
    }
    char source_dir[GBS_BUILD_PATH_CAP], include_dir[GBS_BUILD_PATH_CAP];
    if (snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root) >=
            (int)sizeof(source_dir) ||
        snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root) >=
            (int)sizeof(include_dir)) {
        set_error(error, error_capacity, "Generated build directory path is too long");
        return 0;
    }
    if (!ensure_directory_tree(source_dir) ||
        !ensure_directory_tree(include_dir)) {
        set_error(error, error_capacity, "Could not create GBVM generated data folders");
        return 0;
    }

    char symbol_tileset[160], symbol_cgb[160], symbol_map[160], symbol_attr[160];
    if (snprintf(symbol_tileset, sizeof(symbol_tileset), "%s_tileset", symbol) >= (int)sizeof(symbol_tileset) ||
        snprintf(symbol_cgb, sizeof(symbol_cgb), "%s_cgb_tileset", symbol) >= (int)sizeof(symbol_cgb) ||
        snprintf(symbol_map, sizeof(symbol_map), "%s_tilemap", symbol) >= (int)sizeof(symbol_map) ||
        snprintf(symbol_attr, sizeof(symbol_attr), "%s_tilemap_attr", symbol) >= (int)sizeof(symbol_attr)) {
        set_error(error, error_capacity, "Generated background symbol is too long");
        return 0;
    }

    char path[GBS_BUILD_PATH_CAP];
    GeneratedDataContext data;
    memset(&data, 0, sizeof(data));
    data.name = name;
    data.type = 2;

    /* Bank 0 tileset */
    data.symbol = symbol_tileset;
    data.length = SIZE_MAX - 1u;
    if (!build_output_path(path, sizeof(path), source_dir, "", symbol_tileset, "c") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol_tileset,.name=name,.data=tiles->vram_bank_data[0],
            .length=(size_t)tiles->vram_bank_tiles[0]*16u,
            .tile_count=tiles->vram_bank_tiles[0],.type=0})) {
        set_error(error, error_capacity, "Could not write background tileset C source");
        return 0;
    }
    if (!build_output_path(path, sizeof(path), include_dir, "", symbol_tileset, "h") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol_tileset,.name=name,.length=SIZE_MAX-1u,.type=2})) {
        set_error(error, error_capacity, "Could not write background tileset header");
        return 0;
    }

    /* Optional second CGB tile bank */
    if (is_color && tiles->vram_bank_tiles[1] > 0) {
        if (!build_output_path(path, sizeof(path), source_dir, "", symbol_cgb, "c") ||
            !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
                .symbol=symbol_cgb,.name=name,.data=tiles->vram_bank_data[1],
                .length=(size_t)tiles->vram_bank_tiles[1]*16u,
                .tile_count=tiles->vram_bank_tiles[1],.type=0}) ||
            !build_output_path(path, sizeof(path), include_dir, "", symbol_cgb, "h") ||
            !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
                .symbol=symbol_cgb,.name=name,.length=SIZE_MAX-1u,.type=2})) {
            set_error(error, error_capacity, "Could not write second CGB tileset bank");
            return 0;
        }
    }

    /* Tilemap */
    if (!build_output_path(path, sizeof(path), source_dir, "", symbol_map, "c") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol_map,.name=symbol_map,.data=tiles->tilemap,
            .length=tiles->source_tile_count,.type=1}) ||
        !build_output_path(path, sizeof(path), include_dir, "", symbol_map, "h") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol_map,.name=symbol_map,.length=0,.type=2})) {
        set_error(error, error_capacity, "Could not write background tilemap data");
        return 0;
    }

    /* CGB palette/flip/priority attributes */
    if (is_color) {
        if (!build_output_path(path, sizeof(path), source_dir, "", symbol_attr, "c") ||
            !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
                .symbol=symbol_attr,.name=symbol_attr,.data=tiles->attributes,
                .length=tiles->source_tile_count,.type=1}) ||
            !build_output_path(path, sizeof(path), include_dir, "", symbol_attr, "h") ||
            !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
                .symbol=symbol_attr,.name=symbol_attr,.length=0,.type=2})) {
            set_error(error, error_capacity, "Could not write background tilemap attributes");
            return 0;
        }
    }

    /* Background resource record */
    if (!build_output_path(path, sizeof(path), source_dir, "", symbol, "c") ||
        !write_atomic_file(path, write_background_struct, &(BackgroundContext){
            .symbol=symbol,.name=name,.tiles=tiles,.is_color=is_color,.type=0}) ||
        !build_output_path(path, sizeof(path), include_dir, "", symbol, "h") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol,.name=name,.length=SIZE_MAX,.type=2})) {
        set_error(error, error_capacity, "Could not write GBVM background resource record");
        return 0;
    }
    set_error(error, error_capacity, "");
    return 1;
}


/*
 * Read a tileset PNG into the raw row-major 2bpp tile stream used by GB Studio.
 * This intentionally does not deduplicate or reorder tiles: scene tilemap
 * references address the source tileset's original row-major indexes.
 */
int gbs_read_png_tile_sheet(const char *png_path, uint16_t *tiles_wide,
                            uint16_t *tiles_high, uint8_t **tile_data,
                            size_t *tile_count,
                            char *error, size_t error_capacity) {
    if (!png_path || !tiles_wide || !tiles_high || !tile_data || !tile_count) {
        set_error(error, error_capacity, "Missing tileset PNG output arguments");
        return 0;
    }
    *tiles_wide = 0;
    *tiles_high = 0;
    *tile_data = NULL;
    *tile_count = 0;

    FILE *file = fopen(png_path, "rb");
    if (!file) {
        set_error(error, error_capacity, "Could not open tileset PNG");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        set_error(error, error_capacity, "Could not seek tileset PNG");
        return 0;
    }
    long file_length = ftell(file);
    if (file_length < 8 || (unsigned long)file_length > GBS_PNG_MAX_FILE_BYTES ||
        file_length > INT_MAX || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        set_error(error, error_capacity, "Tileset PNG is empty or exceeds the 16 MiB import limit");
        return 0;
    }
    stbi_uc *file_data = (stbi_uc *)malloc((size_t)file_length);
    if (!file_data) {
        fclose(file);
        set_error(error, error_capacity, "Not enough memory to read tileset PNG");
        return 0;
    }
    size_t bytes_read = fread(file_data, 1, (size_t)file_length, file);
    int io_ok = bytes_read == (size_t)file_length && !ferror(file);
    fclose(file);
    if (!io_ok) {
        free(file_data);
        set_error(error, error_capacity, "Could not read complete tileset PNG");
        return 0;
    }

    int width = 0, height = 0, channels = 0;
    stbi_uc *rgba = stbi_load_from_memory(file_data, (int)file_length,
                                          &width, &height, &channels, 4);
    free(file_data);
    (void)channels;
    if (!rgba) {
        set_error(error, error_capacity, "PNG decoder rejected the tileset image");
        return 0;
    }
    if (width < 8 || height < 8 || width > 2040 || height > 2040 ||
        (uint64_t)(unsigned)width * (uint64_t)(unsigned)height * 4u >
            8u * 1024u * 1024u) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Tileset image exceeds the 8 MiB decoded image limit or has invalid dimensions");
        return 0;
    }

    unsigned tw = (unsigned)width / 8u;
    unsigned th = (unsigned)height / 8u;
    size_t count = (size_t)tw * th;
    if (!tw || !th || count > GBS_MAX_TILE_COUNT ||
        count > SIZE_MAX / GBS_GB_TILE_BYTES) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Tileset image has too many complete 8x8 tiles");
        return 0;
    }
    uint8_t *data = (uint8_t *)malloc(count * GBS_GB_TILE_BYTES);
    if (!data) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Not enough memory for raw tileset data");
        return 0;
    }

    for (unsigned y = 0; y < th; y++) {
        for (unsigned x = 0; x < tw; x++) {
            size_t index = (size_t)y * tw + x;
            convert_pixels_to_tile(rgba, width, x, y,
                                   data + index * GBS_GB_TILE_BYTES);
        }
    }
    stbi_image_free(rgba);
    *tiles_wide = (uint16_t)tw;
    *tiles_high = (uint16_t)th;
    *tile_data = data;
    *tile_count = count;
    set_error(error, error_capacity, "");
    return 1;
}


/*
 * Emit a project tileset as the exact GBVM tileset_t structure. Tile ordering
 * is kept unchanged because scene tile references address the source image's
 * row-major tile indexes.
 */
int gbs_write_png_tileset_data(const char *build_root, const char *symbol,
                               const char *name, const uint8_t *tile_data,
                               size_t tile_count,
                               char *error, size_t error_capacity) {
    if (!build_root || !valid_symbol(symbol) || !tile_data || !tile_count ||
        tile_count > UINT16_MAX || tile_count > SIZE_MAX / GBS_GB_TILE_BYTES) {
        set_error(error, error_capacity, "Invalid tileset writer arguments");
        return 0;
    }

    char source_dir[GBS_BUILD_PATH_CAP], include_dir[GBS_BUILD_PATH_CAP];
    if (snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root) >=
            (int)sizeof(source_dir) ||
        snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root) >=
            (int)sizeof(include_dir)) {
        set_error(error, error_capacity, "Generated build directory path is too long");
        return 0;
    }
    if (!ensure_directory_tree(source_dir) || !ensure_directory_tree(include_dir)) {
        set_error(error, error_capacity, "Could not create GBVM generated data folders");
        return 0;
    }

    char path[GBS_BUILD_PATH_CAP];
    if (!build_output_path(path, sizeof(path), source_dir, "", symbol, "c") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol,.name=name,.data=tile_data,
            .length=tile_count*GBS_GB_TILE_BYTES,.tile_count=tile_count,.type=0})) {
        set_error(error, error_capacity, "Could not write GBVM tileset C source");
        return 0;
    }
    if (!build_output_path(path, sizeof(path), include_dir, "", symbol, "h") ||
        !write_atomic_file(path, write_generated_data, &(GeneratedDataContext){
            .symbol=symbol,.name=name,.length=SIZE_MAX-1u,.type=2})) {
        set_error(error, error_capacity, "Could not write GBVM tileset header");
        return 0;
    }

    set_error(error, error_capacity, "");
    return 1;
}


/* Emit one GBVM const unsigned char[] C/header pair. */
int gbs_write_png_byte_array_data(const char *build_root, const char *symbol,
                                  const char *name, const uint8_t *data,
                                  size_t length,
                                  char *error, size_t error_capacity) {
    if (!build_root || !valid_symbol(symbol) || !data || !length) {
        set_error(error, error_capacity, "Invalid byte-array writer arguments");
        return 0;
    }
    char source_dir[GBS_BUILD_PATH_CAP], include_dir[GBS_BUILD_PATH_CAP];
    if (snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root) >=
            (int)sizeof(source_dir) ||
        snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root) >=
            (int)sizeof(include_dir) ||
        !ensure_directory_tree(source_dir) || !ensure_directory_tree(include_dir)) {
        set_error(error, error_capacity, "Could not create GBVM generated data folders");
        return 0;
    }
    char source_path[GBS_BUILD_PATH_CAP], header_path[GBS_BUILD_PATH_CAP];
    if (snprintf(source_path, sizeof(source_path), "%s/%s.c", source_dir, symbol) >=
            (int)sizeof(source_path) ||
        snprintf(header_path, sizeof(header_path), "%s/%s.h", include_dir, symbol) >=
            (int)sizeof(header_path)) {
        set_error(error, error_capacity, "Generated byte-array path is too long");
        return 0;
    }
    GeneratedDataContext source_context = {
        .symbol = symbol, .name = name, .data = data,
        .length = length, .type = 1
    };
    GeneratedDataContext header_context = {
        .symbol = symbol, .name = name, .length = 0, .type = 2
    };
    if (!write_atomic_file(source_path, write_generated_data, &source_context) ||
        !write_atomic_file(header_path, write_generated_data, &header_context)) {
        set_error(error, error_capacity, "Could not write GBVM byte-array C/header files");
        return 0;
    }
    set_error(error, error_capacity, "");
    return 1;
}


typedef struct {
    unsigned index;
    const char *name;
    const char (*dmg)[4][24];
    size_t dmg_count;
    const uint16_t (*cgb)[4];
    size_t cgb_count;
} PaletteWriteContext;

static int write_palette_source(FILE *file, void *opaque) {
    const PaletteWriteContext *ctx = (const PaletteWriteContext *)opaque;
    if (ctx->dmg_count == 0 || ctx->dmg_count > 2 || ctx->cgb_count > 8)
        return 0;
    if (fputs("#pragma bank 255\n\n// Palette: ", file) == EOF) return 0;
    write_comment_text(file, ctx->name);
    if (fprintf(file,
        "\n\n#include \"gbs_types.h\"\n\nBANKREF(palette_%u)\n\n"
        "const struct palette_t palette_%u = {\n"
        "    .mask = 0xFF,\n    .palette = {\n",
        ctx->index, ctx->index) < 0) return 0;
    for (size_t i = 0; i < ctx->dmg_count; i++) {
        if (fprintf(file, "        DMG_PALETTE(%s, %s, %s, %s)%s\n",
                    ctx->dmg[i][0], ctx->dmg[i][1],
                    ctx->dmg[i][2], ctx->dmg[i][3],
                    i + 1u == ctx->dmg_count ? "" : ",") < 0) return 0;
    }
    if (ctx->cgb_count) {
        if (fputs("    },\n    .cgb_palette = {\n", file) == EOF) return 0;
        for (size_t i = 0; i < ctx->cgb_count; i++) {
            if (fprintf(file,
                "        CGB_PALETTE(0x%04X, 0x%04X, 0x%04X, 0x%04X)%s\n",
                ctx->cgb[i][0], ctx->cgb[i][1],
                ctx->cgb[i][2], ctx->cgb[i][3],
                i + 1u == ctx->cgb_count ? "" : ",") < 0) return 0;
        }
        return fputs("    }\n};\n", file) != EOF;
    }
    return fputs("    }\n};\n", file) != EOF;
}

static int write_palette_header(FILE *file, void *opaque) {
    const PaletteWriteContext *ctx = (const PaletteWriteContext *)opaque;
    return fprintf(file,
        "#ifndef PALETTE_%u_H\n#define PALETTE_%u_H\n\n"
        "// Palette: %u\n\n#include \"gbs_types.h\"\n\n"
        "BANKREF_EXTERN(palette_%u)\n"
        "extern const struct palette_t palette_%u;\n\n#endif\n",
        ctx->index, ctx->index, ctx->index, ctx->index, ctx->index) >= 0;
}

int gbs_write_gbvm_palette_data(const char *build_root, unsigned palette_index,
                                const char *name,
                                const char dmg[2][4][24], size_t dmg_count,
                                const uint16_t cgb[8][4], size_t cgb_count,
                                char *error, size_t error_capacity) {
    if (!build_root || !dmg || !dmg_count || dmg_count > 2 || cgb_count > 8 ||
        (cgb_count && !cgb)) {
        set_error(error, error_capacity, "Invalid GBVM palette writer arguments");
        return 0;
    }
    char source_dir[GBS_BUILD_PATH_CAP], include_dir[GBS_BUILD_PATH_CAP];
    if (snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root) >=
            (int)sizeof(source_dir) ||
        snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root) >=
            (int)sizeof(include_dir) ||
        !ensure_directory_tree(source_dir) || !ensure_directory_tree(include_dir)) {
        set_error(error, error_capacity, "Could not create GBVM palette output folders");
        return 0;
    }
    char source_path[GBS_BUILD_PATH_CAP], header_path[GBS_BUILD_PATH_CAP];
    if (snprintf(source_path, sizeof(source_path), "%s/palette_%u.c",
                 source_dir, palette_index) >= (int)sizeof(source_path) ||
        snprintf(header_path, sizeof(header_path), "%s/palette_%u.h",
                 include_dir, palette_index) >= (int)sizeof(header_path)) {
        set_error(error, error_capacity, "Generated GBVM palette path is too long");
        return 0;
    }
    PaletteWriteContext context = {
        .index = palette_index, .name = name, .dmg = dmg,
        .dmg_count = dmg_count, .cgb = cgb, .cgb_count = cgb_count
    };
    if (!write_atomic_file(source_path, write_palette_source, &context) ||
        !write_atomic_file(header_path, write_palette_header, &context)) {
        set_error(error, error_capacity, "Could not write GBVM palette C/header files");
        return 0;
    }
    set_error(error, error_capacity, "");
    return 1;
}


/* Decode a GB Studio sprite sheet to transparent/light/mid/dark pixel indexes. */
int gbs_read_png_sprite_pixels(const char *png_path, uint16_t *width_out,
                               uint16_t *height_out, uint8_t **pixels_out,
                               char *error, size_t error_capacity) {
    if (!png_path || !width_out || !height_out || !pixels_out) {
        set_error(error, error_capacity, "Missing sprite PNG output arguments");
        return 0;
    }
    *width_out = 0;
    *height_out = 0;
    *pixels_out = NULL;
    FILE *file = fopen(png_path, "rb");
    if (!file) {
        set_error(error, error_capacity, "Could not open sprite PNG");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        set_error(error, error_capacity, "Could not seek sprite PNG");
        return 0;
    }
    long file_length = ftell(file);
    if (file_length < 8 || (unsigned long)file_length > GBS_PNG_MAX_FILE_BYTES ||
        file_length > INT_MAX || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        set_error(error, error_capacity, "Sprite PNG is empty or exceeds the 16 MiB import limit");
        return 0;
    }
    stbi_uc *file_data = (stbi_uc *)malloc((size_t)file_length);
    if (!file_data) {
        fclose(file);
        set_error(error, error_capacity, "Not enough memory to read sprite PNG");
        return 0;
    }
    size_t bytes_read = fread(file_data, 1, (size_t)file_length, file);
    int io_ok = bytes_read == (size_t)file_length && !ferror(file);
    fclose(file);
    if (!io_ok) {
        free(file_data);
        set_error(error, error_capacity, "Could not read complete sprite PNG");
        return 0;
    }
    int width = 0, height = 0, channels = 0;
    stbi_uc *rgba = stbi_load_from_memory(file_data, (int)file_length,
                                          &width, &height, &channels, 4);
    free(file_data);
    (void)channels;
    if (!rgba) {
        set_error(error, error_capacity, "PNG decoder rejected the sprite image");
        return 0;
    }
    if (width < 8 || height < 8 || width > 2040 || height > 2040 ||
        (uint64_t)(unsigned)width * (uint64_t)(unsigned)height * 4u >
            8u * 1024u * 1024u) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Sprite image exceeds the 8 MiB decoded image limit or has invalid dimensions");
        return 0;
    }
    size_t count = (size_t)width * (size_t)height;
    uint8_t *pixels = (uint8_t *)malloc(count);
    if (!pixels) {
        stbi_image_free(rgba);
        set_error(error, error_capacity, "Not enough memory for indexed sprite pixels");
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        uint8_t r = rgba[i*4u], g = rgba[i*4u+1u];
        uint8_t b = rgba[i*4u+2u], a = rgba[i*4u+3u];
        if ((g > 249u && r < 180u && b < 20u) ||
            (b >= 200u && g < 20u) || a < 200u) pixels[i] = 0;
        else if (g >= 205u) pixels[i] = 1;
        else if (g >= 130u) pixels[i] = 2;
        else pixels[i] = 3;
    }
    stbi_image_free(rgba);
    *width_out = (uint16_t)width;
    *height_out = (uint16_t)height;
    *pixels_out = pixels;
    set_error(error, error_capacity, "");
    return 1;
}

#include "native_compiler.h"

#include "project_model.h"
#include "png_tiles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>
#include <limits.h>

#define SCENE_TILEMAP_MAX_LAYERS 128u
#define SCENE_TILEMAP_MAX_TILESETS 64u
#define SCENE_TILEMAP_MAX_CELLS 65025u
#define SCENE_TILEMAP_SCREEN_WIDTH 20u
#define SCENE_TILEMAP_SCREEN_HEIGHT 18u
#define SCENE_TILEMAP_FIRST_CHUNK 128u
#define SCENE_TILEMAP_BANK_SIZE 192u
#define SCENE_TILEMAP_VRAM_BANK_FLAG 0x08u
#define SCENE_TILEMAP_FLIP_X 0x20u
#define SCENE_TILEMAP_FLIP_Y 0x40u
#define SCENE_TILEMAP_MAX_TILES_DMG 192u
#define SCENE_TILEMAP_MAX_TILES_CGB 384u
#define SCENE_TILEMAP_PATH_CAP 1024u
#define SCENE_TILEMAP_TEXT_CAP 256u

typedef struct {
    char id[GBS_MODEL_TEXT_CAP];
    unsigned width;
    unsigned height;
    size_t offset;
    size_t count;
    uint8_t *data;
} SceneTileSource;

typedef struct {
    uint32_t hash;
    uint32_t index_plus_one;
} SceneTileHashEntry;

typedef struct {
    SceneTileHashEntry *entries;
    size_t capacity;
    const uint8_t *tiles;
} SceneTileHashTable;

static void scene_tilemap_error(char *out, size_t capacity, const char *message) {
    if (!out || !capacity) return;
    snprintf(out, capacity, "%s", message ? message : "Scene tilemap compiler error");
}

static int scene_safe_path_component(const char *value) {
    if (!value || !*value || strcmp(value, ".") == 0 || strcmp(value, "..") == 0)
        return 0;
    for (size_t i = 0; value[i]; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) return 0;
    }
    return 1;
}

static int scene_safe_symbol(const char *value) {
    if (!value || !*value ||
        !(isalpha((unsigned char)value[0]) || value[0] == '_')) return 0;
    for (size_t i = 1; value[i]; i++) {
        if (!(isalnum((unsigned char)value[i]) || value[i] == '_')) return 0;
    }
    return 1;
}

static int scene_pointer(char *out, size_t capacity, const char *base,
                         const char *field) {
    int n = snprintf(out, capacity, "%s/%s", base, field);
    return n >= 0 && (size_t)n < capacity;
}

static int scene_index_pointer(char *out, size_t capacity, const char *base,
                               size_t index) {
    int n = snprintf(out, capacity, "%s/%lu", base, (unsigned long)index);
    return n >= 0 && (size_t)n < capacity;
}

static int scene_read_string_alloc(const GbsJsonDocument *document,
                                   const char *pointer, char **out) {
    if (!document || !pointer || !out) return 0;
    *out = NULL;
    if (document->json_length > 16u * 1024u * 1024u) return 0;
    size_t capacity = document->json_length + 1u;
    char *value = (char *)malloc(capacity);
    if (!value) return 0;
    value[0] = '\0';
    if (!gbs_json_document_read_string(document, pointer, value, capacity)) {
        free(value);
        return 0;
    }
    *out = value;
    return 1;
}

static int digit_base36(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

static int parse_base36(const char *text, size_t length, uint32_t *out) {
    if (!text || !length || !out) return 0;
    uint64_t value = 0;
    for (size_t i = 0; i < length; i++) {
        int digit = digit_base36((unsigned char)text[i]);
        if (digit < 0) return 0;
        value = value * 36u + (unsigned)digit;
        if (value > UINT32_MAX) return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

static int parse_hex_value(const char *text, size_t length, uint32_t *out) {
    if (!text || !length || !out) return 0;
    uint64_t value = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10u;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10u;
        else return 0;
        value = value * 16u + digit;
        if (value > UINT32_MAX) return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

/* GB Studio's decompressNumberString: base-36 value[:repeat];value[:repeat]. */
static int decode_scene_number_rle(const char *encoded, uint32_t *output,
                                   size_t output_capacity) {
    if (!encoded || !output) return 0;
    size_t output_length = 0;
    size_t length = strlen(encoded);
    if (!length) {
        memset(output, 0, output_capacity * sizeof(*output));
        return 1;
    }
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && encoded[end] != ';') end++;
        if (end == start) return 0;

        size_t colon = start;
        while (colon < end && encoded[colon] != ':') colon++;
        uint32_t value = 0, count = 1;
        if (!parse_base36(encoded + start, colon - start, &value)) return 0;
        if (colon < end) {
            if (!parse_base36(encoded + colon + 1, end - colon - 1, &count) ||
                count == 0) return 0;
        }
        if ((size_t)count > output_capacity - output_length) return 0;
        for (uint32_t i = 0; i < count; i++) output[output_length++] = value;
        start = end + 1u;
        if (end == length) break;
    }
    if (start == length + 1u) return 0;
    while (output_length < output_capacity) output[output_length++] = 0;
    return 1;
}

/* GB Studio's decompress8bitNumberString: two hex digits followed by ! or hex+ count. */
static int decode_scene_color_rle(const char *encoded, uint8_t *output,
                                  size_t output_capacity) {
    if (!encoded || !output) return 0;
    size_t length = strlen(encoded);
    size_t input = 0, output_length = 0;
    if (!length) {
        memset(output, 0, output_capacity);
        return 1;
    }
    while (input < length) {
        if (length - input < 3u) return 0;
        uint32_t value = 0;
        if (!parse_hex_value(encoded + input, 2u, &value)) return 0;
        input += 2u;
        uint32_t count = 0;
        if (encoded[input] == '!') {
            count = 1;
            input++;
        } else {
            size_t count_start = input;
            while (input < length && encoded[input] != '+') input++;
            if (input == length ||
                !parse_hex_value(encoded + count_start, input - count_start, &count) ||
                count == 0) return 0;
            input++;
        }
        if ((size_t)count > output_capacity - output_length) return 0;
        memset(output + output_length, (int)value, count);
        output_length += count;
    }
    while (output_length < output_capacity) output[output_length++] = 0;
    return 1;
}

static uint32_t scene_tile_hash(const uint8_t *tile) {
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < GBS_GB_TILE_BYTES; i++) {
        hash ^= tile[i];
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

static int scene_tile_table_init(SceneTileHashTable *table, size_t expected,
                                 const uint8_t *tiles) {
    if (!table || !tiles) return 0;
    size_t capacity = 16u;
    if (expected > SIZE_MAX / 2u) return 0;
    size_t target = expected * 2u + 1u;
    while (capacity < target) {
        if (capacity > SIZE_MAX / 2u) return 0;
        capacity *= 2u;
    }
    table->entries = (SceneTileHashEntry *)calloc(capacity, sizeof(*table->entries));
    if (!table->entries) return 0;
    table->capacity = capacity;
    table->tiles = tiles;
    return 1;
}

static void scene_tile_table_destroy(SceneTileHashTable *table) {
    if (!table) return;
    free(table->entries);
    memset(table, 0, sizeof(*table));
}

static int scene_tile_table_find(const SceneTileHashTable *table,
                                 const uint8_t *tile, size_t *index) {
    if (!table || !table->entries || !tile || !table->capacity) return 0;
    uint32_t hash = scene_tile_hash(tile);
    size_t mask = table->capacity - 1u;
    size_t slot = (size_t)(hash * 2654435761u) & mask;
    for (size_t probes = 0; probes < table->capacity; probes++) {
        const SceneTileHashEntry *entry = &table->entries[slot];
        if (!entry->index_plus_one) return 0;
        size_t found = (size_t)entry->index_plus_one - 1u;
        if (entry->hash == hash &&
            memcmp(table->tiles + found * GBS_GB_TILE_BYTES,
                   tile, GBS_GB_TILE_BYTES) == 0) {
            if (index) *index = found;
            return 1;
        }
        slot = (slot + 1u) & mask;
    }
    return 0;
}

static int scene_tile_table_insert(SceneTileHashTable *table, size_t index) {
    if (!table || !table->entries || !table->capacity || index >= UINT32_MAX)
        return 0;
    const uint8_t *tile = table->tiles + index * GBS_GB_TILE_BYTES;
    uint32_t hash = scene_tile_hash(tile);
    size_t mask = table->capacity - 1u;
    size_t slot = (size_t)(hash * 2654435761u) & mask;
    for (size_t probes = 0; probes < table->capacity; probes++) {
        SceneTileHashEntry *entry = &table->entries[slot];
        if (!entry->index_plus_one) {
            entry->hash = hash;
            entry->index_plus_one = (uint32_t)(index + 1u);
            return 1;
        }
        slot = (slot + 1u) & mask;
    }
    return 0;
}

static int scene_tile_table_add(SceneTileHashTable *table, size_t *count,
                                size_t capacity, const uint8_t *tile,
                                size_t *result_index) {
    size_t found = 0;
    if (scene_tile_table_find(table, tile, &found)) {
        if (result_index) *result_index = found;
        return 1;
    }
    if (*count >= capacity) return 0;
    size_t index = *count;
    memcpy((uint8_t *)table->tiles + index * GBS_GB_TILE_BYTES,
           tile, GBS_GB_TILE_BYTES);
    if (!scene_tile_table_insert(table, index)) return 0;
    (*count)++;
    if (result_index) *result_index = index;
    return 1;
}

static void scene_flip_x(const uint8_t input[16], uint8_t output[16]) {
    for (unsigned i = 0; i < 16; i++) {
        uint8_t value = input[i];
        value = (uint8_t)(((value & 0xf0u) >> 4) | ((value & 0x0fu) << 4));
        value = (uint8_t)(((value & 0xccu) >> 2) | ((value & 0x33u) << 2));
        output[i] = (uint8_t)(((value & 0xaau) >> 1) | ((value & 0x55u) << 1));
    }
}

static void scene_flip_y(const uint8_t input[16], uint8_t output[16]) {
    for (unsigned row = 0; row < 8; row++) {
        output[row * 2u] = input[(7u - row) * 2u];
        output[row * 2u + 1u] = input[(7u - row) * 2u + 1u];
    }
}

static int scene_load_tileset_data(const GbsProject *project, const char *id,
                                   uint8_t **data, size_t *count,
                                   uint16_t *tiles_wide, uint16_t *tiles_high,
                                   char *error, size_t error_capacity) {
    *data = NULL;
    *count = 0;
    *tiles_wide = 0;
    *tiles_high = 0;
    const GbsResource *resource = gbs_project_find_id(project, id);
    if (!resource || strcmp(resource->type, "tileset") != 0) {
        scene_tilemap_error(error, error_capacity,
                            "Scene references a missing tileset resource");
        return 0;
    }

    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        scene_tilemap_error(error, error_capacity,
                            "Could not open referenced tileset metadata");
        return 0;
    }
    char filename[GBS_MODEL_TEXT_CAP] = "";
    char plugin[GBS_MODEL_TEXT_CAP] = "";
    int image_width = 0, image_height = 0;
    int valid =
        gbs_json_document_read_string(&document, "/filename",
                                      filename, sizeof(filename)) &&
        gbs_json_document_read_integer(&document, "/imageWidth", &image_width) &&
        gbs_json_document_read_integer(&document, "/imageHeight", &image_height) &&
        scene_safe_path_component(filename) &&
        image_width >= 8 && image_height >= 8 &&
        image_width <= 2040 && image_height <= 2040;
    if (valid) {
        (void)gbs_json_document_read_string(&document, "/plugin",
                                            plugin, sizeof(plugin));
        if (plugin[0] && !scene_safe_path_component(plugin)) valid = 0;
    }
    gbs_json_document_close(&document);
    if (!valid) {
        scene_tilemap_error(error, error_capacity,
                            "Referenced tileset has invalid image metadata or path");
        return 0;
    }

    char image_path[SCENE_TILEMAP_PATH_CAP];
    int path_length = plugin[0]
        ? snprintf(image_path, sizeof(image_path), "%s/plugins/%s/tilesets/%s",
                   project->root, plugin, filename)
        : snprintf(image_path, sizeof(image_path), "%s/assets/tilesets/%s",
                   project->root, filename);
    if (path_length < 0 || (size_t)path_length >= sizeof(image_path)) {
        scene_tilemap_error(error, error_capacity, "Referenced tileset PNG path is too long");
        return 0;
    }

    char detail[256] = "";
    if (!gbs_read_png_tile_sheet(image_path, tiles_wide, tiles_high,
                                 data, count, detail, sizeof(detail))) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "%s: %s", filename, detail);
        return 0;
    }
    if ((unsigned)*tiles_wide * 8u != (unsigned)image_width ||
        (unsigned)*tiles_high * 8u != (unsigned)image_height) {
        free(*data);
        *data = NULL;
        *count = 0;
        scene_tilemap_error(error, error_capacity,
                            "Referenced tileset PNG dimensions do not match its resource metadata");
        return 0;
    }
    return 1;
}

static int scene_load_tile_sources(const GbsProject *project,
                                   const GbsJsonDocument *document,
                                   SceneTileSource **sources_out,
                                   size_t *source_count_out,
                                   char *error, size_t error_capacity) {
    *sources_out = NULL;
    *source_count_out = 0;
    size_t count = 0;
    if (!gbs_json_document_array_length(document, "/tilemap/tilesets", &count)) {
        scene_tilemap_error(error, error_capacity,
                            "Scene tilemap has an invalid tilesets array");
        return 0;
    }
    if (count > SCENE_TILEMAP_MAX_TILESETS) {
        scene_tilemap_error(error, error_capacity,
                            "Scene uses more tilesets than the native compiler supports");
        return 0;
    }
    SceneTileSource *sources = count
        ? (SceneTileSource *)calloc(count, sizeof(*sources)) : NULL;
    if (count && !sources) {
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for scene tileset references");
        return 0;
    }

    size_t offset = 0;
    for (size_t i = 0; i < count; i++) {
        char item_pointer[128], id_pointer[160], width_pointer[160], height_pointer[160];
        if (!scene_index_pointer(item_pointer, sizeof(item_pointer),
                                 "/tilemap/tilesets", i) ||
            !scene_pointer(id_pointer, sizeof(id_pointer), item_pointer, "id") ||
            !scene_pointer(width_pointer, sizeof(width_pointer), item_pointer, "width") ||
            !scene_pointer(height_pointer, sizeof(height_pointer), item_pointer, "height")) {
            scene_tilemap_error(error, error_capacity,
                                "Scene tileset JSON pointer is too long");
            goto fail;
        }
        int width = 0, height = 0;
        if (!gbs_json_document_read_string(document, id_pointer,
                                           sources[i].id, sizeof(sources[i].id)) ||
            !gbs_json_document_read_integer(document, width_pointer, &width) ||
            !gbs_json_document_read_integer(document, height_pointer, &height) ||
            width <= 0 || height <= 0 ||
            (size_t)width > SIZE_MAX / (size_t)height) {
            scene_tilemap_error(error, error_capacity,
                                "Scene has an invalid tileset snapshot");
            goto fail;
        }
        sources[i].width = (unsigned)width;
        sources[i].height = (unsigned)height;
        sources[i].count = (size_t)width * (size_t)height;
        sources[i].offset = offset;
        if (sources[i].count > SIZE_MAX - offset) {
            scene_tilemap_error(error, error_capacity,
                                "Scene tileset reference index overflows");
            goto fail;
        }
        offset += sources[i].count;

        uint16_t actual_width = 0, actual_height = 0;
        if (!scene_load_tileset_data(project, sources[i].id,
                                     &sources[i].data, &sources[i].count,
                                     &actual_width, &actual_height,
                                     error, error_capacity)) goto fail;
        if (actual_width != width || actual_height != height) {
            scene_tilemap_error(error, error_capacity,
                                "Scene tileset snapshot dimensions no longer match its PNG");
            goto fail;
        }
        sources[i].count = (size_t)width * (size_t)height;
    }
    *sources_out = sources;
    *source_count_out = count;
    return 1;

fail:
    for (size_t i = 0; i < count; i++) free(sources[i].data);
    free(sources);
    return 0;
}

static void scene_free_tile_sources(SceneTileSource *sources, size_t count) {
    if (!sources) return;
    for (size_t i = 0; i < count; i++) free(sources[i].data);
    free(sources);
}

static const uint8_t *scene_resolve_tile(uint32_t reference,
                                         const SceneTileSource *sources,
                                         size_t source_count) {
    if (!reference) return NULL;
    size_t absolute = (size_t)reference - 1u;
    for (size_t i = 0; i < source_count; i++) {
        if (absolute >= sources[i].offset &&
            absolute - sources[i].offset < sources[i].count) {
            size_t tile_index = absolute - sources[i].offset;
            return sources[i].data + tile_index * GBS_GB_TILE_BYTES;
        }
    }
    return NULL;
}

static int scene_load_common_tiles(const GbsProject *project, const char *common_id,
                                  uint8_t **data, size_t *count,
                                  char *error, size_t error_capacity) {
    *data = NULL;
    *count = 0;
    if (!common_id || !*common_id) return 1;
    uint16_t width = 0, height = 0;
    return scene_load_tileset_data(project, common_id, data, count,
                                   &width, &height, error, error_capacity);
}

static int scene_build_blank_background(GbsCompiledPngTiles *compiled) {
    memset(compiled, 0, sizeof(*compiled));
    compiled->tiles_wide = SCENE_TILEMAP_SCREEN_WIDTH;
    compiled->tiles_high = SCENE_TILEMAP_SCREEN_HEIGHT;
    compiled->image_width = SCENE_TILEMAP_SCREEN_WIDTH * 8u;
    compiled->image_height = SCENE_TILEMAP_SCREEN_HEIGHT * 8u;
    compiled->source_tile_count =
        SCENE_TILEMAP_SCREEN_WIDTH * SCENE_TILEMAP_SCREEN_HEIGHT;
    compiled->unique_tile_count = 1;
    compiled->vram_bank_tiles[0] = 1;
    compiled->vram_bank_data[0] = (uint8_t *)calloc(1, GBS_GB_TILE_BYTES);
    compiled->tilemap = (uint8_t *)calloc(compiled->source_tile_count, 1u);
    compiled->attributes = (uint8_t *)calloc(compiled->source_tile_count, 1u);
    if (!compiled->vram_bank_data[0] || !compiled->tilemap || !compiled->attributes) {
        gbs_compiled_png_tiles_destroy(compiled);
        return 0;
    }
    return 1;
}

static int scene_compile_tilemap_resource(const GbsProject *project,
                                          const GbsResource *resource,
                                          const char *build_root,
                                          const char *project_color_mode,
                                          int auto_tile_flip_enabled,
                                          char *error, size_t error_capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        scene_tilemap_error(error, error_capacity,
                            "Could not open scene tilemap resource");
        return 0;
    }

    char scene_name[GBS_MODEL_TEXT_CAP] = "";
    char scene_symbol[SCENE_TILEMAP_TEXT_CAP] = "";
    char scene_type[48] = "";
    char common_tileset_id[GBS_MODEL_TEXT_CAP] = "";
    char color_override[32] = "none";
    int width = 0, height = 0;
    int valid =
        gbs_json_document_read_string(&document, "/name",
                                      scene_name, sizeof(scene_name)) &&
        gbs_json_document_read_string(&document, "/symbol",
                                      scene_symbol, sizeof(scene_symbol)) &&
        gbs_json_document_read_string(&document, "/type",
                                      scene_type, sizeof(scene_type)) &&
        gbs_json_document_read_integer(&document, "/width", &width) &&
        gbs_json_document_read_integer(&document, "/height", &height) &&
        scene_safe_symbol(scene_symbol);
    (void)gbs_json_document_read_string(&document, "/tilesetId",
                                        common_tileset_id, sizeof(common_tileset_id));
    (void)gbs_json_document_read_string(&document, "/colorModeOverride",
                                        color_override, sizeof(color_override));
    if (!valid) {
        gbs_json_document_close(&document);
        scene_tilemap_error(error, error_capacity,
                            "Scene has an invalid name, symbol, type, or dimensions");
        return 0;
    }

    if (gbs_json_document_value_type(&document, "/tilemap") != GBS_JSON_OBJECT) {
        gbs_json_document_close(&document);
        scene_tilemap_error(error, error_capacity,
                            "Scene tilemap metadata is missing or invalid");
        return 0;
    }

    if (strcmp(scene_type, "LOGO") == 0) {
        gbs_json_document_close(&document);
        scene_tilemap_error(error, error_capacity,
                            "LOGO scenes use GB Studio's separate 360-tile layout and are not included in this tilemap pass");
        return 0;
    }

    int is_invalid_size = width < (int)SCENE_TILEMAP_SCREEN_WIDTH ||
                          height < (int)SCENE_TILEMAP_SCREEN_HEIGHT ||
                          width > 255 || height > 255;
    GbsCompiledPngTiles compiled;
    memset(&compiled, 0, sizeof(compiled));
    int is_color = strcmp(project_color_mode, "mono") != 0;
    int cgb_only = is_color && strcmp(project_color_mode, "color") == 0;
    if (is_color && strcmp(project_color_mode, "mixed") == 0 &&
        strcmp(color_override, "none") != 0) {
        cgb_only = strcmp(color_override, "color") == 0;
        is_color = 1;
    }
    if (!is_color) cgb_only = 0;

    char output_symbol[SCENE_TILEMAP_TEXT_CAP + 8];
    if (snprintf(output_symbol, sizeof(output_symbol), "%s_bg", scene_symbol) >=
        (int)sizeof(output_symbol)) {
        gbs_json_document_close(&document);
        scene_tilemap_error(error, error_capacity, "Scene background symbol is too long");
        return 0;
    }

    if (is_invalid_size) {
        gbs_json_document_close(&document);
        if (!scene_build_blank_background(&compiled)) {
            scene_tilemap_error(error, error_capacity,
                                "Not enough memory for a fallback blank scene");
            return 0;
        }
        char detail[256] = "";
        int ok = gbs_write_png_background_data(build_root, output_symbol,
                                                scene_name, &compiled, is_color,
                                                detail, sizeof(detail));
        gbs_compiled_png_tiles_destroy(&compiled);
        if (!ok) {
            if (error && error_capacity)
                snprintf(error, error_capacity, "%s: %s", output_symbol, detail);
            return 0;
        }
        return 1;
    }

    size_t cell_count = (size_t)width * (size_t)height;
    if (cell_count > SCENE_TILEMAP_MAX_CELLS ||
        cell_count > UINT16_MAX ||
        cell_count > SIZE_MAX / GBS_GB_TILE_BYTES) {
        gbs_json_document_close(&document);
        scene_tilemap_error(error, error_capacity,
                            "Scene tilemap exceeds the native 255x255 cell limit");
        return 0;
    }

    SceneTileSource *sources = NULL;
    size_t source_count = 0;
    uint8_t *common_data = NULL;
    size_t common_count = 0;
    uint32_t *references = NULL;
    uint8_t *cell_tiles = NULL;
    uint8_t *attributes = NULL;
    uint8_t *output_tiles = NULL;
    SceneTileHashTable common_table = {0}, output_table = {0};
    int success = 0;

    if (!scene_load_tile_sources(project, &document, &sources, &source_count,
                                 error, error_capacity)) goto cleanup;
    if (!scene_load_common_tiles(project, common_tileset_id,
                                 &common_data, &common_count,
                                 error, error_capacity)) goto cleanup;

    references = (uint32_t *)calloc(cell_count, sizeof(*references));
    cell_tiles = (uint8_t *)calloc(cell_count, GBS_GB_TILE_BYTES);
    attributes = (uint8_t *)calloc(cell_count, 1u);
    if (!references || !cell_tiles || !attributes) {
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for flattened scene tilemap");
        goto cleanup;
    }

    size_t layers = 0;
    if (!gbs_json_document_array_length(&document, "/tilemap/layers", &layers) ||
        layers > SCENE_TILEMAP_MAX_LAYERS) {
        scene_tilemap_error(error, error_capacity,
                            "Scene tilemap has an invalid or oversized layer list");
        goto cleanup;
    }

    char *encoded = NULL;
    for (size_t layer = 0; layer < layers; layer++) {
        char layer_pointer[160], visible_pointer[192], tiles_pointer[192];
        if (!scene_index_pointer(layer_pointer, sizeof(layer_pointer),
                                 "/tilemap/layers", layer) ||
            !scene_pointer(visible_pointer, sizeof(visible_pointer),
                           layer_pointer, "visible") ||
            !scene_pointer(tiles_pointer, sizeof(tiles_pointer),
                           layer_pointer, "tiles")) {
            scene_tilemap_error(error, error_capacity,
                                "Scene layer JSON pointer is too long");
            free(encoded);
            goto cleanup;
        }
        int visible = 0;
        if (!gbs_json_document_read_boolean(&document, visible_pointer, &visible)) {
            scene_tilemap_error(error, error_capacity,
                                "Scene tilemap layer has an invalid visibility flag");
            free(encoded);
            goto cleanup;
        }
        if (!visible) continue;

        free(encoded);
        encoded = NULL;
        if (!scene_read_string_alloc(&document, tiles_pointer, &encoded)) {
            scene_tilemap_error(error, error_capacity,
                                "Could not read a compressed scene tile layer");
            goto cleanup;
        }
        uint32_t *layer_values = (uint32_t *)calloc(cell_count, sizeof(*layer_values));
        if (!layer_values) {
            free(encoded);
            scene_tilemap_error(error, error_capacity,
                                "Not enough memory to decode scene tile layer");
            goto cleanup;
        }
        int decoded = decode_scene_number_rle(encoded, layer_values, cell_count);
        free(encoded);
        encoded = NULL;
        if (!decoded) {
            free(layer_values);
            scene_tilemap_error(error, error_capacity,
                                "Scene tile layer contains invalid base-36 run-length data");
            goto cleanup;
        }
        for (size_t i = 0; i < cell_count; i++) {
            if (layer_values[i]) references[i] = layer_values[i];
        }
        free(layer_values);
    }
    free(encoded);
    encoded = NULL;

    char colors_pointer[128];
    if (!scene_pointer(colors_pointer, sizeof(colors_pointer),
                       "/tilemap", "tileColors")) {
        scene_tilemap_error(error, error_capacity, "Scene color pointer is too long");
        goto cleanup;
    }
    GbsJsonValueType color_type =
        gbs_json_document_value_type(&document, colors_pointer);
    if (color_type == GBS_JSON_STRING) {
        if (!scene_read_string_alloc(&document, colors_pointer, &encoded)) {
            scene_tilemap_error(error, error_capacity,
                                "Could not read compressed scene tile colors");
            goto cleanup;
        }
        int decoded = decode_scene_color_rle(encoded, attributes, cell_count);
        free(encoded);
        encoded = NULL;
        if (!decoded) {
            scene_tilemap_error(error, error_capacity,
                                "Scene tile colors contain invalid hexadecimal run-length data");
            goto cleanup;
        }
    } else if (color_type != GBS_JSON_INVALID && color_type != GBS_JSON_NULL) {
        scene_tilemap_error(error, error_capacity,
                            "Scene tile colors have an unsupported value type");
        goto cleanup;
    }

    for (size_t i = 0; i < cell_count; i++) {
        const uint8_t *tile = scene_resolve_tile(references[i], sources, source_count);
        if (tile) memcpy(cell_tiles + i * GBS_GB_TILE_BYTES, tile, GBS_GB_TILE_BYTES);
    }

    if (cgb_only && auto_tile_flip_enabled && common_count) {
        if (!scene_tile_table_init(&common_table, common_count, common_data)) {
            scene_tilemap_error(error, error_capacity,
                                "Not enough memory for common tileset lookup");
            goto cleanup;
        }
        for (size_t i = 0; i < common_count; i++) {
            size_t ignored = 0;
            if (!scene_tile_table_find(&common_table,
                    common_data + i * GBS_GB_TILE_BYTES, &ignored)) {
                if (!scene_tile_table_insert(&common_table, i)) {
                    scene_tilemap_error(error, error_capacity,
                                        "Common tileset lookup table is full");
                    goto cleanup;
                }
            }
        }
        for (size_t i = 0; i < cell_count; i++) {
            uint8_t *tile = cell_tiles + i * GBS_GB_TILE_BYTES;
            uint8_t variants[4][GBS_GB_TILE_BYTES];
            uint8_t masks[4] = {0, SCENE_TILEMAP_FLIP_X,
                                SCENE_TILEMAP_FLIP_Y,
                                SCENE_TILEMAP_FLIP_X | SCENE_TILEMAP_FLIP_Y};
            memcpy(variants[0], tile, GBS_GB_TILE_BYTES);
            scene_flip_x(tile, variants[1]);
            scene_flip_y(tile, variants[2]);
            scene_flip_x(variants[2], variants[3]);
            uint8_t cleared = (uint8_t)(attributes[i] &
                ~(SCENE_TILEMAP_FLIP_X | SCENE_TILEMAP_FLIP_Y));
            int matched = 0;
            for (unsigned variant = 0; variant < 4; variant++) {
                size_t common_index = 0;
                if (scene_tile_table_find(&common_table, variants[variant],
                                          &common_index)) {
                    memcpy(tile, variants[variant], GBS_GB_TILE_BYTES);
                    attributes[i] = (uint8_t)(cleared | masks[variant]);
                    matched = 1;
                    break;
                }
            }
            if (!matched) attributes[i] = cleared;
        }
    }

    size_t maximum_tiles = common_count + cell_count;
    if (maximum_tiles > SIZE_MAX / GBS_GB_TILE_BYTES) {
        scene_tilemap_error(error, error_capacity,
                            "Scene tile data size overflows address space");
        goto cleanup;
    }
    output_tiles = (uint8_t *)malloc(maximum_tiles * GBS_GB_TILE_BYTES);
    if (!output_tiles) {
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for deduplicated scene tiles");
        goto cleanup;
    }
    if (!scene_tile_table_init(&output_table, maximum_tiles, output_tiles)) {
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for scene tile index");
        goto cleanup;
    }

    size_t output_tile_count = 0;
    for (size_t i = 0; i < common_count; i++) {
        size_t ignored = 0;
        if (!scene_tile_table_add(&output_table, &output_tile_count,
                                  maximum_tiles,
                                  common_data + i * GBS_GB_TILE_BYTES, &ignored)) {
            scene_tilemap_error(error, error_capacity,
                                "Could not index the common tileset");
            goto cleanup;
        }
    }
    for (size_t i = 0; i < cell_count; i++) {
        size_t ignored = 0;
        if (!scene_tile_table_add(&output_table, &output_tile_count,
                                  maximum_tiles,
                                  cell_tiles + i * GBS_GB_TILE_BYTES, &ignored)) {
            scene_tilemap_error(error, error_capacity,
                                "Could not index scene tile data");
            goto cleanup;
        }
    }

    size_t max_tiles = cgb_only
        ? SCENE_TILEMAP_MAX_TILES_CGB
        : SCENE_TILEMAP_MAX_TILES_DMG;
    if (!output_tile_count || output_tile_count > max_tiles) {
        if (error && error_capacity)
            snprintf(error, error_capacity,
                     "Scene '%s' needs %lu background tiles; GB Studio permits %lu in this color mode",
                     scene_name, (unsigned long)output_tile_count,
                     (unsigned long)max_tiles);
        goto cleanup;
    }

    size_t bank_counts[2] = {0, 0};
    uint8_t *tile_banks = (uint8_t *)malloc(output_tile_count);
    uint16_t *tile_indices = (uint16_t *)malloc(output_tile_count * sizeof(*tile_indices));
    if (!tile_banks || !tile_indices) {
        free(tile_banks);
        free(tile_indices);
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for VRAM tile allocation");
        goto cleanup;
    }

    for (size_t i = 0; i < output_tile_count; i++) {
        size_t bank = 0;
        size_t tile_index = i;
        if (cgb_only) {
            if (i < 128u) {
                bank = 0;
                tile_index = i;
            } else if (i < 256u) {
                bank = 1;
                tile_index = i - 128u;
            } else {
                bank = (i & 1u) ? 1u : 0u;
                tile_index = 128u + (i - 256u) / 2u;
            }
        }
        tile_banks[i] = (uint8_t)bank;
        tile_indices[i] = (uint16_t)tile_index;
        bank_counts[bank]++;
    }

    compiled.tiles_wide = (uint16_t)width;
    compiled.tiles_high = (uint16_t)height;
    compiled.image_width = (uint16_t)(width * 8);
    compiled.image_height = (uint16_t)(height * 8);
    compiled.source_tile_count = (uint16_t)cell_count;
    compiled.unique_tile_count = (uint16_t)output_tile_count;
    compiled.vram_bank_tiles[0] = (uint16_t)bank_counts[0];
    compiled.vram_bank_tiles[1] = (uint16_t)bank_counts[1];
    compiled.vram_bank_data[0] =
        (uint8_t *)malloc(bank_counts[0] * GBS_GB_TILE_BYTES);
    if (bank_counts[1]) {
        compiled.vram_bank_data[1] =
            (uint8_t *)malloc(bank_counts[1] * GBS_GB_TILE_BYTES);
    }
    compiled.tilemap = (uint8_t *)malloc(cell_count);
    compiled.attributes = (uint8_t *)malloc(cell_count);
    if (!compiled.vram_bank_data[0] ||
        (bank_counts[1] && !compiled.vram_bank_data[1]) ||
        !compiled.tilemap || !compiled.attributes) {
        free(tile_banks);
        free(tile_indices);
        gbs_compiled_png_tiles_destroy(&compiled);
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for final scene background data");
        goto cleanup;
    }

    size_t bank_offsets[2] = {0, 0};
    for (size_t i = 0; i < output_tile_count; i++) {
        size_t bank = tile_banks[i];
        size_t offset = bank_offsets[bank]++;
        memcpy(compiled.vram_bank_data[bank] + offset * GBS_GB_TILE_BYTES,
               output_tiles + i * GBS_GB_TILE_BYTES,
               GBS_GB_TILE_BYTES);
    }

    for (size_t i = 0; i < cell_count; i++) {
        size_t tile_index = 0;
        if (!scene_tile_table_find(&output_table,
                                  cell_tiles + i * GBS_GB_TILE_BYTES,
                                  &tile_index) || tile_index >= output_tile_count) {
            free(tile_banks);
            free(tile_indices);
            gbs_compiled_png_tiles_destroy(&compiled);
            scene_tilemap_error(error, error_capacity,
                                "Scene tilemap references a tile missing from its generated tileset");
            goto cleanup;
        }
        size_t bank = tile_banks[tile_index];
        size_t physical = tile_indices[tile_index];
        size_t mapped = physical < SCENE_TILEMAP_FIRST_CHUNK
            ? physical
            : physical + (bank_counts[bank] < SCENE_TILEMAP_BANK_SIZE
                ? SCENE_TILEMAP_BANK_SIZE - bank_counts[bank] : 0u);
        if (mapped > UINT8_MAX) {
            free(tile_banks);
            free(tile_indices);
            gbs_compiled_png_tiles_destroy(&compiled);
            scene_tilemap_error(error, error_capacity,
                                "Scene tile allocation produced an invalid tilemap index");
            goto cleanup;
        }
        compiled.tilemap[i] = (uint8_t)mapped;
        compiled.attributes[i] = (uint8_t)(attributes[i] |
            (bank ? SCENE_TILEMAP_VRAM_BANK_FLAG : 0u));
    }
    free(tile_banks);
    free(tile_indices);

    {
        char detail[256] = "";
        int ok = gbs_write_png_background_data(build_root, output_symbol,
                                                scene_name, &compiled, is_color,
                                                detail, sizeof(detail));
        gbs_compiled_png_tiles_destroy(&compiled);
        if (!ok) {
            if (error && error_capacity)
                snprintf(error, error_capacity, "%s: %s", output_symbol, detail);
            goto cleanup;
        }
    }
    success = 1;

cleanup:
    free(references);
    free(cell_tiles);
    free(attributes);
    free(common_data);
    free(output_tiles);
    scene_tile_table_destroy(&common_table);
    scene_tile_table_destroy(&output_table);
    scene_free_tile_sources(sources, source_count);
    gbs_json_document_close(&document);
    return success;
}

int gbs_compile_project_scene_tilemaps(const char *project_root,
                                       const char *build_root,
                                       GbsNativeCompileReport *report,
                                       char *error, size_t error_capacity) {
    if (!project_root || !build_root || !report) {
        scene_tilemap_error(error, error_capacity,
                            "Missing project or generated build path");
        return 0;
    }
    report->scene_tilemaps_total = 0;
    report->scene_tilemaps_compiled = 0;
    report->scene_tilemaps_failed = 0;

    char settings_path[SCENE_TILEMAP_PATH_CAP];
    int settings_len = snprintf(settings_path, sizeof(settings_path),
                                "%s/project/settings.gbsres", project_root);
    if (settings_len < 0 || (size_t)settings_len >= sizeof(settings_path)) {
        scene_tilemap_error(error, error_capacity, "Project settings path is too long");
        return 0;
    }
    char project_color_mode[32] = "";
    if (!gbs_json_read_string(settings_path, "colorMode",
                              project_color_mode, sizeof(project_color_mode)) ||
        (strcmp(project_color_mode, "mono") != 0 &&
         strcmp(project_color_mode, "mixed") != 0 &&
         strcmp(project_color_mode, "color") != 0)) {
        scene_tilemap_error(error, error_capacity,
                            "Project settings has an unsupported colorMode");
        return 0;
    }
    int auto_tile_flip_enabled = 0;
    (void)gbs_json_read_integer(settings_path, "autoTileFlipEnabled",
                                &auto_tile_flip_enabled);
    /* JSON booleans are read with the nested document API below. */
    GbsJsonDocument settings_document;
    if (gbs_json_document_open(&settings_document, settings_path)) {
        (void)gbs_json_document_read_boolean(&settings_document,
                "/autoTileFlipEnabled", &auto_tile_flip_enabled);
        gbs_json_document_close(&settings_document);
    }

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        scene_tilemap_error(error, error_capacity,
                            "Not enough memory for the project resource index");
        return 0;
    }
    if (!gbs_project_open(project_root, project)) {
        free(project);
        scene_tilemap_error(error, error_capacity,
                            "Could not open GB Studio project metadata");
        return 0;
    }
    if (project->truncated) {
        free(project);
        scene_tilemap_error(error, error_capacity,
                            "Project resource index is truncated; refusing an incomplete scene pass");
        return 0;
    }

    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0) continue;

        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            report->scene_tilemaps_failed++;
            free(project);
            scene_tilemap_error(error, error_capacity,
                                "Could not inspect scene resource");
            return 0;
        }
        GbsJsonValueType tilemap_type =
            gbs_json_document_value_type(&document, "/tilemap");
        gbs_json_document_close(&document);
        if (tilemap_type == GBS_JSON_INVALID || tilemap_type == GBS_JSON_NULL)
            continue;
        if (tilemap_type != GBS_JSON_OBJECT) {
            report->scene_tilemaps_failed++;
            free(project);
            scene_tilemap_error(error, error_capacity,
                                "Scene tilemap must be a JSON object");
            return 0;
        }

        report->scene_tilemaps_total++;
        if (!scene_compile_tilemap_resource(project, resource, build_root,
                                            project_color_mode,
                                            auto_tile_flip_enabled,
                                            error, error_capacity)) {
            report->scene_tilemaps_failed++;
            free(project);
            return 0;
        }
        report->scene_tilemaps_compiled++;
    }

    free(project);
    scene_tilemap_error(error, error_capacity, "");
    return 1;
}

#include "native_compiler.h"

#include "project_model.h"
#include "png_tiles.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCENE_TILESET_LIMIT 128u
#define SCENE_TILE_COUNT_LIMIT 16380u
#define SCENE_DMG_TILE_LIMIT 192u
#define SCENE_TILE_HASH_CAPACITY 512u
#define SCENE_PATH_CAP 1024u
#define SCENE_TEXT_CAP 256u
#define SCENE_JSON_PATH_CAP 512u

typedef struct {
    char id[GBS_MODEL_TEXT_CAP];
    int width;
    int height;
    size_t offset;
    size_t count;
    uint8_t *data;
    size_t data_count;
    int owns_data;
} SceneTileSource;

typedef struct {
    uint32_t hash;
    uint16_t index_plus_one;
} SceneTileHashEntry;

static void scene_error(char *out, size_t capacity, const char *message) {
    if (out && capacity) snprintf(out, capacity, "%s", message ? message : "Scene tilemap compiler error");
}

static int scene_safe_component(const char *value) {
    if (!value || !*value || strcmp(value, ".") == 0 || strcmp(value, "..") == 0)
        return 0;
    for (size_t i = 0; value[i]; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) return 0;
    }
    return 1;
}

static int scene_safe_symbol(const char *value) {
    if (!value || !*value) return 0;
    if (!(isalpha((unsigned char)value[0]) || value[0] == '_')) return 0;
    for (size_t i = 1; value[i]; i++) {
        if (!(isalnum((unsigned char)value[i]) || value[i] == '_')) return 0;
    }
    return 1;
}

static int make_json_index_path(char *out, size_t capacity,
                                const char *base, size_t index,
                                const char *field) {
    int n = snprintf(out, capacity, "%s/%lu/%s", base,
                     (unsigned long)index, field);
    return n >= 0 && (size_t)n < capacity;
}

static const GbsResource *find_tileset_resource(const GbsProject *project,
                                                const char *id,
                                                int *duplicate) {
    const GbsResource *found = NULL;
    *duplicate = 0;
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "tileset") == 0 &&
            strcmp(resource->id, id) == 0) {
            if (found) {
                *duplicate = 1;
                return NULL;
            }
            found = resource;
        }
    }
    return found;
}

static int load_scene_tileset_asset(const GbsProject *project,
                                    const char *id,
                                    uint8_t **tile_data,
                                    size_t *tile_count,
                                    char *error, size_t error_capacity) {
    *tile_data = NULL;
    *tile_count = 0;
    int duplicate = 0;
    const GbsResource *resource = find_tileset_resource(project, id, &duplicate);
    if (duplicate || !resource || !resource->valid_json) {
        scene_error(error, error_capacity,
                    duplicate ? "Duplicate tileset resource ID in project" :
                                "Scene references a missing tileset resource");
        return 0;
    }

    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        scene_error(error, error_capacity, "Could not open referenced tileset resource");
        return 0;
    }

    char filename[SCENE_TEXT_CAP] = "";
    char plugin[SCENE_TEXT_CAP] = "";
    int expected_width = 0, expected_height = 0;
    int valid =
        gbs_json_document_read_string(&document, "/filename", filename, sizeof(filename)) &&
        scene_safe_component(filename) &&
        gbs_json_document_read_integer(&document, "/imageWidth", &expected_width) &&
        gbs_json_document_read_integer(&document, "/imageHeight", &expected_height) &&
        expected_width >= 8 && expected_height >= 8 &&
        expected_width <= 2040 && expected_height <= 2040;
    (void)gbs_json_document_read_string(&document, "/plugin", plugin, sizeof(plugin));
    if (plugin[0] && !scene_safe_component(plugin)) valid = 0;
    gbs_json_document_close(&document);

    if (!valid) {
        scene_error(error, error_capacity,
                    "Referenced tileset has invalid filename, plugin, or image dimensions");
        return 0;
    }

    char image_path[SCENE_PATH_CAP];
    int n = plugin[0]
        ? snprintf(image_path, sizeof(image_path), "%s/plugins/%s/tilesets/%s",
                   project->root, plugin, filename)
        : snprintf(image_path, sizeof(image_path), "%s/assets/tilesets/%s",
                   project->root, filename);
    if (n < 0 || (size_t)n >= sizeof(image_path)) {
        scene_error(error, error_capacity, "Referenced tileset image path is too long");
        return 0;
    }

    uint16_t tiles_wide = 0, tiles_high = 0;
    char detail[256] = "";
    if (!gbs_read_png_tile_sheet(image_path, &tiles_wide, &tiles_high,
                                 tile_data, tile_count,
                                 detail, sizeof(detail))) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "Tileset %s: %s", filename, detail);
        return 0;
    }

    if ((unsigned)tiles_wide * 8u != (unsigned)expected_width ||
        (unsigned)tiles_high * 8u != (unsigned)expected_height) {
        free(*tile_data);
        *tile_data = NULL;
        *tile_count = 0;
        scene_error(error, error_capacity,
                    "Referenced tileset PNG dimensions do not match its resource metadata");
        return 0;
    }
    return 1;
}

static int parse_base36_value(const char *text, size_t length, uint32_t *out) {
    if (!text || !length || !out) return 0;
    uint64_t value = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'z') digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'Z') digit = (unsigned)(c - 'A' + 10);
        else return 0;
        value = value * 36u + digit;
        if (value > UINT32_MAX) return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

/* Decode the upstream compressNumberArray format into at most scene_cells entries. */
static int decode_scene_tile_refs(const char *encoded, uint32_t *output,
                                  size_t scene_cells) {
    if (!encoded || !output) return 0;
    memset(output, 0, scene_cells * sizeof(uint32_t));
    if (!encoded[0]) return 1;

    size_t length = strlen(encoded);
    size_t at = 0, expanded = 0;
    while (at < length) {
        size_t part_end = at;
        while (part_end < length && encoded[part_end] != ';') part_end++;
        if (part_end == at) return 0;

        size_t colon = at;
        while (colon < part_end && encoded[colon] != ':') colon++;
        if (colon < part_end) {
            for (size_t i = colon + 1; i < part_end; i++)
                if (encoded[i] == ':') return 0;
        }

        uint32_t value = 0, count = 1;
        if (!parse_base36_value(encoded + at, colon - at, &value)) return 0;
        if (colon < part_end &&
            !parse_base36_value(encoded + colon + 1, part_end - colon - 1, &count))
            return 0;
        if (!count || count > SCENE_TILE_COUNT_LIMIT ||
            expanded > SCENE_TILE_COUNT_LIMIT - count) return 0;

        size_t writable = 0;
        if (expanded < scene_cells) {
            writable = scene_cells - expanded;
            if (writable > count) writable = count;
        }
        for (size_t i = 0; i < writable; i++)
            output[expanded + i] = value;
        expanded += count;
        at = part_end + (part_end < length ? 1u : 0u);
    }
    return 1;
}

static uint32_t scene_tile_hash(const uint8_t *tile) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < GBS_GB_TILE_BYTES; i++) {
        hash ^= tile[i];
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

static int scene_tile_lookup(const SceneTileHashEntry *table,
                             const uint8_t *pool, const uint8_t *tile,
                             uint16_t *index) {
    uint32_t hash = scene_tile_hash(tile);
    size_t mask = SCENE_TILE_HASH_CAPACITY - 1u;
    size_t slot = (size_t)hash & mask;
    for (size_t probes = 0; probes < SCENE_TILE_HASH_CAPACITY; probes++) {
        const SceneTileHashEntry *entry = &table[slot];
        if (!entry->index_plus_one) return 0;
        if (entry->hash == hash) {
            uint16_t found = (uint16_t)(entry->index_plus_one - 1u);
            if (memcmp(pool + (size_t)found * GBS_GB_TILE_BYTES,
                       tile, GBS_GB_TILE_BYTES) == 0) {
                *index = found;
                return 1;
            }
        }
        slot = (slot + 1u) & mask;
    }
    return 0;
}

static int scene_tile_insert(SceneTileHashEntry *table, uint8_t *pool,
                             size_t *count, const uint8_t *tile,
                             uint16_t *index) {
    uint32_t hash = scene_tile_hash(tile);
    size_t mask = SCENE_TILE_HASH_CAPACITY - 1u;
    size_t slot = (size_t)hash & mask;
    for (size_t probes = 0; probes < SCENE_TILE_HASH_CAPACITY; probes++) {
        SceneTileHashEntry *entry = &table[slot];
        if (!entry->index_plus_one) {
            if (*count >= SCENE_DMG_TILE_LIMIT) return 0;
            size_t next = *count;
            memcpy(pool + next * GBS_GB_TILE_BYTES, tile, GBS_GB_TILE_BYTES);
            *count = next + 1u;
            entry->hash = hash;
            entry->index_plus_one = (uint16_t)(next + 1u);
            *index = (uint16_t)next;
            return 1;
        }
        if (entry->hash == hash) {
            uint16_t found = (uint16_t)(entry->index_plus_one - 1u);
            if (memcmp(pool + (size_t)found * GBS_GB_TILE_BYTES,
                       tile, GBS_GB_TILE_BYTES) == 0) {
                *index = found;
                return 1;
            }
        }
        slot = (slot + 1u) & mask;
    }
    return 0;
}

/* GB Studio sorts its unique tile keys as JSON-stringified Uint8Arrays. */
static int compare_scene_tile_keys(const uint8_t *a, const uint8_t *b) {
    char key_a[192], key_b[192];
    size_t wa = 0, wb = 0;
    key_a[wa++] = '{'; key_b[wb++] = '{';
    for (unsigned i = 0; i < GBS_GB_TILE_BYTES; i++) {
        int na = snprintf(key_a + wa, sizeof(key_a) - wa, "%s\"%u\":%u",
                          i ? "," : "", i, (unsigned)a[i]);
        int nb = snprintf(key_b + wb, sizeof(key_b) - wb, "%s\"%u\":%u",
                          i ? "," : "", i, (unsigned)b[i]);
        if (na < 0 || nb < 0 || (size_t)na >= sizeof(key_a) - wa ||
            (size_t)nb >= sizeof(key_b) - wb) return 0;
        wa += (size_t)na; wb += (size_t)nb;
    }
    key_a[wa++] = '}'; key_a[wa] = '\0';
    key_b[wb++] = '}'; key_b[wb] = '\0';
    return strcmp(key_a, key_b);
}

static int load_scene_tile_sources(const GbsProject *project,
                                   const GbsJsonDocument *document,
                                   size_t scene_tileset_count,
                                   SceneTileSource *sources,
                                   size_t *source_total,
                                   char *error, size_t error_capacity) {
    *source_total = 0;
    for (size_t i = 0; i < scene_tileset_count; i++) {
        char path[SCENE_JSON_PATH_CAP];
        char id[GBS_MODEL_TEXT_CAP] = "";
        int width = 0, height = 0;
        if (!make_json_index_path(path, sizeof(path), "/tilemap/tilesets", i, "id") ||
            !gbs_json_document_read_string(document, path, id, sizeof(id)) ||
            !id[0] ||
            !make_json_index_path(path, sizeof(path), "/tilemap/tilesets", i, "width") ||
            !gbs_json_document_read_integer(document, path, &width) ||
            !make_json_index_path(path, sizeof(path), "/tilemap/tilesets", i, "height") ||
            !gbs_json_document_read_integer(document, path, &height) ||
            width < 0 || height < 0) {
            scene_error(error, error_capacity, "Scene tilemap has an invalid tileset snapshot");
            return 0;
        }
        size_t count = (size_t)width * (size_t)height;
        if (count > SCENE_TILE_COUNT_LIMIT ||
            *source_total > SCENE_TILE_COUNT_LIMIT - count) {
            scene_error(error, error_capacity, "Scene tilemap references more than 16,380 source tiles");
            return 0;
        }

        SceneTileSource *source = &sources[i];
        memset(source, 0, sizeof(*source));
        snprintf(source->id, sizeof(source->id), "%s", id);
        source->width = width;
        source->height = height;
        source->offset = *source_total;
        source->count = count;
        *source_total += count;

        /* GB Studio caches image bytes by ID, including repeated snapshot entries. */
        int reused = 0;
        for (size_t prior = 0; prior < i; prior++) {
            if (strcmp(sources[prior].id, id) == 0) {
                source->data = sources[prior].data;
                source->data_count = sources[prior].data_count;
                reused = 1;
                break;
            }
        }
        if (!reused) {
            if (!load_scene_tileset_asset(project, id, &source->data,
                                          &source->data_count, error, error_capacity))
                return 0;
            source->owns_data = 1;
        }
    }
    return 1;
}

static void free_scene_tile_sources(SceneTileSource *sources, size_t count) {
    if (!sources) return;
    for (size_t i = 0; i < count; i++)
        if (sources[i].owns_data) free(sources[i].data);
    free(sources);
}

static const uint8_t *resolve_scene_tile_ref(uint32_t ref,
                                             const SceneTileSource *sources,
                                             size_t source_count,
                                             const uint8_t blank[GBS_GB_TILE_BYTES]) {
    if (!ref) return blank;
    size_t absolute = (size_t)(ref - 1u);
    for (size_t i = 0; i < source_count; i++) {
        const SceneTileSource *source = &sources[i];
        if (absolute >= source->offset && absolute - source->offset < source->count) {
            size_t tile_index = absolute - source->offset;
            if (tile_index < source->data_count)
                return source->data + tile_index * GBS_GB_TILE_BYTES;
            return blank;
        }
    }
    return blank;
}

static int compile_scene_tilemap(const GbsProject *project,
                                 const GbsResource *resource,
                                 const char *build_root,
                                 const char *project_color_mode,
                                 char *error, size_t error_capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        scene_error(error, error_capacity, "Could not read scene resource JSON");
        return 0;
    }

    char symbol[SCENE_TEXT_CAP] = "";
    char name[SCENE_TEXT_CAP] = "";
    char scene_type[32] = "";
    char scene_override[32] = "none";
    char common_tileset_id[GBS_MODEL_TEXT_CAP] = "";
    int width = 0, height = 0;
    int valid =
        gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) &&
        scene_safe_symbol(symbol) &&
        gbs_json_document_read_integer(&document, "/width", &width) &&
        gbs_json_document_read_integer(&document, "/height", &height);
    if (!gbs_json_document_read_string(&document, "/name", name, sizeof(name)))
        snprintf(name, sizeof(name), "%s", resource->name);
    if (!gbs_json_document_read_string(&document, "/type", scene_type, sizeof(scene_type)))
        scene_type[0] = '\0';
    (void)gbs_json_document_read_string(&document, "/colorModeOverride",
                                        scene_override, sizeof(scene_override));
    (void)gbs_json_document_read_string(&document, "/tilesetId",
                                        common_tileset_id, sizeof(common_tileset_id));

    size_t cells = (width > 0 && height > 0) ? (size_t)width * (size_t)height : 0;
    int invalid_size = width < 20 || height < 18 || width > 255 || height > 255 ||
                       cells > SCENE_TILE_COUNT_LIMIT;
    if (!valid) {
        gbs_json_document_close(&document);
        scene_error(error, error_capacity, "Scene resource is missing a valid symbol or dimensions");
        return 0;
    }

    char effective_color_mode[32] = "mono";
    if (strcmp(project_color_mode, "mono") == 0) {
        strcpy(effective_color_mode, "mono");
    } else if (strcmp(scene_override, "none") == 0) {
        strcpy(effective_color_mode, project_color_mode);
    } else if (strcmp(scene_override, "mono") == 0 || strcmp(scene_override, "color") == 0) {
        strcpy(effective_color_mode, scene_override);
    } else {
        gbs_json_document_close(&document);
        scene_error(error, error_capacity, "Scene uses an unknown color-mode override");
        return 0;
    }
    if (strcmp(effective_color_mode, "mono") != 0) {
        gbs_json_document_close(&document);
        scene_error(error, error_capacity,
                    "This scene tilemap pass currently requires effective color mode 'mono'");
        return 0;
    }

    if (invalid_size) {
        /* Match GB Studio's invalid-size fallback: a blank 20x18 background. */
        GbsCompiledPngTiles blank;
        memset(&blank, 0, sizeof(blank));
        blank.image_width = 160;
        blank.image_height = 144;
        blank.tiles_wide = 20;
        blank.tiles_high = 18;
        blank.source_tile_count = 20u * 18u;
        blank.unique_tile_count = 1;
        blank.vram_bank_tiles[0] = 1;
        blank.vram_bank_data[0] = (uint8_t *)calloc(1, GBS_GB_TILE_BYTES);
        blank.tilemap = (uint8_t *)calloc(blank.source_tile_count, 1);
        blank.attributes = (uint8_t *)calloc(blank.source_tile_count, 1);
        gbs_json_document_close(&document);
        int ok = blank.vram_bank_data[0] && blank.tilemap && blank.attributes &&
            gbs_write_png_background_data(build_root,
                symbol, name, &blank, 0, error, error_capacity);
        /* The symbol is filled separately to keep the compound-literal buffer bounded. */
        gbs_compiled_png_tiles_destroy(&blank);
        return ok;
    }

    size_t scene_tileset_count = 0;
    size_t layer_count = 0;
    if (gbs_json_document_value_type(&document, "/tilemap") != GBS_JSON_OBJECT ||
        !gbs_json_document_array_length(&document, "/tilemap/tilesets",
                                        &scene_tileset_count) ||
        !gbs_json_document_array_length(&document, "/tilemap/layers", &layer_count) ||
        scene_tileset_count > SCENE_TILESET_LIMIT) {
        gbs_json_document_close(&document);
        scene_error(error, error_capacity, "Scene has malformed or oversized tilemap data");
        return 0;
    }

    SceneTileSource *sources = scene_tileset_count
        ? (SceneTileSource *)calloc(scene_tileset_count, sizeof(SceneTileSource)) : NULL;
    uint32_t *references = (uint32_t *)calloc(cells, sizeof(uint32_t));
    uint32_t *layer_values = (uint32_t *)calloc(cells, sizeof(uint32_t));
    const uint8_t **cell_tiles = (const uint8_t **)calloc(cells, sizeof(uint8_t *));
    if ((scene_tileset_count && !sources) || !references || !layer_values || !cell_tiles) {
        free(sources); free(references); free(layer_values); free(cell_tiles);
        gbs_json_document_close(&document);
        scene_error(error, error_capacity, "Not enough memory for scene tilemap compilation");
        return 0;
    }

    size_t source_total = 0;
    if (!load_scene_tile_sources(project, &document, scene_tileset_count,
                                 sources, &source_total, error, error_capacity)) {
        free_scene_tile_sources(sources, scene_tileset_count);
        free(references); free(layer_values); free(cell_tiles);
        gbs_json_document_close(&document);
        return 0;
    }

    char layer_path[SCENE_JSON_PATH_CAP];
    char encoded[2u * 1024u * 1024u + 1u];
    for (size_t layer = 0; layer < layer_count; layer++) {
        int visible = 0;
        if (!make_json_index_path(layer_path, sizeof(layer_path),
                                  "/tilemap/layers", layer, "visible") ||
            !gbs_json_document_read_boolean(&document, layer_path, &visible)) {
            scene_error(error, error_capacity, "Scene tilemap layer is missing its visibility flag");
            goto fail;
        }
        if (!visible) continue;

        if (!make_json_index_path(layer_path, sizeof(layer_path),
                                  "/tilemap/layers", layer, "tiles") ||
            !gbs_json_document_read_string(&document, layer_path, encoded, sizeof(encoded)) ||
            !decode_scene_tile_refs(encoded, layer_values, cells)) {
            scene_error(error, error_capacity, "Scene tilemap layer has malformed compressed tile references");
            goto fail;
        }
        for (size_t cell = 0; cell < cells; cell++)
            if (layer_values[cell]) references[cell] = layer_values[cell];
    }

    static const uint8_t blank_tile[GBS_GB_TILE_BYTES] = {0};
    for (size_t cell = 0; cell < cells; cell++)
        cell_tiles[cell] = resolve_scene_tile_ref(references[cell], sources,
                                                   scene_tileset_count, blank_tile);

    /* LOGO scenes reserve one physical tile per screen cell in original order. */
    if (strcmp(scene_type, "LOGO") == 0) {
        const size_t logo_cells = 20u * 18u;
        GbsCompiledPngTiles compiled;
        memset(&compiled, 0, sizeof(compiled));
        compiled.image_width = 160;
        compiled.image_height = 144;
        compiled.tiles_wide = 20;
        compiled.tiles_high = 18;
        compiled.source_tile_count = (uint16_t)logo_cells;
        compiled.unique_tile_count = (uint16_t)logo_cells;
        compiled.vram_bank_tiles[0] = (uint16_t)logo_cells;
        compiled.vram_bank_data[0] = (uint8_t *)malloc(logo_cells * GBS_GB_TILE_BYTES);
        compiled.tilemap = (uint8_t *)malloc(logo_cells);
        compiled.attributes = (uint8_t *)calloc(logo_cells, 1);
        if (!compiled.vram_bank_data[0] || !compiled.tilemap || !compiled.attributes) {
            gbs_compiled_png_tiles_destroy(&compiled);
            scene_error(error, error_capacity, "Not enough memory for LOGO scene tile data");
            goto fail;
        }
        for (size_t i = 0; i < logo_cells; i++) {
            size_t x = i % 20u, y = i / 20u;
            const uint8_t *tile = cell_tiles[y * (size_t)width + x];
            memcpy(compiled.vram_bank_data[0] + i * GBS_GB_TILE_BYTES,
                   tile, GBS_GB_TILE_BYTES);
            compiled.tilemap[i] = (uint8_t)i;
        }
        gbs_json_document_close(&document);
        free_scene_tile_sources(sources, scene_tileset_count);
        free(references); free(layer_values); free(cell_tiles);
        char background_symbol[SCENE_TEXT_CAP];
        if (snprintf(background_symbol, sizeof(background_symbol), "%s_bg", symbol) >=
            (int)sizeof(background_symbol)) {
            gbs_compiled_png_tiles_destroy(&compiled);
            scene_error(error, error_capacity, "Scene background symbol is too long");
            return 0;
        }
        int ok = gbs_write_png_background_data(build_root,
                    background_symbol, name, &compiled, 0,
                    error, error_capacity);
        gbs_compiled_png_tiles_destroy(&compiled);
        return ok;
    }

    /* Load and deduplicate the common tileset first, preserving its tile order. */
    uint8_t *common_raw = NULL;
    size_t common_raw_count = 0;
    if (common_tileset_id[0] &&
        !load_scene_tileset_asset(project, common_tileset_id, &common_raw,
                                  &common_raw_count, error, error_capacity))
        goto fail;

    uint8_t common_pool[SCENE_DMG_TILE_LIMIT * GBS_GB_TILE_BYTES];
    uint8_t other_pool[SCENE_DMG_TILE_LIMIT * GBS_GB_TILE_BYTES];
    uint8_t combined_pool[SCENE_DMG_TILE_LIMIT * GBS_GB_TILE_BYTES];
    SceneTileHashEntry common_table[SCENE_TILE_HASH_CAPACITY] = {{0}};
    SceneTileHashEntry other_table[SCENE_TILE_HASH_CAPACITY] = {{0}};
    SceneTileHashEntry final_table[SCENE_TILE_HASH_CAPACITY] = {{0}};
    size_t common_count = 0, other_count = 0, combined_count = 0;
    uint16_t tile_index = 0;

    for (size_t i = 0; i < common_raw_count; i++) {
        const uint8_t *tile = common_raw + i * GBS_GB_TILE_BYTES;
        if (!scene_tile_lookup(common_table, common_pool, tile, &tile_index)) {
            if (!scene_tile_insert(common_table, common_pool, &common_count,
                                   tile, &tile_index)) {
                free(common_raw);
                scene_error(error, error_capacity,
                            "Common tileset exceeds the 192 unique DMG background-tile limit");
                goto fail;
            }
        }
    }

    for (size_t cell = 0; cell < cells; cell++) {
        const uint8_t *tile = cell_tiles[cell];
        if (scene_tile_lookup(common_table, common_pool, tile, &tile_index) ||
            scene_tile_lookup(other_table, other_pool, tile, &tile_index))
            continue;
        if (!scene_tile_insert(other_table, other_pool, &other_count,
                               tile, &tile_index)) {
            free(common_raw);
            scene_error(error, error_capacity,
                        "Scene tilemap exceeds the 192 unique DMG background-tile limit");
            goto fail;
        }
    }
    free(common_raw);

    uint16_t order[SCENE_DMG_TILE_LIMIT];
    for (size_t i = 0; i < other_count; i++) order[i] = (uint16_t)i;
    for (size_t i = 1; i < other_count; i++) {
        uint16_t selected = order[i];
        size_t j = i;
        while (j > 0 &&
               compare_scene_tile_keys(other_pool + (size_t)selected * GBS_GB_TILE_BYTES,
                                       other_pool + (size_t)order[j - 1u] * GBS_GB_TILE_BYTES) < 0) {
            order[j] = order[j - 1u];
            j--;
        }
        order[j] = selected;
    }

    for (size_t i = 0; i < common_count; i++) {
        memcpy(combined_pool + combined_count * GBS_GB_TILE_BYTES,
               common_pool + i * GBS_GB_TILE_BYTES, GBS_GB_TILE_BYTES);
        combined_count++;
    }
    for (size_t i = 0; i < other_count; i++) {
        memcpy(combined_pool + combined_count * GBS_GB_TILE_BYTES,
               other_pool + (size_t)order[i] * GBS_GB_TILE_BYTES,
               GBS_GB_TILE_BYTES);
        combined_count++;
    }
    memset(final_table, 0, sizeof(final_table));
    size_t final_count = 0;
    for (size_t i = 0; i < combined_count; i++) {
        if (!scene_tile_insert(final_table, combined_pool, &final_count,
                               combined_pool + i * GBS_GB_TILE_BYTES, &tile_index)) {
            scene_error(error, error_capacity, "Could not build the final scene tile lookup");
            goto fail;
        }
    }

    GbsCompiledPngTiles compiled;
    memset(&compiled, 0, sizeof(compiled));
    compiled.image_width = (uint16_t)(width * 8);
    compiled.image_height = (uint16_t)(height * 8);
    compiled.tiles_wide = (uint16_t)width;
    compiled.tiles_high = (uint16_t)height;
    compiled.source_tile_count = (uint16_t)cells;
    compiled.unique_tile_count = (uint16_t)combined_count;
    compiled.vram_bank_tiles[0] = (uint16_t)combined_count;
    compiled.vram_bank_data[0] = (uint8_t *)malloc(combined_count * GBS_GB_TILE_BYTES);
    compiled.tilemap = (uint8_t *)malloc(cells);
    compiled.attributes = (uint8_t *)calloc(cells, 1);
    if (!compiled.vram_bank_data[0] || !compiled.tilemap || !compiled.attributes) {
        gbs_compiled_png_tiles_destroy(&compiled);
        scene_error(error, error_capacity, "Not enough memory for final scene background data");
        goto fail;
    }
    memcpy(compiled.vram_bank_data[0], combined_pool,
           combined_count * GBS_GB_TILE_BYTES);
    for (size_t cell = 0; cell < cells; cell++) {
        if (!scene_tile_lookup(final_table, combined_pool,
                               cell_tiles[cell], &tile_index)) {
            gbs_compiled_png_tiles_destroy(&compiled);
            scene_error(error, error_capacity, "Could not resolve a flattened scene tile reference");
            goto fail;
        }
        compiled.tilemap[cell] = (uint8_t)tile_index;
    }

    gbs_json_document_close(&document);
    free_scene_tile_sources(sources, scene_tileset_count);
    free(references); free(layer_values); free(cell_tiles);
    char background_symbol[SCENE_TEXT_CAP];
    if (snprintf(background_symbol, sizeof(background_symbol), "%s_bg", symbol) >=
        (int)sizeof(background_symbol)) {
        gbs_compiled_png_tiles_destroy(&compiled);
        scene_error(error, error_capacity, "Scene background symbol is too long");
        return 0;
    }
    int ok = gbs_write_png_background_data(build_root, background_symbol, name,
                                            &compiled, 0, error, error_capacity);
    gbs_compiled_png_tiles_destroy(&compiled);
    return ok;

fail:
    if (common_tileset_id[0]) {
        /* common_raw is freed at each exit after successful loading. */
    }
    free_scene_tile_sources(sources, scene_tileset_count);
    free(references); free(layer_values); free(cell_tiles);
    gbs_json_document_close(&document);
    return 0;
}

int gbs_compile_project_scene_tilemaps(const char *project_root,
                                       const char *build_root,
                                       GbsNativeCompileReport *report,
                                       char *error, size_t error_capacity) {
    if (!project_root || !build_root || !report) {
        scene_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->scene_tilemaps_total = 0;
    report->scene_tilemaps_compiled = 0;
    report->scene_tilemaps_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        scene_error(error, error_capacity, "Not enough memory for the project resource index");
        return 0;
    }
    if (!gbs_project_open(project_root, project)) {
        free(project);
        scene_error(error, error_capacity, "Could not open GB Studio project metadata");
        return 0;
    }
    if (project->truncated) {
        free(project);
        scene_error(error, error_capacity,
                    "Project resource index is truncated; refusing an incomplete scene tilemap pass");
        return 0;
    }

    char settings_path[SCENE_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) >= (int)sizeof(settings_path)) {
        free(project);
        scene_error(error, error_capacity, "Project settings path is too long");
        return 0;
    }
    char color_mode[32] = "";
    if (!gbs_json_read_string(settings_path, "colorMode", color_mode, sizeof(color_mode)) ||
        (strcmp(color_mode, "mono") != 0 && strcmp(color_mode, "color") != 0)) {
        free(project);
        scene_error(error, error_capacity, "Project settings have an unsupported colorMode");
        return 0;
    }

    report->scene_tilemaps_total = gbs_project_count_type(project, "scene");
    /* Only scenes which actually contain the layered tilemap resource are compiled. */
    size_t tilemap_scenes = 0;
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0 || !resource->valid_json) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) continue;
        if (gbs_json_document_value_type(&document, "/tilemap") == GBS_JSON_OBJECT)
            tilemap_scenes++;
        gbs_json_document_close(&document);
    }
    report->scene_tilemaps_total = tilemap_scenes;

    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0 || !resource->valid_json) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            report->scene_tilemaps_failed++;
            free(project);
            scene_error(error, error_capacity, "Could not inspect scene resource");
            return 0;
        }
        int has_tilemap =
            gbs_json_document_value_type(&document, "/tilemap") == GBS_JSON_OBJECT;
        gbs_json_document_close(&document);
        if (!has_tilemap) continue;

        if (!compile_scene_tilemap(project, resource, build_root, color_mode,
                                   error, error_capacity)) {
            report->scene_tilemaps_failed++;
            free(project);
            return 0;
        }
        report->scene_tilemaps_compiled++;
    }
    free(project);
    scene_error(error, error_capacity, "");
    return 1;
}

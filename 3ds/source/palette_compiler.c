#include "native_compiler.h"

#include "project_model.h"
#include "png_tiles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>

#define PALETTE_PATH_CAP 1024u
#define PALETTE_INDEX_LIMIT 255u

typedef struct {
    char dmg[2][4][24];
    size_t dmg_count;
    uint16_t cgb[8][4];
    size_t cgb_count;
} NativePalette;

static const char *const dmg_color_names[4] = {
    "DMG_WHITE", "DMG_LITE_GRAY", "DMG_DARK_GRAY", "DMG_BLACK"
};

static void palette_error(char *out, size_t capacity, const char *message) {
    if (!out || !capacity) return;
    snprintf(out, capacity, "%s", message ? message : "Palette compiler error");
}

static int read_string_array(const GbsJsonDocument *document,
                             const char *pointer,
                             char values[8][GBS_MODEL_TEXT_CAP],
                             size_t expected) {
    size_t count = 0;
    if (!gbs_json_document_array_length(document, pointer, &count) ||
        count > 8) return 0;
    for (size_t i = 0; i < count && i < expected; i++) {
        char item_pointer[128];
        if (snprintf(item_pointer, sizeof(item_pointer), "%s/%lu",
                     pointer, (unsigned long)i) >= (int)sizeof(item_pointer) ||
            !gbs_json_document_read_string(document, item_pointer,
                                            values[i], GBS_MODEL_TEXT_CAP))
            return 0;
    }
    return 1;
}

static int read_integer_array(const GbsJsonDocument *document,
                              const char *pointer, int *values,
                              size_t expected) {
    size_t count = 0;
    if (!gbs_json_document_array_length(document, pointer, &count) ||
        count < expected || count > 4) return 0;
    for (size_t i = 0; i < expected; i++)
        if (!gbs_json_document_array_read_integer(document, pointer, i, &values[i]))
            return 0;
    return 1;
}

static void get_dmg_palette(const GbsJsonDocument *scene,
                            const char *pointer,
                            const int *default_palette, size_t default_count,
                            char output[4][24]) {
    int values[4] = {0, 1, 2, 3};
    if (!read_integer_array(scene, pointer, values, default_count))
        for (size_t i = 0; i < default_count; i++) values[i] = default_palette[i];
    if (default_count == 3) {
        int a = values[0], b = values[1], c = values[2];
        if (a < 0 || a > 3) a = 0;
        if (b < 0 || b > 3) b = 2;
        if (c < 0 || c > 3) c = 3;
        snprintf(output[0], 24, "%s", dmg_color_names[a]);
        snprintf(output[1], 24, "%s", dmg_color_names[a]);
        snprintf(output[2], 24, "%s", dmg_color_names[b]);
        snprintf(output[3], 24, "%s", dmg_color_names[c]);
    } else {
        for (size_t i = 0; i < 4; i++) {
            int index = values[i];
            if (index < 0 || index > 3) index = (int)i;
            snprintf(output[i], 24, "%s", dmg_color_names[index]);
        }
    }
}

static int read_palette_colors(const GbsProject *project,
                               const char *id, const char *fallback_id,
                               char output[4][GBS_MODEL_TEXT_CAP]) {
    static const char *const dmg[4] = {
        "E8F8E0", "B0F088", "509878", "202850"
    };
    if (id && strcmp(id, "dmg") == 0) {
        for (size_t i = 0; i < 4; i++)
            snprintf(output[i], GBS_MODEL_TEXT_CAP, "%s", dmg[i]);
        return 1;
    }
    const GbsResource *resource =
        id && *id ? gbs_project_find_id(project, id) : NULL;
    if (!resource && fallback_id && strcmp(fallback_id, "dmg") != 0)
        resource = gbs_project_find_id(project, fallback_id);
    if (!resource || strcmp(resource->type, "palette") != 0) {
        for (size_t i = 0; i < 4; i++)
            snprintf(output[i], GBS_MODEL_TEXT_CAP, "%s", dmg[i]);
        return 1;
    }
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) return 0;
    char ptr[32];
    int ok = 1;
    for (size_t i = 0; i < 4; i++) {
        snprintf(ptr, sizeof(ptr), "/colors/%lu", (unsigned long)i);
        if (!gbs_json_document_read_string(&document, ptr,
                                           output[i], GBS_MODEL_TEXT_CAP)) {
            ok = 0;
            break;
        }
    }
    gbs_json_document_close(&document);
    return ok;
}

static int hex_to_cgb(const char *hex, uint16_t *out) {
    if (!hex || !out || strlen(hex) != 6) return 0;
    unsigned value = 0;
    for (size_t i = 0; i < 6; i++) {
        unsigned char c = (unsigned char)hex[i];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10u;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10u;
        else return 0;
        value = (value << 4) | digit;
    }
    unsigned red = ((value >> 16) & 0xffu) >> 3;
    unsigned green = ((value >> 8) & 0xffu) >> 3;
    unsigned blue = (value & 0xffu) >> 3;
    *out = (uint16_t)(red | (green << 5) | (blue << 10));
    return 1;
}

static int build_palette(const GbsProject *project,
                         const GbsJsonDocument *scene,
                         const GbsJsonDocument *settings,
                         int actor_palette, int is_color,
                         NativePalette *out) {
    memset(out, 0, sizeof(*out));
    int default_bgp[4] = {0, 1, 2, 3};
    int default_obp0[3] = {0, 1, 3};
    int default_obp1[3] = {0, 2, 3};
    (void)read_integer_array(settings, "/defaultMonoBGP", default_bgp, 4);
    (void)read_integer_array(settings, "/defaultMonoOBP0", default_obp0, 3);
    (void)read_integer_array(settings, "/defaultMonoOBP1", default_obp1, 3);
    if (actor_palette) {
        get_dmg_palette(scene, "/monoOBP0", default_obp0, 3, out->dmg[0]);
        get_dmg_palette(scene, "/monoOBP1", default_obp1, 3, out->dmg[1]);
        out->dmg_count = 2;
    } else {
        get_dmg_palette(scene, "/monoBGP", default_bgp, 4, out->dmg[0]);
        out->dmg_count = 1;
    }
    if (!is_color) return 1;

    char ids[8][GBS_MODEL_TEXT_CAP] = {{0}};
    char defaults[8][GBS_MODEL_TEXT_CAP] = {{0}};
    const char *id_pointer = actor_palette ? "/spritePaletteIds" : "/paletteIds";
    const char *default_pointer = actor_palette
        ? "/defaultSpritePaletteIds" : "/defaultBackgroundPaletteIds";
    (void)read_string_array(scene, id_pointer, ids, 8);
    if (!read_string_array(settings, default_pointer, defaults, 8))
        for (size_t i = 0; i < 8; i++)
            snprintf(defaults[i], GBS_MODEL_TEXT_CAP, "dmg");

    for (size_t slot = 0; slot < 8; slot++) {
        char colors[4][GBS_MODEL_TEXT_CAP] = {{0}};
        const char *id = ids[slot][0] ? ids[slot] : defaults[slot];
        if (!read_palette_colors(project, id, defaults[slot], colors)) return 0;
        if (actor_palette) {
            if (!hex_to_cgb(colors[0], &out->cgb[slot][0]) ||
                !hex_to_cgb(colors[0], &out->cgb[slot][1]) ||
                !hex_to_cgb(colors[1], &out->cgb[slot][2]) ||
                !hex_to_cgb(colors[3], &out->cgb[slot][3])) return 0;
        } else {
            for (size_t c = 0; c < 4; c++)
                if (!hex_to_cgb(colors[c], &out->cgb[slot][c])) return 0;
        }
    }
    out->cgb_count = 8;
    return 1;
}

static int palette_equal(const NativePalette *a, const NativePalette *b) {
    return a->dmg_count == b->dmg_count &&
           a->cgb_count == b->cgb_count &&
           memcmp(a->dmg, b->dmg, sizeof(a->dmg)) == 0 &&
           memcmp(a->cgb, b->cgb, sizeof(a->cgb)) == 0;
}

static int get_or_add_palette(NativePalette *palettes, size_t *count,
                              const NativePalette *candidate,
                              unsigned *index) {
    for (size_t i = 0; i < *count; i++) {
        if (palette_equal(&palettes[i], candidate)) {
            *index = (unsigned)i;
            return 1;
        }
    }
    if (*count >= PALETTE_INDEX_LIMIT) return 0;
    palettes[*count] = *candidate;
    *index = (unsigned)*count;
    (*count)++;
    return 1;
}

int gbs_compile_project_palettes(const char *project_root,
                                 const char *build_root,
                                 GbsNativeCompileReport *report,
                                 char *error, size_t error_capacity) {
    if (!project_root || !build_root || !report) {
        palette_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->palettes_total = 0;
    report->palettes_compiled = 0;
    report->palettes_failed = 0;
    report->palette_scene_mappings = 0;
    if (error && error_capacity) error[0] = '\0';

    char settings_path[PALETTE_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) >= (int)sizeof(settings_path)) {
        palette_error(error, error_capacity, "Project settings path is too long");
        return 0;
    }
    GbsJsonDocument settings;
    if (!gbs_json_document_open(&settings, settings_path)) {
        palette_error(error, error_capacity, "Could not open project settings");
        return 0;
    }
    char color_mode[24] = "mono";
    int sgb_enabled = 0;
    (void)gbs_json_document_read_string(&settings, "/colorMode",
                                        color_mode, sizeof(color_mode));
    (void)gbs_json_document_read_boolean(&settings, "/sgbEnabled", &sgb_enabled);
    if (strcmp(color_mode, "mono") != 0 && strcmp(color_mode, "mixed") != 0 &&
        strcmp(color_mode, "color") != 0) {
        gbs_json_document_close(&settings);
        palette_error(error, error_capacity, "Unsupported project color mode");
        return 0;
    }
    int is_color = strcmp(color_mode, "mono") != 0 || sgb_enabled;

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        gbs_json_document_close(&settings);
        palette_error(error, error_capacity, "Not enough memory for project resource index");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        gbs_json_document_close(&settings);
        palette_error(error, error_capacity, "Could not open a complete project resource index");
        return 0;
    }

    size_t scene_count = gbs_project_count_type(project, "scene");
    NativePalette *palettes = scene_count
        ? (NativePalette *)calloc(scene_count * 2u, sizeof(*palettes)) : NULL;
    uint8_t *bg_indexes = scene_count ? (uint8_t *)calloc(scene_count, 1u) : NULL;
    uint8_t *actor_indexes = scene_count ? (uint8_t *)calloc(scene_count, 1u) : NULL;
    if (scene_count && (!palettes || !bg_indexes || !actor_indexes)) {
        free(palettes); free(bg_indexes); free(actor_indexes);
        free(project); gbs_json_document_close(&settings);
        palette_error(error, error_capacity, "Not enough memory for scene palette tables");
        return 0;
    }

    size_t palette_count = 0, scene_index = 0;
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0) continue;
        GbsJsonDocument scene;
        if (!gbs_json_document_open(&scene, resource->path)) {
            report->palettes_failed++;
            goto fail;
        }
        /*
         * Auto-color image backgrounds derive palette colors from image pixels
         * in GB Studio. Do not silently replace them with the manual palette.
         */
        if (is_color &&
            gbs_json_document_value_type(&scene, "/tilemap") != GBS_JSON_OBJECT) {
            char background_id[GBS_MODEL_TEXT_CAP] = "";
            (void)gbs_json_document_read_string(&scene, "/backgroundId",
                                                background_id, sizeof(background_id));
            const GbsResource *background =
                gbs_project_find_id(project, background_id);
            if (background && strcmp(background->type, "background") == 0) {
                GbsJsonDocument background_doc;
                if (gbs_json_document_open(&background_doc, background->path)) {
                    int auto_color = 0;
                    (void)gbs_json_document_read_boolean(&background_doc,
                                                         "/autoColor", &auto_color);
                    gbs_json_document_close(&background_doc);
                    if (auto_color) {
                        gbs_json_document_close(&scene);
                        report->palettes_failed++;
                        palette_error(error, error_capacity,
                            "Auto-color background palettes require the unported pixel palette extractor");
                        goto fail;
                    }
                }
            }
        }
        NativePalette candidate;
        unsigned bg_index = 0, actor_index = 0;
        if (!build_palette(project, &scene, &settings, 0, is_color, &candidate) ||
            !get_or_add_palette(palettes, &palette_count, &candidate, &bg_index) ||
            !build_palette(project, &scene, &settings, 1, is_color, &candidate) ||
            !get_or_add_palette(palettes, &palette_count, &candidate, &actor_index)) {
            gbs_json_document_close(&scene);
            report->palettes_failed++;
            palette_error(error, error_capacity, "Could not resolve or deduplicate a scene palette");
            goto fail;
        }
        bg_indexes[scene_index] = (uint8_t)bg_index;
        actor_indexes[scene_index] = (uint8_t)actor_index;
        scene_index++;
        gbs_json_document_close(&scene);
    }

    report->palettes_total = palette_count;
    for (size_t i = 0; i < palette_count; i++) {
        char name[48], detail[256] = "";
        snprintf(name, sizeof(name), "Palette %lu", (unsigned long)i);
        if (!gbs_write_gbvm_palette_data(build_root, (unsigned)i, name,
                 (const char (*)[4][24])palettes[i].dmg, palettes[i].dmg_count,
                 (const uint16_t (*)[4])palettes[i].cgb, palettes[i].cgb_count,
                 detail, sizeof(detail))) {
            report->palettes_failed++;
            if (error && error_capacity) snprintf(error, error_capacity, "%s", detail);
            goto fail;
        }
        report->palettes_compiled++;
    }
    if (scene_count) {
        char detail[256] = "";
        if (!gbs_write_png_byte_array_data(build_root, "scene_bg_palette_indices",
                "Scene background palette indexes", bg_indexes, scene_count,
                detail, sizeof(detail)) ||
            !gbs_write_png_byte_array_data(build_root, "scene_actor_palette_indices",
                "Scene actor palette indexes", actor_indexes, scene_count,
                detail, sizeof(detail))) {
            if (error && error_capacity) snprintf(error, error_capacity, "%s", detail);
            goto fail;
        }
    }
    if (scene_count) {
        char map_path[PALETTE_PATH_CAP], map_tmp[PALETTE_PATH_CAP];
        if (snprintf(map_path, sizeof(map_path), "%s/include/data/scene_palette_map.h", build_root) >= (int)sizeof(map_path) ||
            snprintf(map_tmp, sizeof(map_tmp), "%s.tmp", map_path) >= (int)sizeof(map_tmp)) {
            palette_error(error, error_capacity, "Scene palette map path is too long");
            goto fail;
        }
        FILE *map = fopen(map_tmp, "wb");
        if (!map) {
            palette_error(error, error_capacity, "Could not create generated scene palette map");
            goto fail;
        }
        fputs("#ifndef GB_STUDIO_SCENE_PALETTE_MAP_H\n#define GB_STUDIO_SCENE_PALETTE_MAP_H\n\n", map);
        for (size_t i = 0; i < palette_count; i++)
            fprintf(map, "#include \"palette_%lu.h\"\n", (unsigned long)i);
        fputc('\n', map);
        size_t map_index = 0;
        for (size_t i = 0; i < project->resource_count; i++) {
            const GbsResource *resource = &project->resources[i];
            if (strcmp(resource->type, "scene") != 0) continue;
            GbsJsonDocument scene = {0};
            char symbol[GBS_MODEL_TEXT_CAP] = "";
            if (!gbs_json_document_open(&scene, resource->path) ||
                !gbs_json_document_read_string(&scene, "/symbol", symbol, sizeof(symbol))) {
                if (scene.json_data) gbs_json_document_close(&scene);
                fclose(map); remove(map_tmp);
                palette_error(error, error_capacity, "Could not read scene symbol for palette map");
                goto fail;
            }
            gbs_json_document_close(&scene);
            if (!symbol[0] || map_index >= scene_count) {
                fclose(map); remove(map_tmp);
                palette_error(error, error_capacity, "Scene symbol or palette order is invalid");
                goto fail;
            }
            for (size_t c = 0; symbol[c]; c++) {
                unsigned char ch = (unsigned char)symbol[c];
                if (!(isalnum(ch) || ch == '_')) {
                    fclose(map); remove(map_tmp);
                    palette_error(error, error_capacity, "Scene symbol is unsafe for palette macros");
                    goto fail;
                }
            }
            fprintf(map, "#define SCENE_BG_PALETTE_%s palette_%u\n", symbol, (unsigned)bg_indexes[map_index]);
            fprintf(map, "#define SCENE_ACTOR_PALETTE_%s palette_%u\n", symbol, (unsigned)actor_indexes[map_index]);
            map_index++;
        }
        fputs("\n#endif\n", map);
        int map_ok = map_index == scene_count && !ferror(map);
        if (fclose(map) != 0) map_ok = 0;
        if (!map_ok || rename(map_tmp, map_path) != 0) {
            remove(map_tmp);
            palette_error(error, error_capacity, "Could not finish generated scene palette map");
            goto fail;
        }
    }
    report->palette_scene_mappings = scene_count;
    free(palettes); free(bg_indexes); free(actor_indexes);
    free(project); gbs_json_document_close(&settings);
    palette_error(error, error_capacity, "");
    return 1;

fail:
    free(palettes); free(bg_indexes); free(actor_indexes);
    free(project); gbs_json_document_close(&settings);
    if (error && error_capacity && !error[0])
        palette_error(error, error_capacity, "Scene palette compilation failed");
    return 0;
}

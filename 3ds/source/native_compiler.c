#include "native_compiler.h"

#include "project_model.h"
#include "png_tiles.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>

#define NATIVE_COMPILE_PATH_CAP 1024
#define NATIVE_COMPILE_TEXT_CAP 256

static void compiler_error(char *out, size_t capacity, const char *message) {
    if (!out || !capacity) return;
    snprintf(out, capacity, "%s", message ? message : "Native compiler error");
}
static int safe_path_component(const char *value) {
    if (!value || !*value || strcmp(value, ".") == 0 || strcmp(value, "..") == 0)
        return 0;
    for (size_t i = 0; value[i]; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) return 0;
    }
    return 1;
}
static int safe_c_symbol(const char *value) {
    if (!value || !*value) return 0;
    if (!(isalpha((unsigned char)value[0]) || value[0] == '_')) return 0;
    for (size_t i = 1; value[i]; i++) {
        if (!(isalnum((unsigned char)value[i]) || value[i] == '_')) return 0;
    }
    return 1;
}
static int compile_one_background(const GbsProject *project,
                                  const GbsResource *resource,
                                  const char *build_root,
                                  char *error, size_t error_capacity) {
    char symbol[NATIVE_COMPILE_TEXT_CAP] = "";
    char filename[NATIVE_COMPILE_TEXT_CAP] = "";
    char name[NATIVE_COMPILE_TEXT_CAP] = "";
    char plugin[NATIVE_COMPILE_TEXT_CAP] = "";
    char mono_override_id[NATIVE_COMPILE_TEXT_CAP] = "";
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        compiler_error(error, error_capacity, "Could not read background resource JSON");
        return 0;
    }
    int valid = gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) &&
                gbs_json_document_read_string(&document, "/filename", filename, sizeof(filename)) &&
                safe_c_symbol(symbol) && safe_path_component(filename);
    if (valid && !gbs_json_document_read_string(&document, "/name", name, sizeof(name)))
        snprintf(name, sizeof(name), "%s", resource->name);
    if (valid) (void)gbs_json_document_read_string(
        &document, "/plugin", plugin, sizeof(plugin));
    if (valid && plugin[0] && !safe_path_component(plugin)) valid = 0;

    int auto_color = 0;
    if (valid && gbs_json_document_read_boolean(&document, "/autoColor", &auto_color) &&
        auto_color) {
        valid = 0;
        compiler_error(error, error_capacity,
                       "Auto-color backgrounds need the unported GB Studio palette extractor");
    }
    int expected_width = 0, expected_height = 0;
    if (valid &&
        (!gbs_json_document_read_integer(&document, "/imageWidth", &expected_width) ||
         !gbs_json_document_read_integer(&document, "/imageHeight", &expected_height))) {
        valid = 0;
        compiler_error(error, error_capacity, "Background resource is missing image dimensions");
    }
    if (valid) (void)gbs_json_document_read_string(
        &document, "/monoOverrideId", mono_override_id, sizeof(mono_override_id));
    gbs_json_document_close(&document);
    if (!valid) {
        if (!error || !error_capacity || !error[0])
            compiler_error(error, error_capacity,
                           "Background resource has a missing or unsafe symbol/filename/plugin path");
        return 0;
    }

    char image_path[NATIVE_COMPILE_PATH_CAP];
    int path_length = plugin[0]
        ? snprintf(image_path, sizeof(image_path), "%s/plugins/%s/backgrounds/%s",
                   project->root, plugin, filename)
        : snprintf(image_path, sizeof(image_path), "%s/assets/backgrounds/%s",
                   project->root, filename);
    if (path_length < 0 || (size_t)path_length >= sizeof(image_path)) {
        compiler_error(error, error_capacity, "Background PNG path is too long");
        return 0;
    }

    /* GB Studio prefers the .mono.png override when the resource supplies one. */
    if (mono_override_id[0]) {
        size_t path_len = strlen(image_path);
        if (path_len >= 4 && strcasecmp(image_path + path_len - 4, ".png") == 0) {
            char mono_path[NATIVE_COMPILE_PATH_CAP];
            int mono_len = snprintf(mono_path, sizeof(mono_path), "%.*s.mono.png",
                                    (int)(path_len - 4), image_path);
            if (mono_len >= 0 && (size_t)mono_len < sizeof(mono_path)) {
                FILE *mono_file = fopen(mono_path, "rb");
                if (mono_file) {
                    fclose(mono_file);
                    snprintf(image_path, sizeof(image_path), "%s", mono_path);
                }
            }
        }
    }

    GbsPngTileOptions options;
    memset(&options, 0, sizeof(options));
    GbsCompiledPngTiles compiled;
    char detail[256] = "";
    if (!gbs_compile_png_tiles(image_path, &options, &compiled,
                               detail, sizeof(detail))) {
        if (error && error_capacity) snprintf(error, error_capacity, "%s: %s", filename, detail);
        return 0;
    }
    if ((int)compiled.image_width != expected_width ||
        (int)compiled.image_height != expected_height) {
        gbs_compiled_png_tiles_destroy(&compiled);
        compiler_error(error, error_capacity,
                       "Decoded PNG dimensions do not match the background .gbsres metadata");
        return 0;
    }

    int ok = gbs_write_png_background_data(build_root, symbol, name,
                                            &compiled, 0, detail, sizeof(detail));
    gbs_compiled_png_tiles_destroy(&compiled);
    if (!ok) {
        if (error && error_capacity) snprintf(error, error_capacity, "%s: %s", symbol, detail);
        return 0;
    }
    return 1;
}

int gbs_compile_project_backgrounds(const char *project_root,
                                    const char *build_root,
                                    GbsNativeCompileReport *report,
                                    char *error, size_t error_capacity) {
    if (!project_root || !build_root || !report) {
        compiler_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->backgrounds_total = 0;
    report->backgrounds_compiled = 0;
    report->backgrounds_failed = 0;
    if (error && error_capacity) error[0] = '\0';
    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        compiler_error(error, error_capacity, "Not enough memory for the project resource index");
        return 0;
    }
    if (!gbs_project_open(project_root, project)) {
        free(project);
        compiler_error(error, error_capacity, "Could not open GB Studio project metadata");
        return 0;
    }
    if (project->truncated) {
        free(project);
        compiler_error(error, error_capacity, "Project resource index is truncated; refusing an incomplete background pass");
        return 0;
    }

    char settings_path[NATIVE_COMPILE_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) >= (int)sizeof(settings_path)) {
        free(project);
        compiler_error(error, error_capacity, "Project settings path is too long");
        return 0;
    }
    char color_mode[32] = "";
    if (!gbs_json_read_string(settings_path, "colorMode",
                              color_mode, sizeof(color_mode)) ||
        strcmp(color_mode, "mono") != 0) {
        free(project);
        compiler_error(error, error_capacity,
                       "This background compiler pass currently requires project colorMode 'mono'");
        return 0;
    }

    report->backgrounds_total = gbs_project_count_type(project, "background");
    if (!report->backgrounds_total) {
        free(project);
        compiler_error(error, error_capacity, "This project contains no indexed background resources");
        return 0;
    }

    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "background") != 0) continue;
        if (!compile_one_background(project, resource, build_root,
                                    error, error_capacity)) {
            report->backgrounds_failed++;
            free(project);
            return 0;
        }
        report->backgrounds_compiled++;
    }
    if (report->backgrounds_compiled != report->backgrounds_total) {
        free(project);
        compiler_error(error, error_capacity, "Background compile count does not match the indexed resources");
        return 0;
    }
    free(project);
    compiler_error(error, error_capacity, "");
    return 1;
}


static int compile_one_tileset(const GbsProject *project,
                               const GbsResource *resource,
                               const char *build_root,
                               char *error, size_t error_capacity) {
    char symbol[NATIVE_COMPILE_TEXT_CAP] = "";
    char filename[NATIVE_COMPILE_TEXT_CAP] = "";
    char name[NATIVE_COMPILE_TEXT_CAP] = "";
    char plugin[NATIVE_COMPILE_TEXT_CAP] = "";
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        compiler_error(error, error_capacity, "Could not read tileset resource JSON");
        return 0;
    }

    int valid =
        gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) &&
        gbs_json_document_read_string(&document, "/filename", filename, sizeof(filename)) &&
        safe_c_symbol(symbol) && safe_path_component(filename);
    if (valid && !gbs_json_document_read_string(&document, "/name", name, sizeof(name)))
        snprintf(name, sizeof(name), "%s", resource->name);
    if (valid) (void)gbs_json_document_read_string(
        &document, "/plugin", plugin, sizeof(plugin));
    if (valid && plugin[0] && !safe_path_component(plugin)) valid = 0;

    int expected_width = 0, expected_height = 0;
    if (valid &&
        (!gbs_json_document_read_integer(&document, "/imageWidth", &expected_width) ||
         !gbs_json_document_read_integer(&document, "/imageHeight", &expected_height) ||
         expected_width < 8 || expected_height < 8 ||
         expected_width > 2040 || expected_height > 2040)) {
        valid = 0;
        compiler_error(error, error_capacity,
                       "Tileset resource has invalid image dimensions");
    }
    gbs_json_document_close(&document);
    if (!valid) {
        if (!error || !error_capacity || !error[0])
            compiler_error(error, error_capacity,
                           "Tileset resource has a missing or unsafe symbol/filename/plugin path");
        return 0;
    }

    char image_path[NATIVE_COMPILE_PATH_CAP];
    int path_length = plugin[0]
        ? snprintf(image_path, sizeof(image_path), "%s/plugins/%s/tilesets/%s",
                   project->root, plugin, filename)
        : snprintf(image_path, sizeof(image_path), "%s/assets/tilesets/%s",
                   project->root, filename);
    if (path_length < 0 || (size_t)path_length >= sizeof(image_path)) {
        compiler_error(error, error_capacity, "Tileset PNG path is too long");
        return 0;
    }

    uint16_t tiles_wide = 0, tiles_high = 0;
    uint8_t *tile_data = NULL;
    size_t tile_count = 0;
    char detail[256] = "";
    if (!gbs_read_png_tile_sheet(image_path, &tiles_wide, &tiles_high,
                                 &tile_data, &tile_count,
                                 detail, sizeof(detail))) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "%s: %s", filename, detail);
        return 0;
    }
    if ((unsigned)tiles_wide * 8u != (unsigned)expected_width ||
        (unsigned)tiles_high * 8u != (unsigned)expected_height) {
        free(tile_data);
        compiler_error(error, error_capacity,
                       "Decoded tileset PNG dimensions do not match its .gbsres metadata");
        return 0;
    }

    int ok = gbs_write_png_tileset_data(build_root, symbol, name,
                                        tile_data, tile_count,
                                        detail, sizeof(detail));
    free(tile_data);
    if (!ok) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "%s: %s", symbol, detail);
        return 0;
    }
    return 1;
}

int gbs_compile_project_tilesets(const char *project_root,
                                 const char *build_root,
                                 GbsNativeCompileReport *report,
                                 char *error, size_t error_capacity) {
    if (!project_root || !build_root || !report) {
        compiler_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->tilesets_total = 0;
    report->tilesets_compiled = 0;
    report->tilesets_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        compiler_error(error, error_capacity, "Not enough memory for the project resource index");
        return 0;
    }
    if (!gbs_project_open(project_root, project)) {
        free(project);
        compiler_error(error, error_capacity, "Could not open GB Studio project metadata");
        return 0;
    }
    if (project->truncated) {
        free(project);
        compiler_error(error, error_capacity,
                       "Project resource index is truncated; refusing an incomplete tileset pass");
        return 0;
    }

    report->tilesets_total = gbs_project_count_type(project, "tileset");
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "tileset") != 0) continue;
        if (!compile_one_tileset(project, resource, build_root, error, error_capacity)) {
            report->tilesets_failed++;
            free(project);
            return 0;
        }
        report->tilesets_compiled++;
    }
    if (report->tilesets_compiled != report->tilesets_total) {
        free(project);
        compiler_error(error, error_capacity,
                       "Tileset compile count does not match the indexed resources");
        return 0;
    }
    free(project);
    compiler_error(error, error_capacity, "");
    return 1;
}

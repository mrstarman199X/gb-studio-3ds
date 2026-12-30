#include "native_compiler.h"

#include "project_model.h"
#include "png_tiles.h"

#include <stdio.h>
#include <string.h>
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
static int read_resource_text(const GbsResource *resource, const char *pointer,
                              char *out, size_t capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) return 0;
    int ok = gbs_json_document_read_string(&document, pointer, out, capacity);
    gbs_json_document_close(&document);
    return ok;
}
static int read_resource_integer(const GbsResource *resource,
                                 const char *pointer, int *out) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) return 0;
    int ok = gbs_json_document_read_integer(&document, pointer, out);
    gbs_json_document_close(&document);
    return ok;
}
static int read_resource_boolean(const GbsResource *resource,
                                 const char *pointer, int *out) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) return 0;
    int ok = gbs_json_document_read_boolean(&document, pointer, out);
    gbs_json_document_close(&document);
    return ok;
}
static int compile_one_background(const GbsProject *project,
                                  const GbsResource *resource,
                                  const char *build_root,
                                  char *error, size_t error_capacity) {
    char symbol[NATIVE_COMPILE_TEXT_CAP] = "";
    char filename[NATIVE_COMPILE_TEXT_CAP] = "";
    char name[NATIVE_COMPILE_TEXT_CAP] = "";
    char plugin[NATIVE_COMPILE_TEXT_CAP] = "";
    if (!read_resource_text(resource, "/symbol", symbol, sizeof(symbol)) ||
        !read_resource_text(resource, "/filename", filename, sizeof(filename)) ||
        !safe_c_symbol(symbol) || !safe_path_component(filename)) {
        compiler_error(error, error_capacity, "Background resource has a missing or unsafe symbol/filename");
        return 0;
    }
    if (!read_resource_text(resource, "/name", name, sizeof(name)))
        snprintf(name, sizeof(name), "%s", resource->name);
    (void)read_resource_text(resource, "/plugin", plugin, sizeof(plugin));
    if (plugin[0] && !safe_path_component(plugin)) {
        compiler_error(error, error_capacity, "Background resource has an unsafe plugin path");
        return 0;
    }
    int auto_color = 0;
    if (read_resource_boolean(resource, "/autoColor", &auto_color) && auto_color) {
        compiler_error(error, error_capacity, "Auto-color backgrounds need the unported GB Studio palette extractor");
        return 0;
    }
    int expected_width = 0, expected_height = 0;
    if (!read_resource_integer(resource, "/imageWidth", &expected_width) ||
        !read_resource_integer(resource, "/imageHeight", &expected_height)) {
        compiler_error(error, error_capacity, "Background resource is missing image dimensions");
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
    memset(report, 0, sizeof(*report));
    GbsProject project;
    if (!gbs_project_open(project_root, &project)) {
        compiler_error(error, error_capacity, "Could not open GB Studio project metadata");
        return 0;
    }
    if (project.truncated) {
        compiler_error(error, error_capacity, "Project resource index is truncated; refusing an incomplete background pass");
        return 0;
    }

    char settings_path[NATIVE_COMPILE_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) >= (int)sizeof(settings_path)) {
        compiler_error(error, error_capacity, "Project settings path is too long");
        return 0;
    }
    char color_mode[32] = "";
    if (!gbs_json_read_string(settings_path, "colorMode",
                              color_mode, sizeof(color_mode)) ||
        strcmp(color_mode, "mono") != 0) {
        compiler_error(error, error_capacity,
                       "This background compiler pass currently requires project colorMode 'mono'");
        return 0;
    }

    report->backgrounds_total = gbs_project_count_type(&project, "background");
    if (!report->backgrounds_total) {
        compiler_error(error, error_capacity, "This project contains no indexed background resources");
        return 0;
    }

    for (size_t i = 0; i < project.resource_count; i++) {
        const GbsResource *resource = &project.resources[i];
        if (strcmp(resource->type, "background") != 0) continue;
        if (!compile_one_background(&project, resource, build_root,
                                    error, error_capacity)) {
            report->backgrounds_unsupported++;
            return 0;
        }
        report->backgrounds_compiled++;
    }
    if (report->backgrounds_compiled != report->backgrounds_total) {
        compiler_error(error, error_capacity, "Background compile count does not match the indexed resources");
        return 0;
    }
    compiler_error(error, error_capacity, "");
    return 1;
}

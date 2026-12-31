#include "native_compiler.h"
#include "project_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int pipeline_error(char *error, size_t capacity, const char *message) {
    if (error && capacity) snprintf(error, capacity, "%s", message ? message : "Native asset compilation failed");
    return 0;
}

#define RUN_PASS(function_name, pass_label) \
    do { \
        if (!(function_name)(project_root, build_root, report, error, error_capacity)) { \
            if (error && error_capacity && error[0] == '\0') \
                snprintf(error, error_capacity, "%s pass failed", pass_label); \
            return 0; \
        } \
    } while (0)

int gbs_compile_project_native_assets(const char *project_root,
                                      const char *build_root,
                                      GbsNativeCompileReport *report,
                                      char *error, size_t error_capacity) {
    GbsProject *validation_project = (GbsProject *)malloc(sizeof(*validation_project));
    if (!validation_project) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "Not enough memory for project resource validation");
        return 0;
    }
    if (!gbs_project_open(project_root, validation_project)) {
        free(validation_project);
        if (error && error_capacity)
            snprintf(error, error_capacity, "Could not open GB Studio project metadata");
        return 0;
    }
    int project_valid = gbs_project_validate_unique_resources(
        validation_project, error, error_capacity);
    free(validation_project);
    if (!project_valid) return 0;

    if (!project_root || !project_root[0] ||
        !build_root || !build_root[0] || !report) {
        return pipeline_error(error, error_capacity,
                              "Missing project or generated build path");
    }
    memset(report, 0, sizeof(*report));
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        return pipeline_error(error, error_capacity,
                              "Not enough memory for native asset compilation index");
    }
    if (!gbs_project_open(project_root, project) ||
        project->truncated || project->invalid_resource_count) {
        free(project);
        return pipeline_error(error, error_capacity,
                              "Project resource index is incomplete or contains invalid resources");
    }

    size_t backgrounds = gbs_project_count_type(project, "background");
    size_t tilesets = gbs_project_count_type(project, "tileset");
    size_t scenes = gbs_project_count_type(project, "scene");
    free(project);

    /*
     * The background pass currently supports monochrome projects only and
     * reports a precise error for mixed/CGB input. Do not skip it when data
     * exists: silent omission would result in a broken ROM.
     */
    if (backgrounds) RUN_PASS(gbs_compile_project_backgrounds, "Background");
    if (tilesets) RUN_PASS(gbs_compile_project_tilesets, "Tileset");

    if (scenes) {
        RUN_PASS(gbs_compile_project_scene_tilemaps, "Scene tilemap");
        RUN_PASS(gbs_compile_project_scene_collisions, "Scene collision");
    }

    /* These passes accept an empty resource class and leave its counters zero. */
    if (scenes) RUN_PASS(gbs_compile_project_palettes, "Palette");
    RUN_PASS(gbs_compile_project_sounds, "Sound");
    RUN_PASS(gbs_compile_project_fonts, "Font");
    RUN_PASS(gbs_compile_project_avatars, "Avatar");
    RUN_PASS(gbs_compile_project_emotes, "Emote");
    RUN_PASS(gbs_compile_project_sprites, "Sprite");
    RUN_PASS(gbs_compile_project_scripts, "Script");
    if (scenes) RUN_PASS(gbs_compile_project_scene_data, "Scene data");

    if (error && error_capacity) error[0] = '\0';
    return 1;
}

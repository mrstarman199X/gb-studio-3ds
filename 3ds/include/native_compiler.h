#ifndef GB_STUDIO_NATIVE_COMPILER_H
#define GB_STUDIO_NATIVE_COMPILER_H

#include <stddef.h>

typedef struct {
    size_t backgrounds_total;
    size_t backgrounds_compiled;
    size_t backgrounds_failed;
    size_t tilesets_total;
    size_t tilesets_compiled;
    size_t tilesets_failed;
    size_t scene_tilemaps_total;
    size_t scene_tilemaps_compiled;
    size_t scene_tilemaps_failed;
    size_t scene_tilemaps_total;
    size_t scene_tilemaps_compiled;
    size_t scene_tilemaps_failed;
} GbsNativeCompileReport;

/*
 * Compile the manual monochrome background images in a GB Studio project into
 * the GBVM generated C data tree. This is a partial asset stage, not a full ROM
 * build. It rejects color/auto-color projects rather than silently discarding
 * their palette semantics.
 */
int gbs_compile_project_backgrounds(const char *project_root,
                                    const char *build_root,
                                    GbsNativeCompileReport *report,
                                    char *error, size_t error_capacity);

/*
 * Compile every project tileset PNG to its original GBVM tileset_t C/header.
 * Empty tileset collections are valid and produce no output files.
 */
int gbs_compile_project_tilesets(const char *project_root,
                                 const char *build_root,
                                 GbsNativeCompileReport *report,
                                 char *error, size_t error_capacity);

/*
 * Compile scenes with layered tilemaps into GBVM background_t data. This
 * initial native scene pass supports monochrome/manual grayscale tile data;
 * CGB scene attributes and palette extraction remain a separate stage.
 */
int gbs_compile_project_scene_tilemaps(const char *project_root,
                                       const char *build_root,
                                       GbsNativeCompileReport *report,
                                       char *error, size_t error_capacity);

/*
 * Compile compressed scene tilemap layers to the original GBVM background_t
 * resources. This consumes GB Studio's native .gbsres layer and tileset data.
 */
int gbs_compile_project_scene_tilemaps(const char *project_root,
                                       const char *build_root,
                                       GbsNativeCompileReport *report,
                                       char *error, size_t error_capacity);

#endif

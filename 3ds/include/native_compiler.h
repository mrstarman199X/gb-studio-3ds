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
    size_t scene_collisions_total;
    size_t scene_collisions_compiled;
    size_t scene_collisions_failed;
} GbsNativeCompileReport;

/*
 * Compile manual monochrome background images into GBVM generated C data.
 * Color/auto-color backgrounds are rejected rather than losing palette data.
 */
int gbs_compile_project_backgrounds(const char *project_root,
                                    const char *build_root,
                                    GbsNativeCompileReport *report,
                                    char *error, size_t error_capacity);

/* Emit each tileset as its original GBVM tileset_t C/header pair. */
int gbs_compile_project_tilesets(const char *project_root,
                                 const char *build_root,
                                 GbsNativeCompileReport *report,
                                 char *error, size_t error_capacity);

/*
 * Decode scene tile layers and emit GBVM background_t data, including mixed
 * and CGB bank layouts. The special LOGO 360-tile arrangement is not included.
 */
int gbs_compile_project_scene_tilemaps(const char *project_root,
                                       const char *build_root,
                                       GbsNativeCompileReport *report,
                                       char *error, size_t error_capacity);

/* Emit the decompressed collision byte array used by each GBVM scene_t. */
int gbs_compile_project_scene_collisions(const char *project_root,
                                         const char *build_root,
                                         GbsNativeCompileReport *report,
                                         char *error, size_t error_capacity);

#endif

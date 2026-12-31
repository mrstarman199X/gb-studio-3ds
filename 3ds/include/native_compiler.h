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
    size_t palettes_total;
    size_t palettes_compiled;
    size_t palettes_failed;
    size_t palette_scene_mappings;
    size_t sounds_total;
    size_t sounds_compiled;
    size_t sounds_failed;
    size_t fonts_total;
    size_t fonts_compiled;
    size_t fonts_failed;
    size_t avatars_total;
    size_t avatars_compiled;
    size_t avatars_failed;
    size_t emotes_total;
    size_t emotes_compiled;
    size_t emotes_failed;
    size_t sprites_total;
    size_t sprites_compiled;
    size_t sprites_failed;
    size_t scripts_total;
    size_t scripts_compiled;
    size_t scripts_failed;
    size_t scenes_total;
    size_t scenes_compiled;
    size_t scenes_failed;
} GbsNativeCompileReport;

int gbs_compile_project_backgrounds(const char *project_root,
                                    const char *build_root,
                                    GbsNativeCompileReport *report,
                                    char *error, size_t error_capacity);
int gbs_compile_project_tilesets(const char *project_root,
                                 const char *build_root,
                                 GbsNativeCompileReport *report,
                                 char *error, size_t error_capacity);
int gbs_compile_project_scene_tilemaps(const char *project_root,
                                       const char *build_root,
                                       GbsNativeCompileReport *report,
                                       char *error, size_t error_capacity);
int gbs_compile_project_scene_collisions(const char *project_root,
                                         const char *build_root,
                                         GbsNativeCompileReport *report,
                                         char *error, size_t error_capacity);
int gbs_compile_project_palettes(const char *project_root,
                                 const char *build_root,
                                 GbsNativeCompileReport *report,
                                 char *error, size_t error_capacity);

int gbs_compile_project_sounds(const char *project_root,
                               const char *build_root,
                               GbsNativeCompileReport *report,
                               char *error, size_t error_capacity);

int gbs_compile_project_fonts(const char *project_root,
                              const char *build_root,
                              GbsNativeCompileReport *report,
                              char *error, size_t error_capacity);

int gbs_compile_project_avatars(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity);
int gbs_compile_project_emotes(const char *project_root,
                               const char *build_root,
                               GbsNativeCompileReport *report,
                               char *error, size_t error_capacity);

int gbs_compile_project_sprites(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity);
int gbs_compile_project_scene_data(const char *project_root,
                                   const char *build_root,
                                   GbsNativeCompileReport *report,
                                   char *error, size_t error_capacity);
int gbs_compile_project_scripts(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity);

/* Run the currently implemented deterministic resource-to-GBVM asset passes. */
int gbs_compile_project_native_assets(const char *project_root,
                                      const char *build_root,
                                      GbsNativeCompileReport *report,
                                      char *error, size_t error_capacity);

#endif

#ifndef GB_STUDIO_PROJECT_MODEL_H
#define GB_STUDIO_PROJECT_MODEL_H

#include <stddef.h>

#define GBS_MODEL_MAX_RESOURCES 768
#define GBS_MODEL_PATH_CAP 512
#define GBS_MODEL_TEXT_CAP 96

typedef struct {
    char type[32];
    char id[GBS_MODEL_TEXT_CAP];
    char name[GBS_MODEL_TEXT_CAP];
    char filename[GBS_MODEL_TEXT_CAP];
    char path[GBS_MODEL_PATH_CAP];
    unsigned long file_size;
    int valid_json;
} GbsResource;

typedef struct {
    char name[GBS_MODEL_TEXT_CAP];
    char author[GBS_MODEL_TEXT_CAP];
    char version[32];
    char root[GBS_MODEL_PATH_CAP];
    GbsResource resources[GBS_MODEL_MAX_RESOURCES];
    size_t resource_count;
    size_t invalid_resource_count;
    int metadata_valid;
    int truncated;
} GbsProject;

int gbs_project_open(const char *project_root, GbsProject *project);
const GbsResource *gbs_project_resource(const GbsProject *project, size_t index);
size_t gbs_project_count_type(const GbsProject *project, const char *type);
const GbsResource *gbs_project_find_id(const GbsProject *project, const char *id);
int gbs_json_read_string(const char *path, const char *key, char *out, size_t capacity);
int gbs_json_read_integer(const char *path, const char *key, int *out);
int gbs_json_write_string(const char *path, const char *key, const char *value);
int gbs_json_write_integer(const char *path, const char *key, int value);

/* RFC 6901 JSON Pointer accessors for nested project resources. */
int gbs_json_read_string_path(const char *path, const char *pointer,
                              char *out, size_t capacity);
int gbs_json_read_integer_path(const char *path, const char *pointer, int *out);
int gbs_json_read_boolean_path(const char *path, const char *pointer, int *out);
int gbs_json_array_length(const char *path, const char *pointer, size_t *out);
int gbs_json_array_read_string(const char *path, const char *pointer,
                               size_t index, char *out, size_t capacity);
int gbs_json_array_read_integer(const char *path, const char *pointer,
                                size_t index, int *out);
int gbs_json_write_string_path(const char *path, const char *pointer,
                               const char *value);
int gbs_json_write_integer_path(const char *path, const char *pointer, int value);

#endif

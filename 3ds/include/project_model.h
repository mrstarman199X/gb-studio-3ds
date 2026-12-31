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
int gbs_project_validate_unique_resources(const GbsProject *project,
                                          char *error, size_t error_capacity);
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


typedef enum {
    GBS_JSON_INVALID = -1,
    GBS_JSON_OBJECT = 0,
    GBS_JSON_ARRAY = 1,
    GBS_JSON_STRING = 2,
    GBS_JSON_NUMBER = 3,
    GBS_JSON_BOOLEAN = 4,
    GBS_JSON_NULL = 5
} GbsJsonValueType;

typedef struct {
    void *json_data;
    void *token_data;
    size_t json_length;
    size_t token_count;
} GbsJsonDocument;

int gbs_json_document_open(GbsJsonDocument *document, const char *path);
void gbs_json_document_close(GbsJsonDocument *document);
GbsJsonValueType gbs_json_document_value_type(const GbsJsonDocument *document,
                                               const char *pointer);
int gbs_json_document_read_string(const GbsJsonDocument *document,
                                  const char *pointer, char *out, size_t capacity);
int gbs_json_document_read_integer(const GbsJsonDocument *document,
                                   const char *pointer, int *out);
int gbs_json_document_read_number(const GbsJsonDocument *document,
                                  const char *pointer, double *out);
int gbs_json_document_read_boolean(const GbsJsonDocument *document,
                                   const char *pointer, int *out);
int gbs_json_document_array_length(const GbsJsonDocument *document,
                                   const char *pointer, size_t *out);
int gbs_json_document_array_read_string(const GbsJsonDocument *document,
                                        const char *pointer, size_t index,
                                        char *out, size_t capacity);
int gbs_json_document_array_read_integer(const GbsJsonDocument *document,
                                         const char *pointer, size_t index,
                                         int *out);
int gbs_json_document_object_length(const GbsJsonDocument *document,
                                    const char *pointer, size_t *out);
int gbs_json_document_object_read_key(const GbsJsonDocument *document,
                                      const char *pointer, size_t index,
                                      char *out, size_t capacity);

#endif

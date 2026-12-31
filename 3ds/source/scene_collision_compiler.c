#include "native_compiler.h"

#include "project_model.h"
#include "png_tiles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <limits.h>

#define COLLISION_PATH_CAP 1024u
#define COLLISION_TEXT_CAP 256u
#define COLLISION_MAX_CELLS 65025u

static void collision_error(char *out, size_t capacity, const char *message) {
    if (!out || !capacity) return;
    snprintf(out, capacity, "%s", message ? message : "Collision compiler error");
}

static int collision_valid_symbol(const char *value) {
    if (!value || !*value ||
        !(isalpha((unsigned char)value[0]) || value[0] == '_')) return 0;
    for (size_t i = 1; value[i]; i++) {
        if (!(isalnum((unsigned char)value[i]) || value[i] == '_')) return 0;
    }
    return 1;
}

static int collision_hex_digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int collision_parse_hex(const char *text, size_t length, uint32_t *out) {
    if (!text || !length || !out) return 0;
    uint64_t value = 0;
    for (size_t i = 0; i < length; i++) {
        int digit = collision_hex_digit((unsigned char)text[i]);
        if (digit < 0) return 0;
        value = value * 16u + (unsigned)digit;
        if (value > UINT32_MAX) return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

static int collision_decode_rle(const char *encoded, uint8_t *out,
                                size_t capacity) {
    if (!encoded || !out) return 0;
    size_t length = strlen(encoded);
    size_t input = 0, written = 0;
    if (!length) {
        memset(out, 0, capacity);
        return 1;
    }
    while (input < length) {
        if (length - input < 3u) return 0;
        uint32_t value = 0, count = 0;
        if (!collision_parse_hex(encoded + input, 2u, &value)) return 0;
        input += 2u;
        if (encoded[input] == '!') {
            count = 1;
            input++;
        } else {
            size_t count_start = input;
            while (input < length && encoded[input] != '+') input++;
            if (input == length ||
                !collision_parse_hex(encoded + count_start,
                                     input - count_start, &count) ||
                !count) return 0;
            input++;
        }
        if ((size_t)count > capacity - written) return 0;
        memset(out + written, (int)value, count);
        written += count;
    }
    /* GB Studio resource dimensions define the exact grid; unused cells are blank. */
    if (written < capacity) memset(out + written, 0, capacity - written);
    return 1;
}

static int collision_read_alloc(const GbsJsonDocument *document,
                                const char *pointer, char **out) {
    if (!document || !pointer || !out || document->json_length > 16u * 1024u * 1024u)
        return 0;
    *out = NULL;
    size_t capacity = document->json_length + 1u;
    char *buffer = (char *)malloc(capacity);
    if (!buffer) return 0;
    buffer[0] = '\0';
    if (!gbs_json_document_read_string(document, pointer, buffer, capacity)) {
        free(buffer);
        return 0;
    }
    *out = buffer;
    return 1;
}

static int collision_compile_one(const GbsResource *resource,
                                 const char *build_root,
                                 char *error, size_t error_capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        collision_error(error, error_capacity, "Could not open scene collision resource");
        return 0;
    }
    char name[GBS_MODEL_TEXT_CAP] = "";
    char symbol[COLLISION_TEXT_CAP] = "";
    int width = 0, height = 0;
    if (!gbs_json_document_read_string(&document, "/name", name, sizeof(name)) ||
        !gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) ||
        !gbs_json_document_read_integer(&document, "/width", &width) ||
        !gbs_json_document_read_integer(&document, "/height", &height) ||
        !collision_valid_symbol(symbol) ||
        width <= 0 || height <= 0 || width > 255 || height > 255 ||
        (size_t)width > SIZE_MAX / (size_t)height) {
        gbs_json_document_close(&document);
        collision_error(error, error_capacity, "Scene collision resource has invalid dimensions or symbol");
        return 0;
    }
    size_t cells = (size_t)width * (size_t)height;
    if (!cells || cells > COLLISION_MAX_CELLS) {
        gbs_json_document_close(&document);
        collision_error(error, error_capacity, "Scene collision map exceeds the 255x255 limit");
        return 0;
    }
    char *encoded = NULL;
    if (!collision_read_alloc(&document, "/collisions", &encoded)) {
        gbs_json_document_close(&document);
        collision_error(error, error_capacity, "Could not read compressed scene collision data");
        return 0;
    }
    gbs_json_document_close(&document);

    uint8_t *values = (uint8_t *)malloc(cells);
    if (!values) {
        free(encoded);
        collision_error(error, error_capacity, "Not enough memory to decompress scene collisions");
        return 0;
    }
    int decoded = collision_decode_rle(encoded, values, cells);
    free(encoded);
    if (!decoded) {
        free(values);
        collision_error(error, error_capacity, "Scene collisions contain invalid hexadecimal run-length data");
        return 0;
    }

    char output_symbol[COLLISION_TEXT_CAP + 16];
    if (snprintf(output_symbol, sizeof(output_symbol), "%s_collisions", symbol) >=
        (int)sizeof(output_symbol)) {
        free(values);
        collision_error(error, error_capacity, "Scene collision symbol is too long");
        return 0;
    }
    char detail[256] = "";
    int ok = gbs_write_png_byte_array_data(build_root, output_symbol, name,
                                           values, cells, detail, sizeof(detail));
    free(values);
    if (!ok) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "%s: %s", output_symbol, detail);
        return 0;
    }
    return 1;
}

int gbs_compile_project_scene_collisions(const char *project_root,
                                         const char *build_root,
                                         GbsNativeCompileReport *report,
                                         char *error, size_t error_capacity) {
    if (!project_root || !build_root || !report) {
        collision_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->scene_collisions_total = 0;
    report->scene_collisions_compiled = 0;
    report->scene_collisions_failed = 0;

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        collision_error(error, error_capacity, "Not enough memory for project resource index");
        return 0;
    }
    if (!gbs_project_open(project_root, project)) {
        free(project);
        collision_error(error, error_capacity, "Could not open GB Studio project metadata");
        return 0;
    }
    if (project->truncated) {
        free(project);
        collision_error(error, error_capacity, "Project resource index is truncated");
        return 0;
    }

    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0) continue;
        report->scene_collisions_total++;
        if (!collision_compile_one(resource, build_root, error, error_capacity)) {
            report->scene_collisions_failed++;
            free(project);
            return 0;
        }
        report->scene_collisions_compiled++;
    }
    free(project);
    collision_error(error, error_capacity, "");
    return 1;
}

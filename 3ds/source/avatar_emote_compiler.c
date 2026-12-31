#include "native_compiler.h"
#include "project_model.h"
#include "stb_image.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define ICON_PATH_CAP 1024
#define ICON_TEXT_CAP 128
#define ICON_FILE_LIMIT (8u * 1024u * 1024u)
#define ICON_MAX_DIMENSION 1024u
#define AVATAR_GROUP_SIZE 16u
#define AVATAR_TOTAL_LIMIT (2u * 1024u * 1024u)
#define ICON_TILE_BYTES 16u

typedef struct {
    uint8_t *data;
    size_t length;
    char id[GBS_MODEL_TEXT_CAP];
} GbsAvatarData;

static void icon_error(char *out, size_t cap, const char *message) {
    if (out && cap) snprintf(out, cap, "%s", message ? message : "Icon compiler error");
}

static int safe_component(const char *value) {
    if (!value || !value[0] || strcmp(value, ".") == 0 || strcmp(value, "..") == 0)
        return 0;
    for (size_t i = 0; value[i]; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) return 0;
    }
    return 1;
}

static int safe_symbol(const char *value) {
    if (!value || !value[0] ||
        !(isalpha((unsigned char)value[0]) || value[0] == '_')) return 0;
    for (size_t i = 1; value[i]; i++) {
        if (!(isalnum((unsigned char)value[i]) || value[i] == '_')) return 0;
    }
    return 1;
}

static int make_directories(const char *path) {
    char buffer[ICON_PATH_CAP];
    size_t length = strlen(path);
    if (!length || length >= sizeof(buffer)) return 0;
    memcpy(buffer, path, length + 1);
    for (size_t i = 1; i < length; i++) {
        if (buffer[i] == '/') {
            buffer[i] = '\0';
            if (mkdir(buffer, 0777) != 0 && errno != EEXIST) return 0;
            buffer[i] = '/';
        }
    }
    if (mkdir(buffer, 0777) != 0 && errno != EEXIST) return 0;
    return 1;
}

static int load_indexed_png(const char *path, int emote_mode,
                            uint8_t **pixels_out, unsigned *width_out,
                            unsigned *height_out,
                            char *error, size_t error_capacity) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        icon_error(error, error_capacity, "Could not open PNG asset");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        icon_error(error, error_capacity, "Could not seek PNG asset");
        return 0;
    }
    long file_length = ftell(file);
    if (file_length < 8 || (unsigned long)file_length > ICON_FILE_LIMIT ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        icon_error(error, error_capacity, "PNG asset is empty or exceeds the 8 MiB input limit");
        return 0;
    }
    stbi_uc *encoded = (stbi_uc *)malloc((size_t)file_length);
    if (!encoded) {
        fclose(file);
        icon_error(error, error_capacity, "Not enough memory to read PNG asset");
        return 0;
    }
    size_t bytes_read = fread(encoded, 1, (size_t)file_length, file);
    int io_ok = bytes_read == (size_t)file_length && !ferror(file);
    fclose(file);
    if (!io_ok || file_length > INT32_MAX) {
        free(encoded);
        icon_error(error, error_capacity, "Could not read complete PNG asset");
        return 0;
    }

    int width = 0, height = 0, channels = 0;
    stbi_uc *rgba = stbi_load_from_memory(encoded, (int)file_length,
                                           &width, &height, &channels, 4);
    free(encoded);
    (void)channels;
    if (!rgba || width <= 0 || height <= 0 ||
        (unsigned)width > ICON_MAX_DIMENSION ||
        (unsigned)height > ICON_MAX_DIMENSION) {
        if (rgba) stbi_image_free(rgba);
        icon_error(error, error_capacity,
                   "PNG dimensions must be between 1 and 1024 pixels");
        return 0;
    }

    size_t count = (size_t)width * (size_t)height;
    uint8_t *indexed = (uint8_t *)malloc(count);
    if (!indexed) {
        stbi_image_free(rgba);
        icon_error(error, error_capacity, "Not enough memory to index PNG asset");
        return 0;
    }

    for (size_t i = 0; i < count; i++) {
        unsigned red = rgba[i * 4];
        unsigned green = rgba[i * 4 + 1];
        unsigned blue = rgba[i * 4 + 2];
        unsigned alpha = rgba[i * 4 + 3];
        if (emote_mode) {
            /* GB Studio spriteDataIndexFn: green, blue, and alpha transparency keys. */
            if ((green > 249 && red < 180 && blue < 20) ||
                (blue >= 200 && green < 20) || alpha < 200) {
                indexed[i] = 0;
            } else if (green >= 205) {
                indexed[i] = 1;
            } else if (green >= 130) {
                indexed[i] = 2;
            } else {
                indexed[i] = 3;
            }
        } else {
            /* GB Studio tileDataIndexFn intentionally ignores alpha. */
            if (green < 65) indexed[i] = 3;
            else if (green < 130) indexed[i] = 2;
            else if (green < 205) indexed[i] = 1;
            else indexed[i] = 0;
        }
    }
    stbi_image_free(rgba);
    *pixels_out = indexed;
    *width_out = (unsigned)width;
    *height_out = (unsigned)height;
    return 1;
}

static void tile_to_2bpp(const uint8_t *pixels, unsigned image_width,
                         unsigned tile_x, unsigned tile_y,
                         uint8_t output[ICON_TILE_BYTES]) {
    unsigned out = 0;
    for (unsigned y = 0; y < 8; y++) {
        uint8_t low = 0, high = 0;
        for (unsigned x = 0; x < 8; x++) {
            uint8_t color = pixels[(size_t)(tile_y * 8u + y) * image_width +
                                   tile_x * 8u + x] & 3u;
            uint8_t mask = (uint8_t)(1u << (7u - x));
            if (color & 1u) low |= mask;
            if (color & 2u) high |= mask;
        }
        output[out++] = low;
        output[out++] = high;
    }
}

static int load_resource_image(const GbsProject *project,
                               const GbsResource *resource,
                               const char *folder, int emote_mode,
                               uint8_t **data_out, size_t *length_out,
                               int require_avatar_shape,
                               char *error, size_t error_capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        icon_error(error, error_capacity, "Could not read image resource metadata");
        return 0;
    }
    char filename[ICON_TEXT_CAP] = "";
    char plugin[ICON_TEXT_CAP] = "";
    int metadata_width = 0, metadata_height = 0;
    int valid =
        gbs_json_document_read_string(&document, "/filename", filename, sizeof(filename)) &&
        safe_component(filename) &&
        gbs_json_document_read_integer(&document, "/width", &metadata_width) &&
        gbs_json_document_read_integer(&document, "/height", &metadata_height) &&
        metadata_width > 0 && metadata_height > 0 &&
        metadata_width <= (int)ICON_MAX_DIMENSION &&
        metadata_height <= (int)ICON_MAX_DIMENSION;
    if (valid)
        (void)gbs_json_document_read_string(&document, "/plugin", plugin, sizeof(plugin));
    gbs_json_document_close(&document);
    if (!valid || (plugin[0] && !safe_component(plugin))) {
        icon_error(error, error_capacity,
                   "Avatar/emote resource has invalid dimensions, filename, or plugin path");
        return 0;
    }

    char path[ICON_PATH_CAP];
    int n = plugin[0]
        ? snprintf(path, sizeof(path), "%s/plugins/%s/%s/%s",
                   project->root, plugin, folder, filename)
        : snprintf(path, sizeof(path), "%s/assets/%s/%s",
                   project->root, folder, filename);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        icon_error(error, error_capacity, "Avatar/emote PNG path is too long");
        return 0;
    }

    uint8_t *pixels = NULL;
    unsigned width = 0, height = 0;
    if (!load_indexed_png(path, emote_mode, &pixels, &width, &height,
                          error, error_capacity)) return 0;
    if ((int)width != metadata_width || (int)height != metadata_height) {
        free(pixels);
        icon_error(error, error_capacity,
                   "Decoded PNG dimensions do not match resource metadata");
        return 0;
    }
    if ((width % 8u) != 0 || (height % 8u) != 0 ||
        (require_avatar_shape && (height != 16u || (width % 16u) != 0))) {
        free(pixels);
        icon_error(error, error_capacity,
                   require_avatar_shape
                     ? "Avatar images must be 16 pixels tall and a multiple of 16 pixels wide"
                     : "Emote images must be multiples of 8 pixels in both dimensions");
        return 0;
    }

    unsigned tiles_wide = width / 8u;
    unsigned tiles_high = height / 8u;
    size_t tile_count = (size_t)tiles_wide * tiles_high;
    if (tile_count > (AVATAR_TOTAL_LIMIT / ICON_TILE_BYTES)) {
        free(pixels);
        icon_error(error, error_capacity, "Avatar/emote PNG contains too many tiles");
        return 0;
    }
    size_t output_length = tile_count * ICON_TILE_BYTES;
    uint8_t *output = (uint8_t *)malloc(output_length ? output_length : 1u);
    if (!output) {
        free(pixels);
        icon_error(error, error_capacity, "Not enough memory to convert avatar/emote tiles");
        return 0;
    }

    size_t output_offset = 0;
    if (emote_mode) {
        /* GB Studio readFileToSpriteTilesData uses x-major, then y-major tile order. */
        for (unsigned tx = 0; tx < tiles_wide; tx++) {
            for (unsigned ty = 0; ty < tiles_high; ty++) {
                tile_to_2bpp(pixels, width, tx, ty, output + output_offset);
                output_offset += ICON_TILE_BYTES;
            }
        }
    } else {
        /* GB Studio readFileToTilesData uses row-major tile order. */
        for (unsigned ty = 0; ty < tiles_high; ty++) {
            for (unsigned tx = 0; tx < tiles_wide; tx++) {
                tile_to_2bpp(pixels, width, tx, ty, output + output_offset);
                output_offset += ICON_TILE_BYTES;
            }
        }
    }
    free(pixels);
    *data_out = output;
    *length_out = output_length;
    return 1;
}

static int write_byte_array_files(const char *build_root, const char *symbol,
                                  const char *name, const uint8_t *data,
                                  size_t length, char *error, size_t error_capacity) {
    char source_dir[ICON_PATH_CAP], include_dir[ICON_PATH_CAP];
    char source_path[ICON_PATH_CAP], source_tmp[ICON_PATH_CAP];
    char header_path[ICON_PATH_CAP], header_tmp[ICON_PATH_CAP];
    int n1 = snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root);
    int n2 = snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root);
    if (n1 < 0 || n2 < 0 || (size_t)n1 >= sizeof(source_dir) ||
        (size_t)n2 >= sizeof(include_dir) || !make_directories(source_dir) ||
        !make_directories(include_dir)) {
        icon_error(error, error_capacity, "Could not create avatar/emote generated folders");
        return 0;
    }
    int n3 = snprintf(source_path, sizeof(source_path), "%s/%s.c", source_dir, symbol);
    int n4 = snprintf(source_tmp, sizeof(source_tmp), "%s/%s.c.tmp", source_dir, symbol);
    int n5 = snprintf(header_path, sizeof(header_path), "%s/%s.h", include_dir, symbol);
    int n6 = snprintf(header_tmp, sizeof(header_tmp), "%s/%s.h.tmp", include_dir, symbol);
    if (n3 < 0 || n4 < 0 || n5 < 0 || n6 < 0 ||
        (size_t)n3 >= sizeof(source_path) || (size_t)n4 >= sizeof(source_tmp) ||
        (size_t)n5 >= sizeof(header_path) || (size_t)n6 >= sizeof(header_tmp)) {
        icon_error(error, error_capacity, "Avatar/emote generated output path is too long");
        return 0;
    }

    FILE *source = fopen(source_tmp, "wb");
    if (!source) {
        icon_error(error, error_capacity, "Could not create avatar/emote C source");
        return 0;
    }
    int ok = fprintf(source,
                     "#pragma bank 255\n\n// %s: %s\n\n"
                     "#include \"gbs_types.h\"\n\n"
                     "BANKREF(%s)\n"
                     "const unsigned char %s[] = {\n",
                     name, symbol, symbol, symbol) >= 0;
    for (size_t i = 0; ok && i < length; i++) {
        if (fprintf(source, "    0x%02X%s", data[i],
                    i + 1 == length ? "" : ",") < 0) ok = 0;
        if (ok && ((i + 1) % 16u == 0u || i + 1 == length)) {
            if (fputc('\n', source) == EOF) ok = 0;
        } else if (ok && fputc(' ', source) == EOF) {
            ok = 0;
        }
    }
    if (ok && fputs("};\n", source) < 0) ok = 0;
    if (fclose(source) != 0) ok = 0;
    if (!ok) {
        remove(source_tmp);
        icon_error(error, error_capacity, "Could not finish avatar/emote C source");
        return 0;
    }

    char guard[ICON_TEXT_CAP];
    size_t symbol_length = strlen(symbol);
    if (symbol_length + 3 >= sizeof(guard)) {
        remove(source_tmp);
        icon_error(error, error_capacity, "Avatar/emote symbol is too long");
        return 0;
    }
    for (size_t i = 0; i < symbol_length; i++)
        guard[i] = (char)toupper((unsigned char)symbol[i]);
    guard[symbol_length] = '\0';
    strcat(guard, "_H");

    FILE *header = fopen(header_tmp, "wb");
    if (!header) {
        remove(source_tmp);
        icon_error(error, error_capacity, "Could not create avatar/emote header");
        return 0;
    }
    if (fprintf(header,
                "#ifndef %s\n#define %s\n\n"
                "#include \"gbs_types.h\"\n\n"
                "BANKREF_EXTERN(%s)\n"
                "extern const unsigned char %s[];\n\n"
                "#endif\n",
                guard, guard, symbol, symbol) < 0) ok = 0;
    if (fclose(header) != 0) ok = 0;
    if (!ok) {
        remove(source_tmp);
        remove(header_tmp);
        icon_error(error, error_capacity, "Could not finish avatar/emote header");
        return 0;
    }
    if (rename(source_tmp, source_path) != 0 ||
        rename(header_tmp, header_path) != 0) {
        remove(source_tmp);
        remove(header_tmp);
        icon_error(error, error_capacity, "Could not install avatar/emote output files");
        return 0;
    }
    return 1;
}

static int write_avatar_font(const char *build_root, unsigned index,
                             GbsAvatarData *avatars, size_t count,
                             char *error, size_t error_capacity) {
    char symbol[48];
    if (snprintf(symbol, sizeof(symbol), "avatar_font_%u", index) >= (int)sizeof(symbol)) {
        icon_error(error, error_capacity, "Avatar font symbol is too long");
        return 0;
    }
    char source_dir[ICON_PATH_CAP], include_dir[ICON_PATH_CAP];
    char source_path[ICON_PATH_CAP], source_tmp[ICON_PATH_CAP];
    char header_path[ICON_PATH_CAP], header_tmp[ICON_PATH_CAP];
    int n1 = snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root);
    int n2 = snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root);
    if (n1 < 0 || n2 < 0 || (size_t)n1 >= sizeof(source_dir) ||
        (size_t)n2 >= sizeof(include_dir) || !make_directories(source_dir) ||
        !make_directories(include_dir)) {
        icon_error(error, error_capacity, "Could not create avatar-font generated folders");
        return 0;
    }
    int n3 = snprintf(source_path, sizeof(source_path), "%s/%s.c", source_dir, symbol);
    int n4 = snprintf(source_tmp, sizeof(source_tmp), "%s/%s.c.tmp", source_dir, symbol);
    int n5 = snprintf(header_path, sizeof(header_path), "%s/%s.h", include_dir, symbol);
    int n6 = snprintf(header_tmp, sizeof(header_tmp), "%s/%s.h.tmp", include_dir, symbol);
    if (n3 < 0 || n4 < 0 || n5 < 0 || n6 < 0 ||
        (size_t)n3 >= sizeof(source_path) || (size_t)n4 >= sizeof(source_tmp) ||
        (size_t)n5 >= sizeof(header_path) || (size_t)n6 >= sizeof(header_tmp)) {
        icon_error(error, error_capacity, "Avatar-font generated output path is too long");
        return 0;
    }

    size_t total_bytes = 0;
    for (size_t i = 0; i < count; i++) {
        if (avatars[i].length > AVATAR_TOTAL_LIMIT - total_bytes) {
            icon_error(error, error_capacity, "Avatar font exceeds the 2 MiB output limit");
            return 0;
        }
        total_bytes += avatars[i].length;
    }
    if (count > AVATAR_GROUP_SIZE) {
        icon_error(error, error_capacity, "Avatar font group exceeds GB Studio's 16-avatar limit");
        return 0;
    }

    FILE *source = fopen(source_tmp, "wb");
    if (!source) {
        icon_error(error, error_capacity, "Could not create avatar-font C source");
        return 0;
    }
    int ok = fprintf(source,
        "#pragma bank 255\n\n// Avatar Font %u\n\n"
        "#include \"gbs_types.h\"\n\n"
        "static const UBYTE %s_table[] = {\n",
        index, symbol) >= 0;
    for (size_t i = 0; ok && i < count * 4u; i++) {
        if (fprintf(source, "    0x%02X%s", (unsigned)i,
                    i + 1 == count * 4u ? "" : ",") < 0) ok = 0;
        if (ok && ((i + 1) % 16u == 0u || i + 1 == count * 4u)) {
            if (fputc('\n', source) == EOF) ok = 0;
        } else if (ok && fputc(' ', source) == EOF) ok = 0;
    }
    if (ok && fprintf(source, "};\n\nstatic const UBYTE %s_bitmaps[] = {\n", symbol) < 0)
        ok = 0;
    size_t written = 0;
    for (size_t a = 0; ok && a < count; a++) {
        for (size_t i = 0; ok && i < avatars[a].length; i++) {
            if (fprintf(source, "    0x%02X%s", avatars[a].data[i],
                        (written + 1 == total_bytes) ? "" : ",") < 0) ok = 0;
            written++;
            if (ok && (written % 16u == 0u || written == total_bytes)) {
                if (fputc('\n', source) == EOF) ok = 0;
            } else if (ok && fputc(' ', source) == EOF) ok = 0;
        }
    }
    if (ok && fprintf(source,
        "};\n\nBANKREF(%s)\n"
        "const font_desc_t %s = {\n"
        "    FONT_RECODE,\n"
        "    0x3F,\n"
        "    %s_table,\n"
        "    NULL,\n"
        "    %s_bitmaps\n"
        "};\n",
        symbol, symbol, symbol, symbol) < 0) ok = 0;
    if (fclose(source) != 0) ok = 0;
    if (!ok) {
        remove(source_tmp);
        icon_error(error, error_capacity, "Could not finish avatar-font C source");
        return 0;
    }

    FILE *header = fopen(header_tmp, "wb");
    if (!header) {
        remove(source_tmp);
        icon_error(error, error_capacity, "Could not create avatar-font header");
        return 0;
    }
    if (fprintf(header,
        "#ifndef %s_H\n#define %s_H\n\n"
        "#include \"gbs_types.h\"\n\n"
        "BANKREF_EXTERN(%s)\n"
        "extern const unsigned char %s[];\n\n"
        "#endif\n",
        symbol, symbol, symbol, symbol) < 0) ok = 0;
    if (fclose(header) != 0) ok = 0;
    if (!ok || rename(source_tmp, source_path) != 0 ||
        rename(header_tmp, header_path) != 0) {
        remove(source_tmp);
        remove(header_tmp);
        icon_error(error, error_capacity, "Could not install avatar-font generated files");
        return 0;
    }
    return 1;
}

int gbs_compile_project_emotes(const char *project_root,
                               const char *build_root,
                               GbsNativeCompileReport *report,
                               char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        icon_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->emotes_total = report->emotes_compiled = report->emotes_failed = 0;
    if (error && error_capacity) error[0] = '\0';
    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        icon_error(error, error_capacity, "Not enough memory for project emote compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        icon_error(error, error_capacity, "Could not open the complete GB Studio project resource index");
        return 0;
    }
    report->emotes_total = gbs_project_count_type(project, "emote");
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "emote") != 0) continue;
        GbsJsonDocument doc;
        if (!gbs_json_document_open(&doc, resource->path)) {
            report->emotes_failed++;
            free(project);
            icon_error(error, error_capacity, "Could not read emote metadata");
            return 0;
        }
        char symbol[ICON_TEXT_CAP] = "";
        int valid = gbs_json_document_read_string(
            &doc, "/symbol", symbol, sizeof(symbol)) && safe_symbol(symbol);
        gbs_json_document_close(&doc);
        if (!valid) {
            report->emotes_failed++;
            free(project);
            icon_error(error, error_capacity, "Emote resource has an invalid symbol");
            return 0;
        }
        uint8_t *data = NULL;
        size_t length = 0;
        if (!load_resource_image(project, resource, "emotes", 1,
                                 &data, &length, 0, error, error_capacity)) {
            report->emotes_failed++;
            free(project);
            return 0;
        }
        int ok = write_byte_array_files(build_root, symbol, "Emote",
                                        data, length, error, error_capacity);
        free(data);
        if (!ok) {
            report->emotes_failed++;
            free(project);
            return 0;
        }
        report->emotes_compiled++;
    }
    int complete = report->emotes_compiled == report->emotes_total;
    free(project);
    if (!complete) {
        icon_error(error, error_capacity, "Emote compile count does not match indexed resources");
        return 0;
    }
    icon_error(error, error_capacity, "");
    return 1;
}

int gbs_compile_project_avatars(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        icon_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->avatars_total = report->avatars_compiled = report->avatars_failed = 0;
    if (error && error_capacity) error[0] = '\0';
    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        icon_error(error, error_capacity, "Not enough memory for project avatar compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        icon_error(error, error_capacity, "Could not open the complete GB Studio project resource index");
        return 0;
    }
    report->avatars_total = gbs_project_count_type(project, "avatar");
    GbsAvatarData *avatars = report->avatars_total
        ? (GbsAvatarData *)calloc(report->avatars_total, sizeof(GbsAvatarData)) : NULL;
    if (report->avatars_total && !avatars) {
        free(project);
        icon_error(error, error_capacity, "Not enough memory to index project avatars");
        return 0;
    }

    size_t avatar_index = 0, total_bytes = 0;
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "avatar") != 0) continue;
        if (!load_resource_image(project, resource, "avatars", 0,
                                 &avatars[avatar_index].data,
                                 &avatars[avatar_index].length, 1,
                                 error, error_capacity)) {
            report->avatars_failed++;
            goto avatar_fail;
        }
        if (avatars[avatar_index].length > AVATAR_TOTAL_LIMIT - total_bytes) {
            report->avatars_failed++;
            icon_error(error, error_capacity, "Project avatar data exceeds the 2 MiB compiler limit");
            goto avatar_fail;
        }
        total_bytes += avatars[avatar_index].length;
        snprintf(avatars[avatar_index].id, sizeof(avatars[avatar_index].id),
                 "%s", resource->id);
        avatar_index++;
        report->avatars_compiled++;
    }

    for (size_t first = 0, group = 0; first < avatar_index;
         first += AVATAR_GROUP_SIZE, group++) {
        size_t count = avatar_index - first;
        if (count > AVATAR_GROUP_SIZE) count = AVATAR_GROUP_SIZE;
        if (!write_avatar_font(build_root, (unsigned)group,
                               avatars + first, count, error, error_capacity))
            goto avatar_fail;
    }

    for (size_t i = 0; i < avatar_index; i++) free(avatars[i].data);
    free(avatars);
    free(project);
    icon_error(error, error_capacity, "");
    return report->avatars_compiled == report->avatars_total;

avatar_fail:
    for (size_t i = 0; i < report->avatars_total; i++) free(avatars[i].data);
    free(avatars);
    free(project);
    report->avatars_failed = report->avatars_failed ? report->avatars_failed : 1;
    return 0;
}

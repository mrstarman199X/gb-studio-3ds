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

#define FONT_PATH_CAP 1024
#define FONT_TEXT_CAP 128
#define FONT_FILE_LIMIT (8u * 1024u * 1024u)
#define FONT_MAX_DIMENSION 1024u
#define FONT_TRANSPARENT 255u
#define FONT_MAX_GLYPHS 16384u

typedef struct {
    uint8_t width;
    uint8_t pixels[64];
} GbsFontGlyph;

typedef struct {
    uint32_t hash;
    uint16_t index_plus_one;
} GbsFontHashEntry;

static void font_error(char *out, size_t cap, const char *message) {
    if (out && cap) snprintf(out, cap, "%s", message ? message : "Font compiler error");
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
    char buffer[FONT_PATH_CAP];
    size_t n = strlen(path);
    if (!n || n >= sizeof(buffer)) return 0;
    memcpy(buffer, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (buffer[i] == '/') {
            buffer[i] = '\0';
            if (mkdir(buffer, 0777) != 0 && errno != EEXIST) return 0;
            buffer[i] = '/';
        }
    }
    if (mkdir(buffer, 0777) != 0 && errno != EEXIST) return 0;
    return 1;
}

static int load_font_png(const char *path, uint8_t **pixels_out,
                         unsigned *width_out, unsigned *height_out,
                         char *error, size_t error_capacity) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        font_error(error, error_capacity, "Could not open font PNG");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        font_error(error, error_capacity, "Could not seek font PNG");
        return 0;
    }
    long file_length = ftell(file);
    if (file_length < 8 || (unsigned long)file_length > FONT_FILE_LIMIT ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        font_error(error, error_capacity, "Font PNG is empty or exceeds the 8 MiB input limit");
        return 0;
    }

    stbi_uc *encoded = (stbi_uc *)malloc((size_t)file_length);
    if (!encoded) {
        fclose(file);
        font_error(error, error_capacity, "Not enough memory to read font PNG");
        return 0;
    }
    size_t bytes_read = fread(encoded, 1, (size_t)file_length, file);
    int io_ok = bytes_read == (size_t)file_length && !ferror(file);
    fclose(file);
    if (!io_ok || file_length > INT32_MAX) {
        free(encoded);
        font_error(error, error_capacity, "Could not read complete font PNG");
        return 0;
    }

    int width = 0, height = 0, source_channels = 0;
    stbi_uc *rgba = stbi_load_from_memory(encoded, (int)file_length,
                                           &width, &height, &source_channels, 4);
    free(encoded);
    (void)source_channels;
    if (!rgba || width <= 0 || height <= 0 ||
        (unsigned)width > FONT_MAX_DIMENSION ||
        (unsigned)height > FONT_MAX_DIMENSION) {
        if (rgba) stbi_image_free(rgba);
        font_error(error, error_capacity,
                   "Font PNG must decode to dimensions from 1 to 1024 pixels");
        return 0;
    }

    size_t pixel_count = (size_t)width * (size_t)height;
    uint8_t *pixels = (uint8_t *)malloc(pixel_count);
    if (!pixels) {
        stbi_image_free(rgba);
        font_error(error, error_capacity, "Not enough memory to index font PNG");
        return 0;
    }

    /* Match GB Studio's fontDataIndexFn, including its green/white transparency key. */
    for (size_t i = 0; i < pixel_count; i++) {
        unsigned red = rgba[i * 4];
        unsigned green = rgba[i * 4 + 1];
        unsigned blue = rgba[i * 4 + 2];
        if (green > 249 || (red > 249 && blue > 249)) pixels[i] = FONT_TRANSPARENT;
        else if (green < 65) pixels[i] = 3;       /* Dark */
        else if (green < 130) pixels[i] = 2;      /* Mid */
        else if (green < 205) pixels[i] = 1;      /* Light */
        else pixels[i] = 0;                       /* White */
    }
    stbi_image_free(rgba);
    *pixels_out = pixels;
    *width_out = (unsigned)width;
    *height_out = (unsigned)height;
    return 1;
}

static void build_glyph(const uint8_t *image, unsigned image_width,
                        unsigned tile_x, unsigned tile_y,
                        GbsFontGlyph *glyph, int *is_one_bit) {
    unsigned min_x = 8, max_x = 0;
    int found = 0;
    for (unsigned y = 0; y < 8; y++) {
        for (unsigned x = 0; x < 8; x++) {
            uint8_t value = image[(size_t)(tile_y * 8 + y) * image_width +
                                  tile_x * 8 + x];
            if (value != FONT_TRANSPARENT) {
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                found = 1;
                if (value == 1 || value == 2) *is_one_bit = 0;
            }
        }
    }

    unsigned trimmed_width = found ? max_x - min_x + 1 : 0;
    glyph->width = (uint8_t)trimmed_width;
    memset(glyph->pixels, FONT_TRANSPARENT, sizeof(glyph->pixels));
    if (found) {
        for (unsigned y = 0; y < 8; y++) {
            for (unsigned x = 0; x < trimmed_width; x++) {
                glyph->pixels[y * 8 + x] =
                    image[(size_t)(tile_y * 8 + y) * image_width +
                          tile_x * 8 + min_x + x];
            }
        }
    }
}

static uint32_t font_glyph_hash(const GbsFontGlyph *glyph) {
    uint32_t hash = 2166136261u;
    hash ^= glyph->width;
    hash *= 16777619u;
    for (size_t i = 0; i < sizeof(glyph->pixels); i++) {
        hash ^= glyph->pixels[i];
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

static int glyph_equal(const GbsFontGlyph *a, const GbsFontGlyph *b) {
    return a->width == b->width &&
           memcmp(a->pixels, b->pixels, sizeof(a->pixels)) == 0;
}

static int append_pointer_segment(char *out, size_t capacity,
                                  const char *base, const char *segment) {
    size_t used = strlen(base);
    if (used + 1 >= capacity) return 0;
    memcpy(out, base, used);
    out[used++] = '/';
    for (size_t i = 0; segment[i]; i++) {
        if (segment[i] == '~' || segment[i] == '/') {
            if (used + 2 >= capacity) return 0;
            out[used++] = '~';
            out[used++] = segment[i] == '~' ? '0' : '1';
        } else {
            if (used + 1 >= capacity) return 0;
            out[used++] = segment[i];
        }
    }
    out[used] = '\0';
    return 1;
}

static unsigned first_utf8_codepoint(const char *value) {
    const unsigned char *p = (const unsigned char *)value;
    if (!p[0]) return 0xFFFFFFFFu;
    if (p[0] < 0x80) return p[0];
    if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80)
        return ((unsigned)(p[0] & 0x1F) << 6) | (unsigned)(p[1] & 0x3F);
    if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 &&
        (p[2] & 0xC0) == 0x80)
        return ((unsigned)(p[0] & 0x0F) << 12) |
               ((unsigned)(p[1] & 0x3F) << 6) | (unsigned)(p[2] & 0x3F);
    if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
        (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80)
        return ((unsigned)(p[0] & 0x07) << 18) |
               ((unsigned)(p[1] & 0x3F) << 12) |
               ((unsigned)(p[2] & 0x3F) << 6) | (unsigned)(p[3] & 0x3F);
    return 0xFFFFFFFFu;
}

static void apply_font_table_overrides(const char *metadata_path,
                                       uint8_t **table_io, size_t *table_length_io,
                                       char *error, size_t error_capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, metadata_path)) return;
    GbsJsonValueType table_type =
        gbs_json_document_value_type(&document, "/table");
    size_t count = 0;
    if (table_type == GBS_JSON_OBJECT) {
        if (!gbs_json_document_object_length(&document, "/table", &count)) {
            gbs_json_document_close(&document);
            return;
        }
    } else if (table_type == GBS_JSON_ARRAY) {
        if (!gbs_json_document_array_length(&document, "/table", &count)) {
            gbs_json_document_close(&document);
            return;
        }
    } else {
        gbs_json_document_close(&document);
        return;
    }

    typedef struct { unsigned index; int value; } FontOverride;
    FontOverride *overrides = count
        ? (FontOverride *)malloc(count * sizeof(FontOverride)) : NULL;
    if (count && !overrides) {
        gbs_json_document_close(&document);
        font_error(error, error_capacity, "Not enough memory to read font character overrides");
        return;
    }

    size_t used = 0;
    unsigned max_index = 0;
    for (size_t i = 0; i < count; i++) {
        char key[32], pointer[256];
        int value = 0;
        if (table_type == GBS_JSON_OBJECT) {
            if (!gbs_json_document_object_read_key(
                    &document, "/table", i, key, sizeof(key))) continue;
        } else {
            int key_length = snprintf(key, sizeof(key), "%lu", (unsigned long)i);
            if (key_length < 0 || (size_t)key_length >= sizeof(key)) continue;
        }
        unsigned character = first_utf8_codepoint(key);
        if (character >= 256u) continue;
        if (!append_pointer_segment(pointer, sizeof(pointer), "/table", key) ||
            !gbs_json_document_read_integer(&document, pointer, &value) ||
            value < 0 || value > 255) {
            continue;
        }
        overrides[used].index = character;
        overrides[used].value = value;
        if (character > max_index) max_index = character;
        used++;
    }
    gbs_json_document_close(&document);

    if (used) {
        size_t required = (size_t)max_index + 1;
        if (required > *table_length_io) {
            uint8_t *grown = (uint8_t *)realloc(*table_io, required);
            if (!grown) {
                free(overrides);
                font_error(error, error_capacity, "Not enough memory to expand font character table");
                return;
            }
            memset(grown + *table_length_io, 0, required - *table_length_io);
            *table_io = grown;
            *table_length_io = required;
        }
        for (size_t i = 0; i < used; i++)
            (*table_io)[overrides[i].index] = (uint8_t)overrides[i].value;
    }
    free(overrides);
}

static int write_hex_array(FILE *file, const char *symbol,
                           const uint8_t *values, size_t count) {
    if (fprintf(file, "static const UBYTE %s[] = {\n", symbol) < 0) return 0;
    for (size_t i = 0; i < count; i++) {
        if (fprintf(file, "    0x%02X%s", values[i],
                    (i + 1 == count) ? "" : ",") < 0) return 0;
        if ((i + 1) % 16 == 0 || i + 1 == count) {
            if (fputc('\n', file) == EOF) return 0;
        } else if (fputc(' ', file) == EOF) return 0;
    }
    return fputs("};\n\n", file) >= 0;
}

static int write_width_array(FILE *file, const char *symbol,
                             const GbsFontGlyph *glyphs, size_t count) {
    if (fprintf(file, "static const UBYTE %s[] = {\n", symbol) < 0) return 0;
    for (size_t i = 0; i < count; i++) {
        if (fprintf(file, "    %u%s", glyphs[i].width,
                    (i + 1 == count) ? "" : ",") < 0) return 0;
        if ((i + 1) % 16 == 0 || i + 1 == count) {
            if (fputc('\n', file) == EOF) return 0;
        } else if (fputc(' ', file) == EOF) return 0;
    }
    return fputs("};\n\n", file) >= 0;
}

static int write_font_outputs(const char *build_root, const char *symbol,
                              const uint8_t *table, size_t table_length,
                              const GbsFontGlyph *glyphs, size_t glyph_count,
                              int variable_width, int one_bit,
                              char *error, size_t error_capacity) {
    char source_dir[FONT_PATH_CAP], include_dir[FONT_PATH_CAP];
    char source_path[FONT_PATH_CAP], source_tmp[FONT_PATH_CAP];
    char header_path[FONT_PATH_CAP], header_tmp[FONT_PATH_CAP];
    int n1 = snprintf(source_dir, sizeof(source_dir), "%s/src/data", build_root);
    int n2 = snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root);
    if (n1 < 0 || n2 < 0 || (size_t)n1 >= sizeof(source_dir) ||
        (size_t)n2 >= sizeof(include_dir) || !make_directories(source_dir) ||
        !make_directories(include_dir)) {
        font_error(error, error_capacity, "Could not create generated font output folders");
        return 0;
    }
    int n3 = snprintf(source_path, sizeof(source_path), "%s/%s.c", source_dir, symbol);
    int n4 = snprintf(source_tmp, sizeof(source_tmp), "%s/%s.c.tmp", source_dir, symbol);
    int n5 = snprintf(header_path, sizeof(header_path), "%s/%s.h", include_dir, symbol);
    int n6 = snprintf(header_tmp, sizeof(header_tmp), "%s/%s.h.tmp", include_dir, symbol);
    if (n3 < 0 || n4 < 0 || n5 < 0 || n6 < 0 ||
        (size_t)n3 >= sizeof(source_path) || (size_t)n4 >= sizeof(source_tmp) ||
        (size_t)n5 >= sizeof(header_path) || (size_t)n6 >= sizeof(header_tmp)) {
        font_error(error, error_capacity, "Generated font output path is too long");
        return 0;
    }

    char table_symbol[FONT_TEXT_CAP], widths_symbol[FONT_TEXT_CAP];
    char bitmap_symbol[FONT_TEXT_CAP];
    if (snprintf(table_symbol, sizeof(table_symbol), "%s_table", symbol) >= (int)sizeof(table_symbol) ||
        snprintf(widths_symbol, sizeof(widths_symbol), "%s_widths", symbol) >= (int)sizeof(widths_symbol) ||
        snprintf(bitmap_symbol, sizeof(bitmap_symbol), "%s_bitmaps", symbol) >= (int)sizeof(bitmap_symbol)) {
        font_error(error, error_capacity, "Font symbol is too long");
        return 0;
    }

    FILE *source = fopen(source_tmp, "wb");
    if (!source) {
        font_error(error, error_capacity, "Could not create generated font C source");
        return 0;
    }
    int ok = fputs("#pragma bank 255\n\n// Font resource\n\n#include \"gbs_types.h\"\n\n", source) >= 0;
    if (ok) ok = write_hex_array(source, table_symbol, table, table_length);
    if (ok && variable_width)
        ok = write_width_array(source, widths_symbol, glyphs, glyph_count);

    size_t bitmap_bytes = glyph_count * 16u;
    uint8_t *bitmap_data = (uint8_t *)malloc(bitmap_bytes ? bitmap_bytes : 1u);
    if (!bitmap_data) ok = 0;
    if (ok) {
        for (size_t i = 0; i < glyph_count; i++) {
            for (unsigned y = 0; y < 8; y++) {
                uint8_t low = 0, high = 0;
                for (unsigned x = 0; x < 8; x++) {
                    uint8_t color = glyphs[i].pixels[y * 8 + x] & 3u;
                    uint8_t mask = (uint8_t)(1u << (7u - x));
                    if (color & 1u) low |= mask;
                    if (color & 2u) high |= mask;
                }
                bitmap_data[i * 16u + y * 2u] = low;
                bitmap_data[i * 16u + y * 2u + 1u] = high;
            }
        }
        ok = write_hex_array(source, bitmap_symbol, bitmap_data, bitmap_bytes);
    }
    free(bitmap_data);

    if (ok) {
            if (fprintf(source,
                    "BANKREF(%s)\n"
                    "const font_desc_t %s = {\n"
                    "    %s,\n"
                    "    %s,\n"
                    "    %s,\n"
                    "    %s,\n"
                    "    %s\n"
                    "};\n",
                    symbol, symbol,
                    variable_width && one_bit ? "FONT_RECODE | FONT_VWF | FONT_VWF_1BIT" :
                    variable_width ? "FONT_RECODE | FONT_VWF" : "FONT_RECODE",
                    table_length <= 128u ? "FONT_RECODE_SIZE_7BIT" : "0xFF",
                    table_symbol,
                    variable_width ? widths_symbol : "NULL",
                    bitmap_symbol) < 0) ok = 0;
    }
    if (fclose(source) != 0) ok = 0;
    if (!ok) {
        remove(source_tmp);
        font_error(error, error_capacity, "Could not finish generated font C source");
        return 0;
    }

    char guard[FONT_TEXT_CAP];
    size_t symbol_length = strlen(symbol);
    if (symbol_length + 3 >= sizeof(guard)) {
        remove(source_tmp);
        font_error(error, error_capacity, "Font symbol is too long for its include guard");
        return 0;
    }
    for (size_t i = 0; i < symbol_length; i++)
        guard[i] = (char)toupper((unsigned char)symbol[i]);
    guard[symbol_length] = '\0';
    strcat(guard, "_H");

    FILE *header = fopen(header_tmp, "wb");
    if (!header) {
        remove(source_tmp);
        font_error(error, error_capacity, "Could not create generated font header");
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
        font_error(error, error_capacity, "Could not finish generated font header");
        return 0;
    }
    if (rename(source_tmp, source_path) != 0 ||
        rename(header_tmp, header_path) != 0) {
        remove(source_tmp);
        remove(header_tmp);
        font_error(error, error_capacity, "Could not install generated font files");
        return 0;
    }
    return 1;
}

static int compile_one_font(const GbsProject *project,
                            const GbsResource *resource,
                            const char *build_root,
                            char *error, size_t error_capacity) {
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        font_error(error, error_capacity, "Could not read font resource JSON");
        return 0;
    }
    char symbol[FONT_TEXT_CAP] = "";
    char filename[FONT_TEXT_CAP] = "";
    char plugin[FONT_TEXT_CAP] = "";
    int valid =
        gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) &&
        gbs_json_document_read_string(&document, "/filename", filename, sizeof(filename)) &&
        safe_symbol(symbol) && safe_component(filename);
    if (valid)
        (void)gbs_json_document_read_string(&document, "/plugin", plugin, sizeof(plugin));
    gbs_json_document_close(&document);
    if (!valid || (plugin[0] && !safe_component(plugin))) {
        font_error(error, error_capacity, "Font resource has an invalid symbol, filename, or plugin path");
        return 0;
    }

    char image_path[FONT_PATH_CAP];
    int n = plugin[0]
        ? snprintf(image_path, sizeof(image_path), "%s/plugins/%s/fonts/%s",
                   project->root, plugin, filename)
        : snprintf(image_path, sizeof(image_path), "%s/assets/fonts/%s",
                   project->root, filename);
    if (n < 0 || (size_t)n >= sizeof(image_path)) {
        font_error(error, error_capacity, "Font PNG path is too long");
        return 0;
    }

    uint8_t *pixels = NULL;
    unsigned image_width = 0, image_height = 0;
    if (!load_font_png(image_path, &pixels, &image_width, &image_height,
                       error, error_capacity)) return 0;
    unsigned tiles_wide = image_width / 8u;
    unsigned tiles_high = image_height / 8u;
    if (!tiles_wide || !tiles_high) {
        free(pixels);
        font_error(error, error_capacity, "Font image must contain at least one complete 8x8 glyph tile");
        return 0;
    }
    size_t char_count = (size_t)tiles_wide * tiles_high;
    if (char_count > FONT_MAX_GLYPHS) {
        free(pixels);
        font_error(error, error_capacity, "Font image exceeds the 16,384 glyph import limit");
        return 0;
    }

    GbsFontGlyph *unique = (GbsFontGlyph *)calloc(char_count, sizeof(GbsFontGlyph));
    uint8_t *table = (uint8_t *)calloc(char_count + 32u, 1);
    if (!unique || !table) {
        free(unique); free(table); free(pixels);
        font_error(error, error_capacity, "Not enough memory to compile font glyphs");
        return 0;
    }

    size_t unique_count = 0;
    size_t table_prefix = tiles_high < 16u ? 32u : 0u;
    size_t hash_capacity = 1;
    while (hash_capacity < char_count * 2u) hash_capacity <<= 1;
    GbsFontHashEntry *lookup =
        (GbsFontHashEntry *)calloc(hash_capacity, sizeof(GbsFontHashEntry));
    if (!lookup) {
        free(unique); free(table); free(pixels);
        font_error(error, error_capacity, "Not enough memory to deduplicate font glyphs");
        return 0;
    }
    size_t hash_mask = hash_capacity - 1u;
    int variable_width = 0;
    int one_bit = 1;
    for (size_t p = 0; p < (size_t)image_width * image_height; p++) {
        if (pixels[p] == 1 || pixels[p] == 2) {
            one_bit = 0;
            break;
        }
    }
    for (unsigned ty = 0; ty < tiles_high; ty++) {
        for (unsigned tx = 0; tx < tiles_wide; tx++) {
            GbsFontGlyph glyph;
            memset(&glyph, 0, sizeof(glyph));
            build_glyph(pixels, image_width, tx, ty, &glyph, &one_bit);
            if (glyph.width < 8u) variable_width = 1;
            uint32_t hash = font_glyph_hash(&glyph);
            size_t slot = ((size_t)(hash * 2654435761u)) & hash_mask;
            size_t found = unique_count;
            while (lookup[slot].index_plus_one) {
                size_t candidate = (size_t)lookup[slot].index_plus_one - 1u;
                if (lookup[slot].hash == hash &&
                    glyph_equal(&glyph, &unique[candidate])) {
                    found = candidate;
                    break;
                }
                slot = (slot + 1u) & hash_mask;
            }
            if (found == unique_count) {
                if (unique_count >= 256u) {
                    free(lookup); free(unique); free(table); free(pixels);
                    font_error(error, error_capacity,
                               "Font contains more than 256 unique glyphs; GBVM font lookup entries are one byte");
                    return 0;
                }
                unique[unique_count] = glyph;
                lookup[slot].hash = hash;
                lookup[slot].index_plus_one = (uint16_t)(unique_count + 1u);
                unique_count++;
            }
            table[table_prefix + (size_t)ty * tiles_wide + tx] = (uint8_t)found;
        }
    }
    free(lookup);
    free(pixels);

    char metadata_path[FONT_PATH_CAP];
    size_t image_path_length = strlen(image_path);
    int metadata_ok = 0;
    if (image_path_length >= 4 &&
        strcasecmp(image_path + image_path_length - 4, ".png") == 0) {
        int m = snprintf(metadata_path, sizeof(metadata_path), "%.*s.json",
                         (int)(image_path_length - 4), image_path);
        if (m >= 0 && (size_t)m < sizeof(metadata_path)) {
            GbsJsonDocument metadata;
            if (gbs_json_document_open(&metadata, metadata_path)) {
                gbs_json_document_close(&metadata);
                metadata_ok = 1;
            }
        }
    }
    size_t table_length = table_prefix + char_count;
    if (metadata_ok) {
        /* Companion JSON's table object maps characters to compiler glyph indexes. */
        apply_font_table_overrides(metadata_path, &table, &table_length,
                                   error, error_capacity);
        if (error && error_capacity && error[0]) {
            free(unique); free(table);
            return 0;
        }
    }

    int output_ok = write_font_outputs(build_root, symbol, table, table_length,
                                       unique, unique_count, variable_width,
                                       one_bit, error, error_capacity);
    free(unique);
    free(table);
    return output_ok;
}

int gbs_compile_project_fonts(const char *project_root,
                              const char *build_root,
                              GbsNativeCompileReport *report,
                              char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        font_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->fonts_total = 0;
    report->fonts_compiled = 0;
    report->fonts_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        font_error(error, error_capacity, "Not enough memory for project font compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        font_error(error, error_capacity, "Could not open the complete GB Studio project resource index");
        return 0;
    }

    report->fonts_total = gbs_project_count_type(project, "font");
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "font") != 0) continue;
        if (!compile_one_font(project, resource, build_root, error, error_capacity)) {
            report->fonts_failed++;
            free(project);
            return 0;
        }
        report->fonts_compiled++;
    }

    int complete = report->fonts_compiled == report->fonts_total;
    free(project);
    if (!complete) {
        font_error(error, error_capacity, "Font compile count does not match indexed font resources");
        return 0;
    }
    font_error(error, error_capacity, "");
    return 1;
}

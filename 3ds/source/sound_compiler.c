#include "native_compiler.h"
#include "project_model.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SOUND_PATH_CAP 1024
#define SOUND_TEXT_CAP 128
#define SOUND_WAV_LIMIT (4u * 1024u * 1024u)
#define SOUND_MAX_OUTPUT_SAMPLES (2u * 1024u * 1024u)

typedef struct {
    const uint8_t *data;
    size_t data_length;
    size_t frame_count;
    unsigned channels;
    unsigned sample_rate;
    unsigned bits_per_sample;
    unsigned block_align;
} GbsWavView;

static void sound_error(char *out, size_t cap, const char *message) {
    if (out && cap) snprintf(out, cap, "%s", message ? message : "Sound compiler error");
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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
    char buffer[SOUND_PATH_CAP];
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

static int load_wav(const char *path, uint8_t **bytes_out, size_t *length_out,
                    GbsWavView *view, char *error, size_t error_capacity) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        sound_error(error, error_capacity, "Could not open WAV sound asset");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        sound_error(error, error_capacity, "Could not seek WAV sound asset");
        return 0;
    }
    long file_length = ftell(file);
    if (file_length < 44 || (unsigned long)file_length > SOUND_WAV_LIMIT ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        sound_error(error, error_capacity, "WAV must be a valid file no larger than 4 MiB");
        return 0;
    }

    size_t length = (size_t)file_length;
    uint8_t *bytes = (uint8_t *)malloc(length);
    if (!bytes) {
        fclose(file);
        sound_error(error, error_capacity, "Not enough memory to decode WAV sound asset");
        return 0;
    }
    size_t read_count = fread(bytes, 1, length, file);
    int io_ok = read_count == length && !ferror(file);
    fclose(file);
    uint32_t riff_payload_length = read_le32(bytes + 4);
    if (!io_ok || memcmp(bytes, "RIFF", 4) != 0 ||
        memcmp(bytes + 8, "WAVE", 4) != 0 ||
        riff_payload_length < 4 || riff_payload_length > length - 8) {
        free(bytes);
        sound_error(error, error_capacity, "Sound asset is not a complete RIFF/WAVE file");
        return 0;
    }
    size_t riff_end = (size_t)riff_payload_length + 8u;

    uint16_t format = 0, channels = 0, bits = 0, block_align = 0;
    uint32_t sample_rate = 0;
    const uint8_t *sample_data = NULL;
    size_t sample_bytes = 0;
    size_t offset = 12;
    while (offset + 8 <= riff_end) {
        const uint8_t *chunk = bytes + offset;
        uint32_t chunk_length = read_le32(chunk + 4);
        size_t payload = offset + 8;
        if ((size_t)chunk_length > riff_end - payload) break;
        if (memcmp(chunk, "fmt ", 4) == 0 && chunk_length >= 16) {
            format = read_le16(bytes + payload);
            channels = read_le16(bytes + payload + 2);
            sample_rate = read_le32(bytes + payload + 4);
            block_align = read_le16(bytes + payload + 12);
            bits = read_le16(bytes + payload + 14);
        } else if (memcmp(chunk, "data", 4) == 0) {
            sample_data = bytes + payload;
            sample_bytes = chunk_length;
        }
        size_t advance = (size_t)chunk_length + ((size_t)chunk_length & 1u);
        if (advance > riff_end - payload) break;
        offset = payload + advance;
    }

    if (format != 1 || !sample_data || channels < 1 || channels > 8 ||
        sample_rate < 1000 || sample_rate > 192000 ||
        (bits != 8 && bits != 16) ||
        block_align < (unsigned)(channels * (bits / 8)) ||
        block_align == 0) {
        free(bytes);
        sound_error(error, error_capacity,
                    "WAV must use uncompressed PCM, 8/16-bit samples, and 1-8 channels");
        return 0;
    }

    size_t frames = sample_bytes / block_align;
    if (!frames) {
        free(bytes);
        sound_error(error, error_capacity, "WAV contains no complete audio samples");
        return 0;
    }
    view->data = sample_data;
    view->data_length = sample_bytes;
    view->frame_count = frames;
    view->channels = channels;
    view->sample_rate = sample_rate;
    view->bits_per_sample = bits;
    view->block_align = block_align;
    *bytes_out = bytes;
    *length_out = length;
    return 1;
}

static double raw_wav_sample(const GbsWavView *wav, size_t frame, unsigned channel) {
    if (frame >= wav->frame_count) frame = wav->frame_count - 1;
    size_t offset = frame * wav->block_align + channel * (wav->bits_per_sample / 8);
    if (wav->bits_per_sample == 8) return wav->data[offset];
    int16_t signed_sample = (int16_t)read_le16(wav->data + offset);
    return (double)signed_sample;
}

static uint8_t get_mixed_sample(const GbsWavView *wav, size_t output_frame,
                                unsigned output_rate) {
    double source_position = ((double)output_frame * (double)wav->sample_rate) /
                             (double)output_rate;
    size_t first = (size_t)source_position;
    size_t second = first + 1 < wav->frame_count ? first + 1 : first;
    double fraction = source_position - (double)first;
    double mixed = 0.0;
    for (unsigned channel = 0; channel < wav->channels; channel++) {
        double a = raw_wav_sample(wav, first, channel);
        double b = raw_wav_sample(wav, second, channel);
        double interpolated = a + (b - a) * fraction;
        double eight_bit = wav->bits_per_sample == 16
            ? (interpolated + 32768.0) / 256.0
            : interpolated;
        if (eight_bit < 0.0) eight_bit = 0.0;
        if (eight_bit > 255.0) eight_bit = 255.0;
        mixed += eight_bit;
    }
    long rounded = (long)floor(mixed / (double)wav->channels + 0.5);
    if (rounded < 0) rounded = 0;
    if (rounded > 255) rounded = 255;
    return (uint8_t)rounded;
}

static int emit_sound_files(const char *source_path, const char *build_root,
                            const char *symbol, char *error, size_t error_capacity) {
    uint8_t *file_bytes = NULL;
    size_t file_length = 0;
    GbsWavView wav;
    memset(&wav, 0, sizeof(wav));
    if (!load_wav(source_path, &file_bytes, &file_length, &wav,
                  error, error_capacity)) return 0;
    (void)file_length;

    unsigned output_rate = (wav.sample_rate < 8000 || wav.sample_rate > 8192)
        ? 8000u : wav.sample_rate;
    size_t output_frames = output_rate == wav.sample_rate
        ? wav.frame_count
        : (size_t)(((uint64_t)wav.frame_count * output_rate) / wav.sample_rate);
    size_t output_length = output_frames - (output_frames % 32u);
    if (output_length > SOUND_MAX_OUTPUT_SAMPLES) {
        free(file_bytes);
        sound_error(error, error_capacity,
                    "WAV output exceeds the native compiler's 2 Mi-sample sound limit");
        return 0;
    }

    char source_dir[SOUND_PATH_CAP], include_dir[SOUND_PATH_CAP];
    char source_path_out[SOUND_PATH_CAP], source_tmp[SOUND_PATH_CAP];
    char header_path_out[SOUND_PATH_CAP], header_tmp[SOUND_PATH_CAP];
    int n1 = snprintf(source_dir, sizeof(source_dir), "%s/src/data/sounds", build_root);
    int n2 = snprintf(include_dir, sizeof(include_dir), "%s/include/data", build_root);
    if (n1 < 0 || n2 < 0 || (size_t)n1 >= sizeof(source_dir) ||
        (size_t)n2 >= sizeof(include_dir) || !make_directories(source_dir) ||
        !make_directories(include_dir)) {
        free(file_bytes);
        sound_error(error, error_capacity, "Could not create generated sound output folders");
        return 0;
    }
    int n3 = snprintf(source_path_out, sizeof(source_path_out), "%s/%s.c", source_dir, symbol);
    int n4 = snprintf(source_tmp, sizeof(source_tmp), "%s/%s.c.tmp", source_dir, symbol);
    int n5 = snprintf(header_path_out, sizeof(header_path_out), "%s/%s.h", include_dir, symbol);
    int n6 = snprintf(header_tmp, sizeof(header_tmp), "%s/%s.h.tmp", include_dir, symbol);
    if (n3 < 0 || n4 < 0 || n5 < 0 || n6 < 0 ||
        (size_t)n3 >= sizeof(source_path_out) || (size_t)n4 >= sizeof(source_tmp) ||
        (size_t)n5 >= sizeof(header_path_out) || (size_t)n6 >= sizeof(header_tmp)) {
        free(file_bytes);
        sound_error(error, error_capacity, "Generated sound output path is too long");
        return 0;
    }

    FILE *source = fopen(source_tmp, "wb");
    if (!source) {
        free(file_bytes);
        sound_error(error, error_capacity, "Could not create generated sound C source");
        return 0;
    }
    fprintf(source,
            "#pragma bank 255\n\n"
            "#include <gbdk/platform.h>\n"
            "#include <stdint.h>\n\n"
            "BANKREF(%s)\n"
            "const UINT8 %s[] = {\n",
            symbol, symbol);

    for (size_t offset = 0; offset < output_length; offset += 32) {
        fputs("    1, 0b00000110, ", source);
        for (size_t i = 0; i < 16; i++) {
            uint8_t a = get_mixed_sample(&wav, offset + i * 2, output_rate);
            uint8_t b = get_mixed_sample(&wav, offset + i * 2 + 1, output_rate);
            unsigned packed = ((unsigned)(a >> 4) << 4) | (unsigned)(b >> 4);
            fprintf(source, "0x%02X%s", packed, i == 15 ? ",\n" : ", ");
        }
    }
    fputs("    1, 0b00000111\n};\n", source);
    fprintf(source, "void AT(0b00000100) __mute_mask_%s;\n", symbol);
    int source_ok = !ferror(source);
    if (fclose(source) != 0) source_ok = 0;
    if (!source_ok) {
        remove(source_tmp);
        free(file_bytes);
        sound_error(error, error_capacity, "Could not finish generated sound C source");
        return 0;
    }

    FILE *header = fopen(header_tmp, "wb");
    if (!header) {
        remove(source_tmp);
        free(file_bytes);
        sound_error(error, error_capacity, "Could not create generated sound header");
        return 0;
    }
    fprintf(header,
            "#ifndef __%s_INCLUDE__\n"
            "#define __%s_INCLUDE__\n\n"
            "#include <gbdk/platform.h>\n"
            "#include <stdint.h>\n\n"
            "#define MUTE_MASK_%s 0b00000100\n\n"
            "BANKREF_EXTERN(%s)\n"
            "extern const uint8_t %s[];\n"
            "extern void __mute_mask_%s;\n\n"
            "#endif\n",
            symbol, symbol, symbol, symbol, symbol, symbol);
    int header_ok = !ferror(header);
    if (fclose(header) != 0) header_ok = 0;
    free(file_bytes);
    if (!header_ok) {
        remove(source_tmp);
        remove(header_tmp);
        sound_error(error, error_capacity, "Could not finish generated sound header");
        return 0;
    }
    if (rename(source_tmp, source_path_out) != 0 ||
        rename(header_tmp, header_path_out) != 0) {
        remove(source_tmp);
        remove(header_tmp);
        sound_error(error, error_capacity, "Could not install generated sound files");
        return 0;
    }
    return 1;
}

int gbs_compile_project_sounds(const char *project_root,
                               const char *build_root,
                               GbsNativeCompileReport *report,
                               char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        sound_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->sounds_total = 0;
    report->sounds_compiled = 0;
    report->sounds_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        sound_error(error, error_capacity, "Not enough memory for project sound compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        sound_error(error, error_capacity,
                    "Could not open the complete GB Studio project resource index");
        return 0;
    }

    report->sounds_total = gbs_project_count_type(project, "sound");
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "sound") != 0) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            report->sounds_failed++;
            free(project);
            sound_error(error, error_capacity, "Could not read sound resource metadata");
            return 0;
        }
        char symbol[SOUND_TEXT_CAP] = "";
        char filename[SOUND_TEXT_CAP] = "";
        char plugin[SOUND_TEXT_CAP] = "";
        char type[SOUND_TEXT_CAP] = "";
        int valid =
            gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) &&
            gbs_json_document_read_string(&document, "/filename", filename, sizeof(filename)) &&
            gbs_json_document_read_string(&document, "/type", type, sizeof(type)) &&
            safe_symbol(symbol) && safe_component(filename);
        if (valid) (void)gbs_json_document_read_string(
            &document, "/plugin", plugin, sizeof(plugin));
        gbs_json_document_close(&document);
        if (!valid) {
            report->sounds_failed++;
            free(project);
            sound_error(error, error_capacity,
                        "Sound resource is missing a safe symbol, filename, or file type");
            return 0;
        }
        if (strcmp(type, "wav") != 0) {
            report->sounds_failed++;
            free(project);
            sound_error(error, error_capacity,
                        "This native sound pass currently supports WAV; VGM and FXHammer remain unported");
            return 0;
        }
        if (plugin[0] && !safe_component(plugin)) {
            report->sounds_failed++;
            free(project);
            sound_error(error, error_capacity, "Sound plugin path contains an unsafe component");
            return 0;
        }

        char source_path[SOUND_PATH_CAP];
        int path_length = plugin[0]
            ? snprintf(source_path, sizeof(source_path), "%s/plugins/%s/sounds/%s",
                       project_root, plugin, filename)
            : snprintf(source_path, sizeof(source_path), "%s/assets/sounds/%s",
                       project_root, filename);
        if (path_length < 0 || (size_t)path_length >= sizeof(source_path)) {
            report->sounds_failed++;
            free(project);
            sound_error(error, error_capacity, "Sound asset path is too long");
            return 0;
        }
        if (!emit_sound_files(source_path, build_root, symbol, error, error_capacity)) {
            report->sounds_failed++;
            free(project);
            return 0;
        }
        report->sounds_compiled++;
    }

    int complete = report->sounds_compiled == report->sounds_total;
    free(project);
    if (!complete) {
        sound_error(error, error_capacity, "Sound compile count does not match indexed sound resources");
        return 0;
    }
    sound_error(error, error_capacity, "");
    return 1;
}

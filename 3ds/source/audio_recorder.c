#include "audio_recorder.h"

#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define MIC_BUFFER_SIZE 0x30000
#define AUDIO_BUFFER_SIZE 0x100000
#define SAMPLE_RATE 16360

static void stop_playback(void) {
    CSND_SetPlayState(0x8, 0);
    CSND_UpdateInfo(0);
}

static void copy_pending_samples(const u8 *mic_buffer, u32 mic_size,
                                 u32 *mic_position, u8 *audio_buffer,
                                 u32 *audio_size) {
    u32 current = micGetLastSampleOffset();
    while (*mic_position != current && *audio_size < AUDIO_BUFFER_SIZE) {
        audio_buffer[*audio_size] = mic_buffer[*mic_position];
        (*audio_size)++;
        *mic_position = (*mic_position + 1) % mic_size;
    }
}

static void write_u16(FILE *file, u16 value) {
    fputc((int)(value & 0xff), file);
    fputc((int)((value >> 8) & 0xff), file);
}

static void write_u32(FILE *file, u32 value) {
    fputc((int)(value & 0xff), file);
    fputc((int)((value >> 8) & 0xff), file);
    fputc((int)((value >> 16) & 0xff), file);
    fputc((int)((value >> 24) & 0xff), file);
}


static bool write_sound_resource(const char *project_path,
                                 const char *filename) {
    if (!project_path || !project_path[0] || !filename || !filename[0]) return false;
    char directory[384];
    char resource_path[512];
    int directory_length = snprintf(directory, sizeof(directory),
                                     "%s/project/sounds", project_path);
    if (directory_length < 0 || (size_t)directory_length >= sizeof(directory))
        return false;
    /* project/ and project/sounds are separate from the asset file directory. */
    char parent[384];
    int parent_length = snprintf(parent, sizeof(parent), "%s/project", project_path);
    if (parent_length < 0 || (size_t)parent_length >= sizeof(parent)) return false;
    if (mkdir(parent, 0777) != 0 && access(parent, F_OK) != 0) return false;
    if (mkdir(directory, 0777) != 0 && access(directory, F_OK) != 0) return false;

    size_t filename_length = strlen(filename);
    if (filename_length < 5 ||
        snprintf(resource_path, sizeof(resource_path), "%s/%.*s.gbsres",
                 directory, (int)(filename_length - 4), filename) >=
            (int)sizeof(resource_path)) return false;
    if (access(resource_path, F_OK) == 0) return false;

    if (!resource) return false;
    char stem[96];
    char display_name[96];
    size_t stem_length = filename_length - 4;
    if (stem_length == 0 || stem_length >= sizeof(stem)) return false;
    memcpy(stem, filename, stem_length);
    stem[stem_length] = '\0';
    FILE *resource = fopen(resource_path, "wb");
    if (!resource) return false;
    if (strncmp(stem, "sound_effect_", 13) == 0) {
        snprintf(display_name, sizeof(display_name), "Sound Effect %s", stem + 13);
    } else {
        snprintf(display_name, sizeof(display_name), "Sound Effect %s", stem);
    }
    int written = fprintf(resource,
        "{\n"
        "  \"_resourceType\": \"sound\",\n"
        "  \"id\": \"%s\",\n"
        "  \"name\": \"%s\",\n"
        "  \"symbol\": \"%s\",\n"
        "  \"filename\": \"%s\",\n"
        "  \"type\": \"wav\"\n"
        "}\n",
        stem, display_name, stem, filename);
    bool ok = written > 0 && !ferror(resource);
    if (fclose(resource) != 0) ok = false;
    if (!ok) remove(resource_path);
    return ok;
}

static bool save_recording(const char *project_path, const u8 *audio_buffer,
                           u32 audio_size, char *saved_path,
                           size_t saved_path_size) {
    char output_directory[384];
    if (project_path && project_path[0]) {
        char assets_directory[384];
        snprintf(assets_directory, sizeof(assets_directory), "%s/assets", project_path);
        snprintf(output_directory, sizeof(output_directory), "%s/sounds", assets_directory);
        mkdir(assets_directory, 0777);
        mkdir(output_directory, 0777);
    } else {
        mkdir("sdmc:/3ds", 0777);
        mkdir("sdmc:/3ds/gb-studio", 0777);
        mkdir("sdmc:/3ds/gb-studio/recordings", 0777);
        snprintf(output_directory, sizeof(output_directory),
                 "sdmc:/3ds/gb-studio/recordings");
    }

    const u32 source_samples = audio_size / 2;
    const u32 output_samples = (source_samples * 8000) / SAMPLE_RATE;
    if (source_samples == 0 || output_samples == 0) {
        return false;
    }

    char path[512];
    for (unsigned int i = 1; i <= 99; i++) {
        snprintf(path, sizeof(path), "%s/sound_effect_%02u.wav",
                 output_directory, i);
        char resource_path[512] = "";
        bool resource_exists = false;
        if (project_path && project_path[0]) {
            snprintf(resource_path, sizeof(resource_path),
                     "%s/project/sounds/sound_effect_%02u.gbsres",
                     project_path, i);
            resource_exists = access(resource_path, F_OK) == 0;
        }
        if (access(path, F_OK) != 0 && !resource_exists) {
            FILE *file = fopen(path, "wb");
            if (!file) {
                return false;
            }

            /* GB Studio's WAV importer accepts uncompressed 8-bit mono at 8 kHz. */
            fwrite("RIFF", 1, 4, file);
            write_u32(file, 36 + output_samples);
            fwrite("WAVEfmt ", 1, 8, file);
            write_u32(file, 16);
            write_u16(file, 1);
            write_u16(file, 1);
            write_u32(file, 8000);
            write_u32(file, 8000);
            write_u16(file, 1);
            write_u16(file, 8);
            fwrite("data", 1, 4, file);
            write_u32(file, output_samples);

            for (u32 sample = 0; sample < output_samples; sample++) {
                double source_position =
                    ((double)sample * (double)SAMPLE_RATE) / 8000.0;
                u32 first = (u32)source_position;
                u32 second = first + 1 < source_samples ? first + 1 : first;
                double fraction = source_position - (double)first;

                u32 first_offset = first * 2;
                u32 second_offset = second * 2;
                s16 first_value = (s16)(
                    (u16)audio_buffer[first_offset] |
                    ((u16)audio_buffer[first_offset + 1] << 8));
                s16 second_value = (s16)(
                    (u16)audio_buffer[second_offset] |
                    ((u16)audio_buffer[second_offset + 1] << 8));
                double interpolated = (double)first_value +
                    ((double)second_value - (double)first_value) * fraction;
                int converted = (int)((interpolated + 32768.0) / 256.0);
                if (converted < 0) converted = 0;
                if (converted > 255) converted = 255;
                fputc(converted, file);
            }

            bool ok = !ferror(file);
            if (fclose(file) != 0) ok = false;
            if (!ok) {
                return false;
            }
            if (project_path && project_path[0] &&
                !write_sound_resource(project_path, strrchr(path, '/') ? strrchr(path, '/') + 1 : path)) {
                remove(path);
                return false;
            }
            snprintf(saved_path, saved_path_size, "%s", path);
            return true;
        }
    }
    return false;
}

void run_audio_recorder(const char *project_path,
                        PrintConsole *top_console,
                        PrintConsole *bottom_console) {
    u8 *mic_buffer = (u8 *)memalign(0x1000, MIC_BUFFER_SIZE);
    u8 *audio_buffer = (u8 *)linearAlloc(AUDIO_BUFFER_SIZE);
    u32 mic_position = 0;
    u32 audio_size = 0;
    u32 trim_start = 0;
    u32 trim_end = 0;
    u32 mic_data_size = 0;
    bool mic_ready = false;
    bool csnd_ready = false;
    bool recording = false;
    const char *message = "Hold A to record. Release A to stop.";
    char saved_path[512] = "";

    if (!mic_buffer || !audio_buffer) {
        message = "Not enough memory for the recorder.";
        goto cleanup;
    }

    if (R_FAILED(csndInit())) {
        message = "Could not initialize the 3DS sound service.";
        goto cleanup;
    }
    csnd_ready = true;

    if (R_FAILED(micInit(mic_buffer, MIC_BUFFER_SIZE))) {
        message = "Could not initialize the microphone.";
        goto cleanup;
    }
    mic_ready = true;
    mic_data_size = micGetSampleDataSize();

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        u32 up = hidKeysUp();
        u32 held = hidKeysHeld();

        if (down & KEY_B) {
            if (recording) {
                MICU_StopSampling();
                copy_pending_samples(mic_buffer, mic_data_size, &mic_position,
                                     audio_buffer, &audio_size);
                recording = false;
                trim_end = audio_size & ~31u;
            }
            break;
        }

        if ((down & KEY_A) && !recording) {
            stop_playback();
            audio_size = 0;
            trim_start = 0;
            trim_end = 0;
            mic_position = 0;
            if (R_SUCCEEDED(MICU_StartSampling(
                    MICU_ENCODING_PCM16_SIGNED, MICU_SAMPLE_RATE_16360,
                    0, mic_data_size, true))) {
                recording = true;
                message = "Recording... release A to finish.";
            } else {
                message = "Microphone could not start recording.";
            }
        }

        if (recording && (held & KEY_A)) {
            copy_pending_samples(mic_buffer, mic_data_size, &mic_position,
                                 audio_buffer, &audio_size);
            if (audio_size >= AUDIO_BUFFER_SIZE) {
                MICU_StopSampling();
                recording = false;
                trim_end = audio_size & ~31u;
                message = "Memory limit reached. Trim, preview, or export.";
            }
        }

        if (recording && (up & KEY_A)) {
            MICU_StopSampling();
            copy_pending_samples(mic_buffer, mic_data_size, &mic_position,
                                 audio_buffer, &audio_size);
            recording = false;
            trim_end = audio_size & ~31u;
            message = "Recording ready. Set trim, preview, then export.";
        }

        const u32 trim_step = 8192; /* Keep CSND preview buffers 32-byte aligned. */
        if (!recording && trim_end > trim_start + 32) {
            if (down & KEY_L) {
                trim_start = trim_start + trim_step < trim_end
                    ? trim_start + trim_step : trim_end - 32;
                message = "Trim start moved forward.";
            }
            if (down & KEY_R) {
                trim_start = trim_start > trim_step
                    ? trim_start - trim_step : 0;
                message = "Trim start moved backward.";
            }
            if (down & KEY_UP) {
                trim_end = trim_end + trim_step < audio_size
                    ? trim_end + trim_step : (audio_size & ~31u);
                message = "Trim end moved later.";
            }
            if (down & KEY_DOWN) {
                trim_end = trim_end > trim_start + trim_step
                    ? trim_end - trim_step : trim_start + 32;
                message = "Trim end moved earlier.";
            }
            if (down & KEY_SELECT) {
                trim_start = 0;
                trim_end = audio_size & ~31u;
                message = "Trim reset to the full recording.";
            }
        }

        u32 trimmed_size = trim_end > trim_start ? trim_end - trim_start : 0;
        if ((down & KEY_X) && !recording && trimmed_size >= 32) {
            stop_playback();
            u8 *play_buffer = audio_buffer + trim_start;
            if (R_SUCCEEDED(GSPGPU_FlushDataCache(play_buffer, trimmed_size)) &&
                R_SUCCEEDED(csndPlaySound(
                    0x8, SOUND_ONE_SHOT | SOUND_FORMAT_16BIT, SAMPLE_RATE,
                    1.0f, 0.0f, (u32 *)play_buffer, NULL, trimmed_size))) {
                message = "Playing the trimmed selection.";
            } else {
                message = "Could not play the trimmed selection.";
            }
        }

        if ((down & KEY_Y) && !recording && trimmed_size >= 32) {
            if (save_recording(project_path, audio_buffer + trim_start,
                               trimmed_size, saved_path, sizeof(saved_path))) {
                message = project_path ? "Saved converted WAV in project assets/sounds." : "Saved GB Studio-ready WAV to SD card.";
            } else {
                message = "Could not save WAV. Check SD card space.";
            }
        }

        consoleSelect(top_console);
        consoleClear();
        printf("\x1b[1;1HGB STUDIO - SOUND RECORDER");
        printf("\x1b[3;1H3DS microphone input");
        printf("\x1b[5;1HExport: 8-bit mono WAV at 8000 Hz");
        printf("\x1b[7;1HResampled and quantized for GB Studio");
        printf("\x1b[9;1HRecorded: %lu bytes", (unsigned long)audio_size);
        printf("\x1b[11;1HTrim start: %.2f sec",
               (double)trim_start / (SAMPLE_RATE * 2.0));
        printf("\x1b[12;1HTrim end: %.2f sec",
               (double)trim_end / (SAMPLE_RATE * 2.0));
        if (saved_path[0]) {
            printf("\x1b[14;1H%s", saved_path);
        }

        consoleSelect(bottom_console);
        consoleClear();
        printf("\x1b[1;1HSOUND RECORDER");
        printf("\x1b[3;1HHold A: record");
        printf("\x1b[5;1HRelease A: stop recording");
        printf("\x1b[7;1HX: preview   Y: export GB WAV");
        printf("\x1b[9;1HL/R: trim start  Up/Down: trim end");
        printf("\x1b[11;1HSELECT: reset trim");
        printf("\x1b[13;1H%s", message);
        printf("\x1b[17;1HB: return to project");

        gspWaitForVBlank();
    }

    if (recording) {
        MICU_StopSampling();
    }

cleanup:
    if (mic_ready) {
        micExit();
    }
    if (csnd_ready) {
        stop_playback();
        csndExit();
    }
    if (audio_buffer) {
        linearFree(audio_buffer);
    }
    free(mic_buffer);
}

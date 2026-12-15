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

static bool save_recording(const u8 *audio_buffer, u32 audio_size,
                           char *saved_path, size_t saved_path_size) {
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/gb-studio", 0777);
    mkdir("sdmc:/3ds/gb-studio/recordings", 0777);

    char path[128];
    for (unsigned int i = 1; i <= 99; i++) {
        snprintf(path, sizeof(path),
                 "sdmc:/3ds/gb-studio/recordings/recording_%02u.wav", i);
        if (access(path, F_OK) != 0) {
            FILE *file = fopen(path, "wb");
            if (!file) {
                return false;
            }

            fwrite("RIFF", 1, 4, file);
            write_u32(file, 36 + audio_size);
            fwrite("WAVEfmt ", 1, 8, file);
            write_u32(file, 16);
            write_u16(file, 1);
            write_u16(file, 1);
            write_u32(file, SAMPLE_RATE);
            write_u32(file, SAMPLE_RATE * 2);
            write_u16(file, 2);
            write_u16(file, 16);
            fwrite("data", 1, 4, file);
            write_u32(file, audio_size);
            size_t written = fwrite(audio_buffer, 1, audio_size, file);
            bool ok = written == audio_size && fclose(file) == 0;
            if (!ok) {
                return false;
            }
            snprintf(saved_path, saved_path_size, "%s", path);
            return true;
        }
    }
    return false;
}

void run_audio_recorder(PrintConsole *top_console,
                        PrintConsole *bottom_console) {
    u8 *mic_buffer = (u8 *)memalign(0x1000, MIC_BUFFER_SIZE);
    u8 *audio_buffer = (u8 *)linearAlloc(AUDIO_BUFFER_SIZE);
    u32 mic_position = 0;
    u32 audio_size = 0;
    u32 mic_data_size = 0;
    bool mic_ready = false;
    bool csnd_ready = false;
    bool recording = false;
    const char *message = "Hold A to record. Release A to stop.";
    char saved_path[128] = "";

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
            break;
        }

        if ((down & KEY_A) && !recording) {
            stop_playback();
            audio_size = 0;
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
                message = "Memory limit reached. X previews, Y saves.";
            }
        }

        if (recording && (up & KEY_A)) {
            MICU_StopSampling();
            copy_pending_samples(mic_buffer, mic_data_size, &mic_position,
                                 audio_buffer, &audio_size);
            recording = false;
            message = "Recording ready. X previews, Y saves.";
        }

        if ((down & KEY_X) && !recording && audio_size > 0) {
            stop_playback();
            if (R_SUCCEEDED(GSPGPU_FlushDataCache(audio_buffer, audio_size)) &&
                R_SUCCEEDED(csndPlaySound(
                    0x8, SOUND_ONE_SHOT | SOUND_FORMAT_16BIT, SAMPLE_RATE,
                    1.0f, 0.0f, (u32 *)audio_buffer, NULL, audio_size))) {
                message = "Playing the captured recording.";
            } else {
                message = "Could not play the recording.";
            }
        }

        if ((down & KEY_Y) && !recording && audio_size > 0) {
            if (save_recording(audio_buffer, audio_size, saved_path,
                               sizeof(saved_path))) {
                message = "Saved WAV to SD card.";
            } else {
                message = "Could not save WAV. Check SD card space.";
            }
        }

        consoleSelect(top_console);
        consoleClear();
        printf("\x1b[1;1HGB STUDIO - SOUND RECORDER");
        printf("\x1b[3;1H3DS microphone input");
        printf("\x1b[5;1HFormat: 16-bit mono PCM, 16360 Hz");
        printf("\x1b[7;1HMaximum capture: about 32 seconds");
        printf("\x1b[9;1HRecorded: %lu bytes", (unsigned long)audio_size);
        if (saved_path[0]) {
            printf("\x1b[11;1H%s", saved_path);
        }

        consoleSelect(bottom_console);
        consoleClear();
        printf("\x1b[1;1HSOUND RECORDER");
        printf("\x1b[3;1HHold A: record");
        printf("\x1b[5;1HRelease A: stop recording");
        printf("\x1b[7;1HX: preview   Y: save WAV");
        printf("\x1b[9;1HB: return to main menu");
        printf("\x1b[13;1H%s", message);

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

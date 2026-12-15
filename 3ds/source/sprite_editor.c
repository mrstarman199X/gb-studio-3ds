#include "sprite_editor.h"
#include <3ds.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SPRITE_WIDTH 16
#define SPRITE_HEIGHT 16
#define GRID_LEFT 32
#define GRID_TOP 24
#define GRID_CELL_WIDTH 16
#define GRID_CELL_HEIGHT 8

static const int ansi_colors[4] = {47, 102, 32, 40};
static const unsigned char sprite_rgb[4][3] = {
    {0xFF, 0xFF, 0xFF}, {0xB0, 0xF0, 0x88},
    {0x50, 0x98, 0x78}, {0x20, 0x28, 0x50}
};

static void write_be32(FILE *file, u32 value) {
    fputc((value >> 24) & 0xff, file);
    fputc((value >> 16) & 0xff, file);
    fputc((value >> 8) & 0xff, file);
    fputc(value & 0xff, file);
}

static u32 crc32_update(u32 crc, const unsigned char *data, size_t length) {
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xedb88320u & (u32)-(s32)(crc & 1));
        }
    }
    return crc;
}

static int write_png_chunk(FILE *file, const char type[4],
                           const unsigned char *data, u32 length) {
    write_be32(file, length);
    if (fwrite(type, 1, 4, file) != 4) return 0;
    if (length && fwrite(data, 1, length, file) != length) return 0;
    u32 crc = 0xffffffffu;
    crc = crc32_update(crc, (const unsigned char *)type, 4);
    if (length) crc = crc32_update(crc, data, length);
    write_be32(file, ~crc);
    return !ferror(file);
}

static u32 adler32(const unsigned char *data, size_t length) {
    u32 a = 1, b = 0;
    for (size_t i = 0; i < length; i++) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static int save_sprite_png(const char *filename,
                           const unsigned char pixels[SPRITE_WIDTH * SPRITE_HEIGHT]) {
    unsigned char raw[SPRITE_HEIGHT * (1 + SPRITE_WIDTH * 4)];
    size_t raw_size = 0;
    for (int y = 0; y < SPRITE_HEIGHT; y++) {
        raw[raw_size++] = 0;
        for (int x = 0; x < SPRITE_WIDTH; x++) {
            unsigned char color = pixels[y * SPRITE_WIDTH + x] & 3;
            raw[raw_size++] = sprite_rgb[color][0];
            raw[raw_size++] = sprite_rgb[color][1];
            raw[raw_size++] = sprite_rgb[color][2];
            raw[raw_size++] = color == 0 ? 0 : 255;
        }
    }

    unsigned char compressed[1100];
    size_t compressed_size = 0;
    compressed[compressed_size++] = 0x78;
    compressed[compressed_size++] = 0x01;
    compressed[compressed_size++] = 0x01;
    u16 length = (u16)raw_size;
    u16 inverse_length = (u16)~length;
    compressed[compressed_size++] = length & 0xff;
    compressed[compressed_size++] = length >> 8;
    compressed[compressed_size++] = inverse_length & 0xff;
    compressed[compressed_size++] = inverse_length >> 8;
    memcpy(compressed + compressed_size, raw, raw_size);
    compressed_size += raw_size;
    u32 checksum = adler32(raw, raw_size);
    compressed[compressed_size++] = checksum >> 24;
    compressed[compressed_size++] = checksum >> 16;
    compressed[compressed_size++] = checksum >> 8;
    compressed[compressed_size++] = checksum;

    unsigned char header[13] = {
        0, 0, 0, SPRITE_WIDTH, 0, 0, 0, SPRITE_HEIGHT, 8, 6, 0, 0, 0
    };
    FILE *file = fopen(filename, "wb");
    if (!file) return 0;
    static const unsigned char signature[8] =
        {137, 80, 78, 71, 13, 10, 26, 10};
    int ok = fwrite(signature, 1, sizeof(signature), file) == sizeof(signature);
    if (ok) ok = write_png_chunk(file, "IHDR", header, sizeof(header));
    if (ok) ok = write_png_chunk(file, "IDAT", compressed, (u32)compressed_size);
    if (ok) ok = write_png_chunk(file, "IEND", NULL, 0);
    if (fclose(file) != 0) ok = 0;
    if (!ok) remove(filename);
    return ok;
}


static void generate_uuid(char output[37]) {
    static u32 counter = 1;
    u32 now = (u32)time(NULL);
    u32 value = counter++;
    snprintf(output, 37, "%08lx-%04x-4%03x-8%03x-%04x%08lx",
             (unsigned long)now, (unsigned int)(value & 0xffff),
             (unsigned int)((value * 13u) & 0xfff),
             (unsigned int)(((value * 7u) & 0x3ff) | 0x800),
             (unsigned int)(value & 0xffff),
             (unsigned long)(now ^ value));
}

static int write_sprite_resource(const char *resource_path,
                                 const char *name, const char *filename) {
    char sprite_id[37], state_id[37];
    generate_uuid(sprite_id);
    generate_uuid(state_id);
    char symbol[64] = "sprite_";
    size_t symbol_length = 7;
    for (size_t i = 0; name[i] && symbol_length < sizeof(symbol) - 1; i++) {
        unsigned char ch = (unsigned char)name[i];
        symbol[symbol_length++] = isalnum(ch) ? (char)tolower(ch) : '_';
    }
    symbol[symbol_length] = '\0';

    FILE *file = fopen(resource_path, "wb");
    if (!file) return 0;
    fprintf(file,
        "{\n"
        "  \"_resourceType\": \"sprite\",\n"
        "  \"id\": \"%s\",\n"
        "  \"name\": \"%s\",\n"
        "  \"symbol\": \"%s\",\n"
        "  \"filename\": \"%s\",\n"
        "  \"numTiles\": 2,\n"
        "  \"checksum\": \"\",\n"
        "  \"width\": 16, \"height\": 16,\n"
        "  \"canvasOriginX\": 0, \"canvasOriginY\": 0,\n"
        "  \"canvasWidth\": 16, \"canvasHeight\": 16,\n"
        "  \"boundsX\": 0, \"boundsY\": -8,\n"
        "  \"boundsWidth\": 16, \"boundsHeight\": 16,\n"
        "  \"animSpeed\": 15,\n"
        "  \"states\": [{\n"
        "    \"id\": \"%s\", \"name\": \"\",\n"
        "    \"animationType\": \"fixed\", \"flipLeft\": false,\n"
        "    \"animations\": [\n",
        sprite_id, name, symbol, filename, state_id);

    for (int animation = 0; animation < 8; animation++) {
        char animation_id[37], frame_id[37];
        generate_uuid(animation_id);
        generate_uuid(frame_id);
        fprintf(file,
            "      { \"id\": \"%s\", \"frames\": [{\n"
            "        \"id\": \"%s\", \"tiles\": [",
            animation_id, frame_id);
        if (animation == 0) {
            char tile_left_id[37], tile_right_id[37];
            generate_uuid(tile_left_id);
            generate_uuid(tile_right_id);
            fprintf(file,
                "{\"id\":\"%s\",\"x\":0,\"y\":0,\"sliceX\":0,"
                "\"sliceY\":0,\"flipX\":false,\"flipY\":false,"
                "\"palette\":0,\"paletteIndex\":0,\"objPalette\":\"OBP0\","
                "\"priority\":false},"
                "{\"id\":\"%s\",\"x\":8,\"y\":0,\"sliceX\":8,"
                "\"sliceY\":0,\"flipX\":false,\"flipY\":false,"
                "\"palette\":0,\"paletteIndex\":0,\"objPalette\":\"OBP0\","
                "\"priority\":false}",
                tile_left_id, tile_right_id);
        }
        fprintf(file, "]}]}%s\n", animation == 7 ? "" : ",");
    }
    fprintf(file, "    ]\n  }]\n}\n");
    int ok = !ferror(file);
    if (fclose(file) != 0) ok = 0;
    if (!ok) remove(resource_path);
    return ok;
}

static int save_sprite(const char *project_path,
                       const unsigned char pixels[SPRITE_WIDTH * SPRITE_HEIGHT],
                       char *saved_path, size_t saved_path_size) {
    char name[64] = "";
    static SwkbdState keyboard;
    swkbdInit(&keyboard, SWKBD_TYPE_NORMAL, 2, sizeof(name) - 1);
    swkbdSetHintText(&keyboard, "Name this 16x16 sprite");
    swkbdSetValidation(&keyboard, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (swkbdInputText(&keyboard, name, sizeof(name)) == SWKBD_BUTTON_NONE) return -1;

    size_t length = strlen(name);
    for (size_t i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (!(isalnum(ch) || ch == ' ' || ch == '-' || ch == '_')) name[i] = '_';
    }
    while (name[0] == ' ') memmove(name, name + 1, strlen(name));
    length = strlen(name);
    while (length > 0 && name[length - 1] == ' ') name[--length] = '\0';
    if (length == 0) return 0;

    char assets_path[320], sprites_path[320], filename[384];
    snprintf(assets_path, sizeof(assets_path), "%s/assets", project_path);
    snprintf(sprites_path, sizeof(sprites_path), "%s/sprites", assets_path);
    mkdir(assets_path, 0777);
    mkdir(sprites_path, 0777);
    snprintf(filename, sizeof(filename), "%s/%s.png", sprites_path, name);
    if (access(filename, F_OK) == 0) return 0;
    if (!save_sprite_png(filename, pixels)) return 0;
    char resource_path[416];
    snprintf(resource_path, sizeof(resource_path), "%s.gbsres", filename);
    char asset_filename[80];
    snprintf(asset_filename, sizeof(asset_filename), "%s.png", name);
    if (!write_sprite_resource(resource_path, name, asset_filename)) {
        remove(filename);
        return 0;
    }
    snprintf(saved_path, saved_path_size, "%s", filename);
    return 1;
}

static void draw_editor(PrintConsole *top_console, PrintConsole *bottom_console,
                        const unsigned char pixels[SPRITE_WIDTH * SPRITE_HEIGHT],
                        int cursor_x, int cursor_y, int selected_color,
                        const char *message) {
    consoleSelect(top_console);
    consoleClear();
    printf("\x1b[1;1HGB STUDIO - 16x16 SPRITE EDITOR");
    printf("\x1b[3;1HSelected color: %d", selected_color);
    printf("\x1b[5;1HPalette (L/R to change):");
    for (int i = 0; i < 4; i++) printf("\x1b[%dm  %d  \x1b[0m ", ansi_colors[i], i);
    printf("\x1b[8;1H0 = transparent");
    printf("\x1b[10;1H1 = light green");
    printf("\x1b[11;1H2 = dark green");
    printf("\x1b[12;1H3 = darkest");
    printf("\x1b[15;1HTouch or move the cursor to draw.");
    printf("\x1b[17;1HOutput: standard 16x16 RGBA PNG.");

    consoleSelect(bottom_console);
    consoleClear();
    printf("\x1b[1;1HSPRITE CANVAS");
    for (int y = 0; y < SPRITE_HEIGHT; y++) {
        printf("\x1b[%d;5H", y + 3);
        for (int x = 0; x < SPRITE_WIDTH; x++) {
            unsigned char color = pixels[y * SPRITE_WIDTH + x] & 3;
            if (x == cursor_x && y == cursor_y) printf("\x1b[7m");
            printf("\x1b[%dm  \x1b[0m", ansi_colors[color]);
        }
    }
    printf("\x1b[21;1H%s", message);
    printf("\x1b[23;1HD-pad: move  A: draw  L/R: color");
    printf("\x1b[24;1HX: clear  Y: save PNG  B: exit");
}

void run_sprite_editor(const char *project_path,
                       PrintConsole *top_console,
                       PrintConsole *bottom_console) {
    unsigned char pixels[SPRITE_WIDTH * SPRITE_HEIGHT] = {0};
    int cursor_x = 0, cursor_y = 0, selected_color = 3;
    const char *message = "Draw a sprite, then save it to this project.";
    char saved_path[384] = "";

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        u32 held = hidKeysHeld();
        if (down & KEY_B) break;
        if (down & KEY_UP) cursor_y = cursor_y > 0 ? cursor_y - 1 : 0;
        if (down & KEY_DOWN) cursor_y = cursor_y < 15 ? cursor_y + 1 : 15;
        if (down & KEY_LEFT) cursor_x = cursor_x > 0 ? cursor_x - 1 : 0;
        if (down & KEY_RIGHT) cursor_x = cursor_x < 15 ? cursor_x + 1 : 15;
        if (down & KEY_L) selected_color = (selected_color + 3) % 4;
        if (down & KEY_R) selected_color = (selected_color + 1) % 4;
        if (down & KEY_A) pixels[cursor_y * SPRITE_WIDTH + cursor_x] = selected_color;
        if (down & KEY_X) {
            memset(pixels, 0, sizeof(pixels));
            message = "Canvas cleared.";
        }
        if (down & KEY_Y) {
            int result = save_sprite(project_path, pixels, saved_path, sizeof(saved_path));
            if (result > 0) message = "PNG saved in the project's assets/sprites folder.";
            else if (result == 0) message = "Name unavailable or file could not be saved.";
            else message = "Save cancelled.";
        }
        if (held & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            if (touch.px >= GRID_LEFT &&
                touch.px < GRID_LEFT + SPRITE_WIDTH * GRID_CELL_WIDTH &&
                touch.py >= GRID_TOP &&
                touch.py < GRID_TOP + SPRITE_HEIGHT * GRID_CELL_HEIGHT) {
                cursor_x = (touch.px - GRID_LEFT) / GRID_CELL_WIDTH;
                cursor_y = (touch.py - GRID_TOP) / GRID_CELL_HEIGHT;
                pixels[cursor_y * SPRITE_WIDTH + cursor_x] = selected_color;
            }
        }
        draw_editor(top_console, bottom_console, pixels, cursor_x, cursor_y,
                    selected_color, message);
        gspWaitForVBlank();
    }
}

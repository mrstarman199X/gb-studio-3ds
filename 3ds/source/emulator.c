#include "emulator.h"
#define ENABLE_SOUND 0
#include "walnut_cgb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

#define ROM_LIMIT (8u * 1024u * 1024u)
#define PATH_CAP 512

typedef struct {
    uint8_t *rom;
    size_t rom_size;
    uint8_t *ram;
    size_t ram_size;
    uint16_t pixels[LCD_HEIGHT][LCD_WIDTH];
    char save_path[PATH_CAP];
} EmulatorState;

static EmulatorState emu;
static struct gb_s gb;
static jmp_buf error_return;

static uint8_t read_rom(struct gb_s *ctx, const uint_fast32_t a) {
    EmulatorState *s = (EmulatorState *)ctx->direct.priv;
    return a < s->rom_size ? s->rom[a] : 0xFF;
}
static uint16_t read_rom16(struct gb_s *ctx, const uint_fast32_t a) {
    uint16_t v = 0xFFFF;
    EmulatorState *s = (EmulatorState *)ctx->direct.priv;
    if (a < s->rom_size && s->rom_size - a >= 2) memcpy(&v, s->rom + a, 2);
    return v;
}
static uint32_t read_rom32(struct gb_s *ctx, const uint_fast32_t a) {
    uint32_t v = 0xFFFFFFFFu;
    EmulatorState *s = (EmulatorState *)ctx->direct.priv;
    if (a < s->rom_size && s->rom_size - a >= 4) memcpy(&v, s->rom + a, 4);
    return v;
}
static uint8_t read_ram(struct gb_s *ctx, const uint_fast32_t a) {
    EmulatorState *s = (EmulatorState *)ctx->direct.priv;
    return s->ram && a < s->ram_size ? s->ram[a] : 0xFF;
}
static void write_ram(struct gb_s *ctx, const uint_fast32_t a, uint8_t v) {
    EmulatorState *s = (EmulatorState *)ctx->direct.priv;
    if (s->ram && a < s->ram_size) s->ram[a] = v;
}
static void fail_emulation(struct gb_s *ctx, enum gb_error_e error, uint16_t addr) {
    (void)ctx; (void)error; (void)addr;
    longjmp(error_return, 1);
}
static void draw_line(struct gb_s *ctx, const uint8_t *line, const uint_fast8_t y) {
    EmulatorState *s = (EmulatorState *)ctx->direct.priv;
    if (y >= LCD_HEIGHT) return;
    for (unsigned x = 0; x < LCD_WIDTH; ++x) {
#if WALNUT_FULL_GBC_SUPPORT
        if (ctx->cgb.cgbMode) s->pixels[y][x] = ctx->cgb.fixPalette[line[x]];
        else
#endif
        {
            static const uint16_t shades[4] = {0xFFFF, 0xAD55, 0x52AA, 0x0000};
            s->pixels[y][x] = shades[line[x] & 3];
        }
    }
}
static int load_rom(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long n = ftell(f);
    if (n < 0x150 || (unsigned long)n > ROM_LIMIT || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f); return 0;
    }
    emu.rom = malloc((size_t)n);
    if (!emu.rom) { fclose(f); return 0; }
    emu.rom_size = (size_t)n;
    int ok = fread(emu.rom, 1, emu.rom_size, f) == emu.rom_size;
    fclose(f);
    if (!ok) { free(emu.rom); emu.rom = NULL; emu.rom_size = 0; }
    return ok;
}
static void load_save(void) {
    if (!emu.ram_size) return;
    emu.ram = calloc(1, emu.ram_size);
    if (!emu.ram) { emu.ram_size = 0; return; }
    FILE *f = fopen(emu.save_path, "rb");
    if (f) { fread(emu.ram, 1, emu.ram_size, f); fclose(f); }
}
static void save_and_free(void) {
    if (emu.ram && emu.ram_size) {
        FILE *f = fopen(emu.save_path, "wb");
        if (f) { fwrite(emu.ram, 1, emu.ram_size, f); fclose(f); }
    }
    free(emu.ram);
    free(emu.rom);
    memset(&emu, 0, sizeof(emu));
}
static void render_top(void) {
    u16 w = 0, h = 0;
    u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &w, &h);
    if (!fb) return;
    memset(fb, 0, (size_t)w * h * 3);
    const int dw = 240, dh = 216;
    const int ox = ((int)w - dw) / 2, oy = ((int)h - dh) / 2;
    for (int y = 0; y < dh; ++y) for (int x = 0; x < dw; ++x) {
        uint16_t c = emu.pixels[y * LCD_HEIGHT / dh][x * LCD_WIDTH / dw];
        unsigned r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        size_t p = ((size_t)(oy + y) * w + (ox + x)) * 3;
        fb[p] = (uint8_t)((b << 3) | (b >> 2));
        fb[p+1] = (uint8_t)((g << 2) | (g >> 4));
        fb[p+2] = (uint8_t)((r << 3) | (r >> 2));
    }
}
static int enter_path(char *path, size_t cap) {
    static SwkbdState keyboard;
    swkbdInit(&keyboard, SWKBD_TYPE_NORMAL, 2, (int)cap - 1);
    swkbdSetHintText(&keyboard, "SD path to a Game Boy .gb or .gbc ROM");
    return swkbdInputText(&keyboard, path, cap) != SWKBD_BUTTON_NONE;
}
static void status(PrintConsole *bottom, const char *title, const char *line) {
    consoleSelect(bottom); consoleClear();
    printf("GB STUDIO - GAME BOY TESTER\n\n%s\n\n%s\n\n", title, line);
    printf("D-pad: move    A/B: buttons\nY: Select    X: Reset\nSTART: Pause/Resume\nL: Exit\n\n");
    printf("Walnut-CGB DMG/CGB core\nCartridge save RAM: %lu bytes\n",
           (unsigned long)emu.ram_size);
}
void run_gb_emulator(PrintConsole *top, PrintConsole *bottom) {
    (void)top;
    memset(&emu, 0, sizeof(emu));
    char path[PATH_CAP] = "";
    if (!enter_path(path, sizeof(path))) return;
    if (!load_rom(path)) {
        status(bottom, "ROM COULD NOT BE OPENED",
               "Check the SD path and ensure the ROM is 8 MiB or smaller.");
        gspWaitForVBlank(); svcSleepThread(1200000000LL); return;
    }
    size_t len = strlen(path);
    if (len + 5 < sizeof(emu.save_path)) {
        memcpy(emu.save_path, path, len);
        memcpy(emu.save_path + len, ".sav", 5);
    }
    if (setjmp(error_return)) {
        save_and_free();
        status(bottom, "EMULATION ERROR", "The core stopped on an invalid CPU or memory operation.");
        gspWaitForVBlank(); svcSleepThread(1200000000LL); return;
    }
    enum gb_init_error_e init = gb_init(&gb, read_rom, read_rom16, read_rom32,
        read_ram, write_ram, fail_emulation, &emu);
    if (init != GB_INIT_NO_ERROR) {
        save_and_free();
        status(bottom, "INVALID OR UNSUPPORTED ROM",
               "The cartridge type or Nintendo header checksum was rejected.");
        gspWaitForVBlank(); svcSleepThread(1200000000LL); return;
    }
    if (gb_get_save_size_s(&gb, &emu.ram_size) != 0) emu.ram_size = 0;
    load_save();
    gb_init_lcd(&gb, draw_line);
    char title[17] = {0};
    gb_get_rom_name(&gb, title);
    int paused = 0;
    status(bottom, title, "Running. START pauses; B exits.");
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld();
        if (down & KEY_L) break;
        if (down & KEY_START) paused = !paused;
        if (down & KEY_X) gb_reset(&gb);
        gb.direct.joypad_bits.a = !!(held & KEY_A);
        gb.direct.joypad_bits.b = !!(held & KEY_B);
        gb.direct.joypad_bits.start = !!(held & KEY_START);
        gb.direct.joypad_bits.select = !!(held & KEY_Y);
        gb.direct.joypad_bits.up = !!(held & KEY_UP);
        gb.direct.joypad_bits.down = !!(held & KEY_DOWN);
        gb.direct.joypad_bits.left = !!(held & KEY_LEFT);
        gb.direct.joypad_bits.right = !!(held & KEY_RIGHT);
        if (!paused) gb_run_frame(&gb);
        render_top();
        if (down & KEY_START) status(bottom, title, paused ? "Paused." : "Running.");
        gfxFlushBuffers(); gfxSwapBuffers(); gspWaitForVBlank();
    }
    save_and_free();
    consoleSelect(bottom); consoleClear();
}

#include <3ds.h>
#include <stdio.h>
#include "audio_recorder.h"
#include "project_browser.h"
#include "emulator.h"

#define MENU_COUNT 6

static const char *menu_items[MENU_COUNT] = {
    "Projects",
    "Sprite editor (choose project)",
    "Sound recorder (choose project)",
    "Test Game Boy ROM",
    "Build Game Boy ROM",
    "Settings"
};

static PrintConsole top_console;
static PrintConsole bottom_console;
static int selected_item = 0;
static const char *notice = "Choose a section with the D-pad or touch screen.";

static void draw_top_screen(void) {
    consoleSelect(&top_console);
    consoleClear();
    printf("\x1b[1;1HGB STUDIO  |  NINTENDO 3DS");
    printf("\x1b[3;1HNative 3DS application shell");
    printf("\x1b[5;1HProject browser and asset tools are");
    printf("\x1b[6;1Havailable. The full GB Studio editor");
    printf("\x1b[7;1Hand original ROM compiler are in progress.");
    printf("\x1b[10;1HTarget: Old / Original Nintendo 3DS");
    printf("\x1b[12;1HArt and music remain human-created.");
    printf("\x1b[13;1HNo AI content or runtime in exported games.");
}

static void draw_bottom_screen(void) {
    consoleSelect(&bottom_console);
    consoleClear();
    printf("\x1b[1;1HMAIN MENU");
    for (int i = 0; i < MENU_COUNT; i++) {
        printf("\x1b[%d;2H%s %s", 3 + i * 2,
               i == selected_item ? ">" : " ",
               menu_items[i]);
    }
    printf("\x1b[14;1H%s", notice);
    printf("\x1b[17;1HD-pad: move   A: select   B: back");
    printf("\x1b[18;1HTouch: select   START: exit");
}

static void select_item(void) {
    switch (selected_item) {
        case 0:
            run_project_browser(&top_console, &bottom_console);
            notice = "Project browser closed.";
            break;
        case 1:
            run_project_browser_mode(&top_console, &bottom_console, 1);
            notice = "Sprite editor closed.";
            break;
        case 2:
            run_project_browser_mode(&top_console, &bottom_console, 2);
            notice = "Sound recorder closed.";
            break;
        case 3:
            run_gb_emulator(&top_console, &bottom_console);
            notice = "Game Boy test session closed.";
            draw_top_screen();
            break;
        case 4:
            notice = "ROM export is not implemented yet; no .gb is generated.";
            break;
        case 5:
            run_project_browser_mode(&top_console, &bottom_console, 3);
            notice = "Project settings closed.";
            break;
        default:
            notice = "Select a section.";
            break;
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    gfxInitDefault();
    consoleInit(GFX_TOP, &top_console);
    consoleInit(GFX_BOTTOM, &bottom_console);

    draw_top_screen();
    draw_bottom_screen();

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();

        if (down & KEY_START) {
            break;
        }
        int redraw_menu = 0;
        if (down & KEY_UP) {
            selected_item = (selected_item + MENU_COUNT - 1) % MENU_COUNT;
            redraw_menu = 1;
        }
        if (down & KEY_DOWN) {
            selected_item = (selected_item + 1) % MENU_COUNT;
            redraw_menu = 1;
        }
        if (down & KEY_A) {
            select_item();
            redraw_menu = 1;
        }
        if (down & KEY_B) {
            notice = "Choose a section with the D-pad or touch screen.";
            redraw_menu = 1;
        }

        if (down & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            if (touch.py >= 48 && touch.py < 48 + MENU_COUNT * 32) {
                int tapped = (touch.py - 48) / 32;
                if (tapped >= 0 && tapped < MENU_COUNT) {
                    selected_item = tapped;
                    select_item();
                    redraw_menu = 1;
                }
            }
        }

        /* Avoid clearing and repainting the text console on every idle frame.
           Full-screen console clears can produce visible tearing/overdraw on o3DS. */
        if (redraw_menu) draw_bottom_screen();
        gspWaitForVBlank();
    }

    gfxExit();
    return 0;
}

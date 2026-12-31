#define ENABLE_SOUND 0
#include "../include/walnut_cgb.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t rom[32768];
static unsigned rendered_lines;
static uint8_t rom8(struct gb_s *gb, const uint_fast32_t a) {
    (void)gb; return a < sizeof(rom) ? rom[a] : 0xFF;
}
static uint16_t rom16(struct gb_s *gb, const uint_fast32_t a) {
    uint16_t v=0xFFFF; (void)gb;
    if (a < sizeof(rom) && sizeof(rom)-a >= 2) memcpy(&v,rom+a,2);
    return v;
}
static uint32_t rom32(struct gb_s *gb, const uint_fast32_t a) {
    uint32_t v=0xFFFFFFFFu; (void)gb;
    if (a < sizeof(rom) && sizeof(rom)-a >= 4) memcpy(&v,rom+a,4);
    return v;
}
static uint8_t ram_read(struct gb_s *gb, const uint_fast32_t a) {
    (void)gb; (void)a; return 0xFF;
}
static void ram_write(struct gb_s *gb, const uint_fast32_t a, uint8_t v) {
    (void)gb; (void)a; (void)v;
}
static void fatal_error(struct gb_s *gb, enum gb_error_e e, uint16_t a) {
    (void)gb; fprintf(stderr,"emulator error %d at %04x\n",e,a); abort();
}
static void lcd_line(struct gb_s *gb, const uint8_t *pixels, const uint_fast8_t y) {
    (void)gb; (void)pixels; (void)y; rendered_lines++;
}
static void make_test_rom(void) {
    static const uint8_t logo[48] = {
      0xCE,0xED,0x66,0x66,0xCC,0x0D,0x00,0x0B,0x03,0x73,0x00,0x83,
      0x00,0x0C,0x00,0x0D,0x00,0x08,0x11,0x1F,0x88,0x89,0x00,0x0E,
      0xDC,0xCC,0x6E,0xE6,0xDD,0xDD,0xD9,0x99,0xBB,0xBB,0x67,0x63,
      0x6E,0x0E,0xEC,0xCC,0xDD,0xDC,0x99,0x9F,0xBB,0xB9,0x33,0x3E
    };
    memset(rom,0,sizeof(rom));
    rom[0x100]=0xC3; rom[0x101]=0x00; rom[0x102]=0x01; /* JP $0100 */
    memcpy(rom+0x104,logo,sizeof(logo));
    memcpy(rom+0x134,"GBSTUDIO TEST",13);
    rom[0x143]=0x00; /* DMG */
    rom[0x147]=0x00; /* ROM only */
    rom[0x148]=0x00; /* 32 KiB */
    rom[0x149]=0x00; /* no RAM */
    uint8_t checksum=0;
    for (unsigned i=0x134;i<=0x14C;i++) checksum=(uint8_t)(checksum-rom[i]-1);
    rom[0x14D]=checksum;
}
int main(void) {
    static struct gb_s gb;
    char title[17]={0};
    make_test_rom();
    assert(gb_init(&gb,rom8,rom16,rom32,ram_read,ram_write,fatal_error,NULL)==GB_INIT_NO_ERROR);
    gb_init_lcd(&gb,lcd_line);
    gb_get_rom_name(&gb,title);
    assert(strcmp(title,"GBSTUDIO TEST")==0);
    gb_run_frame(&gb);
    assert(rendered_lines>0);
    unsigned first=rendered_lines;
    gb_run_frame(&gb);
    assert(rendered_lines>first);
    puts("Walnut-CGB synthetic DMG ROM smoke test passed");
    return 0;
}

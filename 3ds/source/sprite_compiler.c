#include "native_compiler.h"
#include "project_model.h"
#include "png_tiles.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SP_PATH 1024
#define SP_TEXT 96
#define SP_STATES 48
#define SP_GLOBAL_STATES 96
#define SP_ANIMS 8
#define SP_FRAMES_PER_ANIM 256
#define SP_TOTAL_FRAMES 2048
#define SP_TILES_PER_FRAME 40
#define SP_TOTAL_TILES 4096
#define SP_CANVAS 512
#define SP_UNIQUE_TILES 512
#define SP_METASPRITES 2048
#define SP_ORDERED_FRAMES 8192
#define SP_UNKNOWN 255u

typedef struct {
    int x, y, slice_x, slice_y;
    int flip_x, flip_y, palette_index, obp1, priority;
    uint8_t pixels[128];
    int valid, tile, opt_flip_x, opt_flip_y, vram2;
} SpTile;

typedef struct { SpTile *tiles; size_t count; } SpFrame;
typedef struct { SpFrame *frames; size_t count; } SpAnimation;
typedef struct {
    char name[SP_TEXT], type[32];
    int flip_left;
    SpAnimation *animations;
    size_t count;
} SpState;

typedef struct {
    char symbol[SP_TEXT], name[SP_TEXT], filename[SP_TEXT], plugin[SP_TEXT];
    char mode[16];
    int image_w, image_h, canvas_w, canvas_h, origin_x, origin_y;
    int bounds_x, bounds_y, bounds_w, bounds_h;
    SpState *states;
    size_t state_count, total_frames, total_tiles;
} SpSprite;

typedef struct { const GbsResource *resource; char symbol[SP_TEXT]; } SpRef;
typedef struct { char name[SP_TEXT]; size_t uses, order; } SpStateName;
typedef struct { int x, y, tile, props; } SpOutTile;
typedef struct { SpOutTile tiles[SP_TILES_PER_FRAME]; size_t count; } SpOutFrame;
typedef struct { size_t *frames; size_t count; } SpSequence;
typedef struct { size_t start, end; } SpOffset;

static void fail(char *out, size_t cap, const char *message) {
    if (out && cap) snprintf(out, cap, "%s", message ? message : "Sprite compile error");
}
static int component_ok(const char *s) {
    if (!s || !s[0] || strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return 0;
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) return 0;
    }
    return 1;
}
static int symbol_ok(const char *s) {
    if (!s || !s[0] || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return 0;
    for (size_t i = 1; s[i]; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return 0;
    return 1;
}
static int mkdir_tree(const char *path) {
    char tmp[SP_PATH];
    size_t n = strlen(path);
    if (!n || n >= sizeof(tmp)) return 0;
    memcpy(tmp, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return 0;
            tmp[i] = '/';
        }
    }
    return mkdir(tmp, 0777) == 0 || errno == EEXIST;
}
static int field_ptr(char *out, size_t cap, const char *base, const char *field) {
    int n = snprintf(out, cap, "%s/%s", base, field);
    return n >= 0 && (size_t)n < cap;
}
static int read_s(const GbsJsonDocument *d, const char *base, const char *field,
                  char *out, size_t cap) {
    char p[256];
    return field_ptr(p, sizeof(p), base, field) &&
           gbs_json_document_read_string(d, p, out, cap);
}
static int read_i(const GbsJsonDocument *d, const char *base, const char *field, int *out) {
    char p[256];
    return field_ptr(p, sizeof(p), base, field) &&
           gbs_json_document_read_integer(d, p, out);
}
static int read_b(const GbsJsonDocument *d, const char *base, const char *field, int *out) {
    char p[256];
    return field_ptr(p, sizeof(p), base, field) &&
           gbs_json_document_read_boolean(d, p, out);
}
static void free_sprite(SpSprite *s) {
    if (!s) return;
    for (size_t i = 0; i < s->state_count; i++) {
        SpState *st = &s->states[i];
        for (size_t j = 0; j < st->count; j++) {
            SpAnimation *a = &st->animations[j];
            for (size_t k = 0; k < a->count; k++) free(a->frames[k].tiles);
            free(a->frames);
        }
        free(st->animations);
    }
    free(s->states);
    memset(s, 0, sizeof(*s));
}

static int parse_sprite(const GbsResource *resource, const char *default_mode,
                        SpSprite *s, char *error, size_t cap) {
    memset(s, 0, sizeof(*s));
    GbsJsonDocument d = {0};
    if (!gbs_json_document_open(&d, resource->path)) {
        fail(error, cap, "Could not open sprite resource JSON");
        return 0;
    }
    int ok =
        gbs_json_document_read_string(&d, "/symbol", s->symbol, sizeof(s->symbol)) &&
        gbs_json_document_read_string(&d, "/name", s->name, sizeof(s->name)) &&
        gbs_json_document_read_string(&d, "/filename", s->filename, sizeof(s->filename)) &&
        gbs_json_document_read_integer(&d, "/width", &s->image_w) &&
        gbs_json_document_read_integer(&d, "/height", &s->image_h) &&
        gbs_json_document_read_integer(&d, "/canvasWidth", &s->canvas_w) &&
        gbs_json_document_read_integer(&d, "/canvasHeight", &s->canvas_h) &&
        symbol_ok(s->symbol) && component_ok(s->filename);
    if (!ok) {
        gbs_json_document_close(&d);
        fail(error, cap, "Sprite has missing or unsafe identity, filename, or dimensions");
        return 0;
    }
    if (!read_i(&d, "", "canvasOriginX", &s->origin_x)) s->origin_x = 0;
    if (!read_i(&d, "", "canvasOriginY", &s->origin_y)) s->origin_y = 0;
    if (!read_i(&d, "", "boundsX", &s->bounds_x)) s->bounds_x = 0;
    if (!read_i(&d, "", "boundsY", &s->bounds_y)) s->bounds_y = 0;
    if (!read_i(&d, "", "boundsWidth", &s->bounds_w)) s->bounds_w = 0;
    if (!read_i(&d, "", "boundsHeight", &s->bounds_h)) s->bounds_h = 0;
    if (!read_s(&d, "", "plugin", s->plugin, sizeof(s->plugin))) s->plugin[0] = '\0';
    if (!read_s(&d, "", "spriteMode", s->mode, sizeof(s->mode)))
        snprintf(s->mode, sizeof(s->mode), "%s", default_mode && default_mode[0] ? default_mode : "8x16");

    size_t states = 0;
    ok = gbs_json_document_array_length(&d, "/states", &states) &&
         states > 0 && states <= SP_STATES &&
         (strcmp(s->mode, "8x8") == 0 || strcmp(s->mode, "8x16") == 0) &&
         s->image_w >= 8 && s->image_h >= 8 &&
         s->canvas_w > 0 && s->canvas_h > 0 &&
         s->canvas_w <= SP_CANVAS && s->canvas_h <= SP_CANVAS &&
         (size_t)s->canvas_w * (size_t)s->canvas_h <= 262144u &&
         (!s->plugin[0] || component_ok(s->plugin));
    if (!ok) {
        gbs_json_document_close(&d);
        fail(error, cap, "Sprite dimensions, mode, plugin path, or number of states is unsupported");
        return 0;
    }
    s->states = (SpState *)calloc(states, sizeof(SpState));
    if (!s->states) {
        gbs_json_document_close(&d);
        fail(error, cap, "Not enough memory for sprite states");
        return 0;
    }
    s->state_count = states;

    for (size_t si = 0; si < states && ok; si++) {
        SpState *st = &s->states[si];
        char base[96], p[192];
        snprintf(base, sizeof(base), "/states/%lu", (unsigned long)si);
        ok = read_s(&d, base, "name", st->name, sizeof(st->name)) &&
             read_s(&d, base, "animationType", st->type, sizeof(st->type)) &&
             read_b(&d, base, "flipLeft", &st->flip_left);
        if (!ok) break;

        const char *valid_types[] = {"fixed","fixed_movement","multi","multi_movement",
            "horizontal","horizontal_movement","platform_player","cursor"};
        int type_valid = 0;
        for (size_t t = 0; t < sizeof(valid_types)/sizeof(valid_types[0]); t++)
            if (strcmp(st->type, valid_types[t]) == 0) type_valid = 1;
        if (!type_valid) { ok = 0; break; }

        snprintf(p, sizeof(p), "%s/animations", base);
        size_t anims = 0;
        if (!gbs_json_document_array_length(&d, p, &anims) || anims > SP_ANIMS) {
            ok = 0; break;
        }
        st->animations = (SpAnimation *)calloc(anims ? anims : 1, sizeof(SpAnimation));
        if (!st->animations) { ok = 0; break; }
        st->count = anims;

        for (size_t ai = 0; ai < anims && ok; ai++) {
            SpAnimation *a = &st->animations[ai];
            snprintf(p, sizeof(p), "%s/animations/%lu/frames", base, (unsigned long)ai);
            size_t frames = 0;
            if (!gbs_json_document_array_length(&d, p, &frames) ||
                frames > SP_FRAMES_PER_ANIM || s->total_frames + frames > SP_TOTAL_FRAMES) {
                ok = 0; break;
            }
            a->frames = (SpFrame *)calloc(frames ? frames : 1, sizeof(SpFrame));
            if (!a->frames) { ok = 0; break; }
            a->count = frames;
            s->total_frames += frames;

            for (size_t fi = 0; fi < frames && ok; fi++) {
                SpFrame *f = &a->frames[fi];
                snprintf(p, sizeof(p), "%s/animations/%lu/frames/%lu/tiles",
                         base, (unsigned long)ai, (unsigned long)fi);
                size_t tiles = 0;
                if (!gbs_json_document_array_length(&d, p, &tiles) ||
                    tiles > SP_TILES_PER_FRAME || s->total_tiles + tiles > SP_TOTAL_TILES) {
                    ok = 0; break;
                }
                f->tiles = (SpTile *)calloc(tiles ? tiles : 1, sizeof(SpTile));
                if (!f->tiles) { ok = 0; break; }
                f->count = tiles;
                s->total_tiles += tiles;

                for (size_t ti = 0; ti < tiles; ti++) {
                    SpTile *t = &f->tiles[ti];
                    snprintf(p, sizeof(p), "%s/animations/%lu/frames/%lu/tiles/%lu",
                             base, (unsigned long)ai, (unsigned long)fi, (unsigned long)ti);
                    if (!read_i(&d,p,"x",&t->x) || !read_i(&d,p,"y",&t->y) ||
                        !read_i(&d,p,"sliceX",&t->slice_x) ||
                        !read_i(&d,p,"sliceY",&t->slice_y) ||
                        !read_b(&d,p,"flipX",&t->flip_x) ||
                        !read_b(&d,p,"flipY",&t->flip_y) ||
                        !read_i(&d,p,"paletteIndex",&t->palette_index) ||
                        !read_b(&d,p,"priority",&t->priority)) { ok = 0; break; }
                    char obj_palette[16];
                    if (!read_s(&d,p,"objPalette",obj_palette,sizeof(obj_palette))) {
                        ok = 0; break;
                    }
                    if (strcmp(obj_palette,"OBP1") == 0) t->obp1 = 1;
                    else if (strcmp(obj_palette,"OBP0") != 0) { ok = 0; break; }
                    if (t->palette_index < 0 || t->palette_index > 7 ||
                        t->slice_x < 0 || t->slice_y < 0 ||
                        t->slice_x > 2040 || t->slice_y > 2040 ||
                        t->x < -2048 || t->x > 2048 || t->y < -2048 || t->y > 2048) {
                        ok = 0; break;
                    }
                }
            }
        }
    }
    gbs_json_document_close(&d);
    if (!ok || s->total_frames == 0) {
        free_sprite(s);
        fail(error, cap, "Sprite contains malformed animation data or no animation frames");
        return 0;
    }
    return 1;
}

static int cmp_refs(const void *a, const void *b) {
    return strcmp(((const SpRef *)a)->symbol, ((const SpRef *)b)->symbol);
}

static int collect_states(const SpRef *refs, size_t ref_count,
                          SpStateName *names, size_t *name_count,
                          char refs_out[SP_GLOBAL_STATES][SP_TEXT],
                          char *error, size_t cap) {
    *name_count = 0;
    size_t order = 0;
    for (size_t r = 0; r < ref_count; r++) {
        GbsJsonDocument d = {0};
        if (!gbs_json_document_open(&d, refs[r].resource->path)) {
            fail(error, cap, "Could not read project sprite state names");
            return 0;
        }
        size_t count = 0;
        if (!gbs_json_document_array_length(&d, "/states", &count)) {
            gbs_json_document_close(&d);
            fail(error, cap, "A sprite is missing its states array");
            return 0;
        }
        for (size_t i = 0; i < count; i++) {
            char p[96], name[SP_TEXT];
            snprintf(p, sizeof(p), "/states/%lu/name", (unsigned long)i);
            if (!gbs_json_document_read_string(&d, p, name, sizeof(name))) {
                gbs_json_document_close(&d);
                fail(error, cap, "Could not read a sprite state name");
                return 0;
            }
            if (!name[0]) continue;
            size_t at = 0;
            while (at < *name_count && strcmp(names[at].name, name) != 0) at++;
            if (at == *name_count) {
                if (*name_count + 1 >= SP_GLOBAL_STATES) {
                    gbs_json_document_close(&d);
                    fail(error, cap, "Project has too many distinct sprite states");
                    return 0;
                }
                snprintf(names[at].name, sizeof(names[at].name), "%s", name);
                names[at].uses = 0;
                names[at].order = order++;
                (*name_count)++;
            }
            names[at].uses++;
        }
        gbs_json_document_close(&d);
    }

    /* Stable descending frequency order, as used by the upstream compiler. */
    for (size_t i = 1; i < *name_count; i++) {
        SpStateName v = names[i];
        size_t j = i;
        while (j && names[j-1].uses < v.uses) { names[j] = names[j-1]; j--; }
        names[j] = v;
    }
    for (size_t i = 0; i <= *name_count; i++) {
        const char *name = i == 0 ? "" : names[i-1].name;
        char normal[SP_TEXT];
        size_t n = 0;
        if (!name[0]) strcpy(normal, "DEFAULT");
        else {
            for (size_t c = 0; name[c] && n + 1 < sizeof(normal); c++) {
                unsigned char ch = (unsigned char)name[c];
                if (ch == ' ') normal[n++] = '_';
                else if (isalnum(ch) || ch == '_') normal[n++] = (char)toupper(ch);
            }
            normal[n] = '\0';
            if (!normal[0]) strcpy(normal, "S");
        }
        snprintf(refs_out[i], SP_TEXT, "STATE_%s", normal);
        unsigned suffix = 1;
        for (;;) {
            int duplicate = 0;
            for (size_t j = 0; j < i; j++)
                if (strcmp(refs_out[j], refs_out[i]) == 0) duplicate = 1;
            if (!duplicate) break;
            snprintf(refs_out[i], SP_TEXT, "STATE_%s_%u", normal, suffix++);
        }
    }
    return 1;
}

static void flip_pixels(const uint8_t *src, uint8_t *dst, int h, int fx, int fy) {
    for (int y=0; y<h; y++)
        for (int x=0; x<8; x++)
            dst[y*8+x] = src[(fy ? h-1-y : y)*8 + (fx ? 7-x : x)];
}
static int equal_unknown(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i=0; i<n; i++)
        if (a[i] != b[i] && a[i] != SP_UNKNOWN && b[i] != SP_UNKNOWN) return 0;
    return 1;
}
static void merge_unknown(uint8_t *dst, const uint8_t *src, size_t n) {
    for (size_t i=0; i<n; i++) if (dst[i] == SP_UNKNOWN) dst[i] = src[i];
}
static int blank_tile(const uint8_t *p, size_t n) {
    for (size_t i=0; i<n; i++) if (p[i] != 0 && p[i] != SP_UNKNOWN) return 0;
    return 1;
}

static void make_visible(const uint8_t *image, int iw, int ih,
                         int sx, int sy, int tile_h, int fx, int fy,
                         const uint8_t *mask, int cw, int ch, int ox, int oy,
                         uint8_t raw[128], uint8_t visible[128]) {
    memset(raw, 0, 128);
    for (int y=0; y<tile_h; y++)
        for (int x=0; x<8; x++) {
            int px=sx+x, py=sy+y;
            if (px>=0 && py>=0 && px<iw && py<ih) raw[y*8+x]=image[py*iw+px];
        }
    flip_pixels(raw, visible, tile_h, fx, fy);
    for (int y=0; y<tile_h; y++)
        for (int x=0; x<8; x++) {
            int mx=ox+x, my=oy+y;
            if (mx<0 || my<0 || mx>=cw || my>=ch || mask[my*cw+mx]!=0)
                visible[y*8+x]=SP_UNKNOWN;
        }
}

static int prepare_tiles(SpSprite *s, const uint8_t *image,
                         char *error, size_t cap) {
    int th = strcmp(s->mode,"8x8")==0 ? 8 : 16;
    int ox = s->canvas_w < 16 ? 0 : s->canvas_w/2 - 8;
    int oy = s->canvas_h - th;
    size_t canvas_n = (size_t)s->canvas_w * (size_t)s->canvas_h;
    uint8_t *mask = (uint8_t *)malloc(canvas_n);
    if (!mask) { fail(error,cap,"Not enough memory for sprite overlap mask"); return 0; }

    for (size_t si=0; si<s->state_count; si++)
        for (size_t ai=0; ai<s->states[si].count; ai++)
            for (size_t fi=0; fi<s->states[si].animations[ai].count; fi++) {
                SpFrame *f=&s->states[si].animations[ai].frames[fi];
                memset(mask,0,canvas_n);
                for (size_t rev=f->count; rev>0; rev--) {
                    SpTile *t=&f->tiles[rev-1];
                    int x=ox+t->x, y=oy-t->y;
                    uint8_t raw[128];
                    make_visible(image,s->image_w,s->image_h,t->slice_x,t->slice_y,
                                 th,t->flip_x,t->flip_y,mask,s->canvas_w,s->canvas_h,
                                 x,y,raw,t->pixels);
                    uint8_t flipped[128];
                    flip_pixels(raw, flipped, th, t->flip_x, t->flip_y);
                    for (int py=0; py<th; py++)
                        for (int px=0; px<8; px++) {
                            int mx=x+px,my=y+py;
                            uint8_t v=flipped[py*8+px];
                            if (v && mx>=0 && my>=0 && mx<s->canvas_w && my<s->canvas_h)
                                mask[my*s->canvas_w+mx]=v;
                        }
                }
            }
    free(mask);
    return 1;
}

static int optimise_tiles(SpSprite *s, uint8_t *unique, size_t *unique_count,
                          int *tile_h_out, char *error, size_t cap) {
    int th=strcmp(s->mode,"8x8")==0?8:16;
    int factor=th==8?1:2;
    size_t n=(size_t)8*th;
    uint8_t h[128],v[128],hv[128];
    size_t used=0;
    for (size_t si=0; si<s->state_count; si++)
        for (size_t ai=0; ai<s->states[si].count; ai++)
            for (size_t fi=0; fi<s->states[si].animations[ai].count; fi++) {
                SpFrame *f=&s->states[si].animations[ai].frames[fi];
                for (size_t rev=f->count; rev>0; rev--) {
                    SpTile *t=&f->tiles[rev-1];
                    t->valid=0;
                    if (blank_tile(t->pixels,n)) continue;
                    flip_pixels(t->pixels,h,th,1,0);
                    flip_pixels(t->pixels,v,th,0,1);
                    flip_pixels(t->pixels,hv,th,1,1);
                    int found=0;
                    for (size_t u=0; u<used; u++) {
                        uint8_t *candidate=unique+u*n;
                        const uint8_t *variant=t->pixels;
                        int fx=0,fy=0;
                        if (equal_unknown(variant,candidate,n)) {}
                        else if (equal_unknown(h,candidate,n)) {variant=h;fx=1;}
                        else if (equal_unknown(v,candidate,n)) {variant=v;fy=1;}
                        else if (equal_unknown(hv,candidate,n)) {variant=hv;fx=1;fy=1;}
                        else continue;
                        merge_unknown(candidate,variant,n);
                        t->tile=(int)u*factor;
                        t->opt_flip_x=fx;t->opt_flip_y=fy;t->valid=1;
                        found=1;break;
                    }
                    if (!found) {
                        if (used>=SP_UNIQUE_TILES) {
                            fail(error,cap,"Sprite exceeds the native unique-tile limit");
                            return 0;
                        }
                        memcpy(unique+used*n,t->pixels,n);
                        t->tile=(int)used*factor;
                        t->opt_flip_x=0;t->opt_flip_y=0;t->valid=1;
                        used++;
                    }
                }
            }
    *unique_count=used;*tile_h_out=th;
    return 1;
}

static void to_2bpp(const uint8_t *pixels, uint8_t out[16]) {
    for(int y=0;y<8;y++){
        uint8_t lo=0,hi=0;
        for(int x=0;x<8;x++){
            uint8_t c=pixels[y*8+x];
            if(c==SP_UNKNOWN)c=0;
            lo|=(uint8_t)((c&1u)<<(7-x));
            hi|=(uint8_t)(((c>>1)&1u)<<(7-x));
        }
        out[y*2]=lo;out[y*2+1]=hi;
    }
}

static int write_tilesets(const SpSprite *s, const uint8_t *unique,
                          size_t unique_count, int th, int color_only,
                          const char *build_root, int *tile_total,
                          char *tile1, size_t c1, char *tile2, size_t c2,
                          char *error, size_t cap) {
    int factor=th==8?1:2;
    size_t total=unique_count*(size_t)factor;
    if(total>512){fail(error,cap,"Sprite has too many 8x8 tile entries");return 0;}
    /* 8x16 bank allocation is expressed in metasprite-tile units by GB Studio. */
    size_t bank1=color_only
        ? (th==16 ? ((unique_count+3u)/4u)*2u : (total+1u)/2u)
        : total;
    if(bank1>total)bank1=total;
    size_t bank2=total-bank1;
    if(bank1>256||bank2>256){fail(error,cap,"Sprite exceeds Game Boy object tile-bank capacity");return 0;}
    uint8_t *b1=bank1?malloc(bank1*16):NULL;
    uint8_t *b2=bank2?malloc(bank2*16):NULL;
    if((bank1&&!b1)||(bank2&&!b2)){free(b1);free(b2);fail(error,cap,"Not enough memory for sprite VRAM banks");return 0;}
    size_t bytes=(size_t)8*th, n1=0,n2=0;
    for(size_t u=0;u<unique_count;u++){
        const uint8_t *pixels=unique+u*bytes;
        for(int part=0;part<factor;part++){
            uint8_t packed[16];
            to_2bpp(pixels+(size_t)part*64,packed);
            size_t index=u*(size_t)factor+(size_t)part;
            if(index<bank1){memcpy(b1+n1*16,packed,16);n1++;}
            else{memcpy(b2+n2*16,packed,16);n2++;}
        }
    }
    tile1[0]=0;tile2[0]=0;
    char detail[256]="";
    if(bank1){
        int n=snprintf(tile1,c1,"%s_tileset",s->symbol);
        if(n<0||(size_t)n>=c1||!gbs_write_png_tileset_data(build_root,tile1,s->name,b1,bank1,detail,sizeof(detail))){
            free(b1);free(b2);fail(error,cap,detail[0]?detail:"Could not write sprite VRAM bank 1");return 0;
        }
    }
    if(bank2){
        int n=snprintf(tile2,c2,"%s_cgb_tileset",s->symbol);
        if(n<0||(size_t)n>=c2||!gbs_write_png_tileset_data(build_root,tile2,s->name,b2,bank2,detail,sizeof(detail))){
            free(b1);free(b2);fail(error,cap,detail[0]?detail:"Could not write sprite VRAM bank 2");return 0;
        }
    }
    free(b1);free(b2);
    *tile_total=(int)total;
    return 1;
}

static int map_animation(const SpState *s,int index,int *flip){
    *flip=0;
    if(!strcmp(s->type,"fixed"))return 0;
    if(!strcmp(s->type,"fixed_movement"))return index<4?0:4;
    if(!strcmp(s->type,"multi")&&!s->flip_left)return index%4;
    if(!strcmp(s->type,"multi")&&s->flip_left){if(index==1||index==5){*flip=1;return 0;}return index%4;}
    if(!strcmp(s->type,"horizontal")&&!s->flip_left)return index%2;
    if(!strcmp(s->type,"horizontal")&&s->flip_left){*flip=index%2!=0;return 0;}
    if(!strcmp(s->type,"horizontal_movement")&&!s->flip_left)return index%2+(index>=4?4:0);
    if(!strcmp(s->type,"horizontal_movement")&&s->flip_left){*flip=index%2!=0;return index>=4?4:0;}
    if(!strcmp(s->type,"platform_player")&&!s->flip_left)return index;
    if(!strcmp(s->type,"platform_player")&&s->flip_left){
        if(index==1||index==5||index==3){*flip=1;return index-1;}return index;
    }
    if(!strcmp(s->type,"cursor"))return index==0?1:0;
    if(s->flip_left&&(index==1||index==5)){*flip=1;return index-1;}
    return index;
}

static int make_out_frame(const SpSprite *s,const SpFrame *frame,int mirrored,
                          SpOutFrame *out,char *error,size_t cap){
    int curx=s->origin_x-8;
    int cury=(strcmp(s->mode,"8x16")==0?0:-8)+s->origin_y-8;
    out->count=0;
    for(size_t rev=frame->count;rev>0;rev--){
        const SpTile *t=&frame->tiles[rev-1];
        if(!t->valid)continue;
        int x,y,fx=t->opt_flip_x;
        if(mirrored){
            int anchor=s->canvas_w>8?8:0;
            x=anchor-t->x-curx;y=-t->y-cury;
            curx=anchor-t->x;cury=-t->y;fx=!fx;
        }else{
            x=t->x-curx;y=-t->y-cury;curx=t->x;cury=-t->y;
        }
        if(out->count>=SP_TILES_PER_FRAME||x<-128||x>127||y<-128||y>127||t->tile<0||t->tile>255){
            fail(error,cap,"Compiled metasprite exceeds Game Boy coordinate or tile-index limits");return 0;
        }
        SpOutTile *o=&out->tiles[out->count++];
        o->x=x;o->y=y;o->tile=t->tile;
        o->props=(t->obp1?0x10:0)|(fx?0x20:0)|(t->opt_flip_y?0x40:0)|
                 (t->priority?0x80:0)|(t->palette_index&7)|(t->vram2?0x08:0);
    }
    return 1;
}

static int add_metasprite(SpOutFrame *frames,size_t *count,
                          const SpOutFrame *candidate,size_t *index){
    for(size_t i=0;i<*count;i++){
        if(frames[i].count==candidate->count&&
           memcmp(frames[i].tiles,candidate->tiles,candidate->count*sizeof(SpOutTile))==0){
            *index=i;return 1;
        }
    }
    if(*count>=SP_METASPRITES)return 0;
    frames[*count]=*candidate;*index=(*count)++;
    return 1;
}
static size_t find_sequence(const size_t *ordered,size_t n,const size_t *pattern,size_t m){
    if(m==0)return n?0:(size_t)-1;
    if(m>n)return (size_t)-1;
    for(size_t i=0;i<=n-m;i++){
        size_t j=0;while(j<m&&ordered[i+j]==pattern[j])j++;
        if(j==m)return i;
    }
    return (size_t)-1;
}
static int local_state_index(const SpSprite *s,const char *name){
    for(size_t i=0;i<s->state_count;i++)if(strcmp(s->states[i].name,name)==0)return (int)i;
    return -1;
}
static void comment(FILE *f,const char *label,const char *name){
    fprintf(f,"// %s: ",label);
    for(size_t i=0;name&&name[i];i++){
        unsigned char c=(unsigned char)name[i];
        if(c=='\r'||c=='\n')fputc(' ',f);else if(c<0x20)fputc('_',f);else fputc(c,f);
    }
    fputc('\n',f);
}
static int write_header(const char *root,const SpSprite *s,char *error,size_t cap){
    char dir[SP_PATH],path[SP_PATH],tmp[SP_PATH],guard[SP_TEXT*2];
    if(snprintf(dir,sizeof(dir),"%s/include/data",root)>=(int)sizeof(dir)||!mkdir_tree(dir)||
       snprintf(path,sizeof(path),"%s/%s.h",dir,s->symbol)>=(int)sizeof(path)||
       snprintf(tmp,sizeof(tmp),"%s/%s.h.tmp",dir,s->symbol)>=(int)sizeof(tmp)){
        fail(error,cap,"Could not create generated sprite header path");return 0;
    }
    size_t n=0;
    for(size_t i=0;s->symbol[i]&&n+1<sizeof(guard);i++)guard[n++]=(char)toupper((unsigned char)s->symbol[i]);
    guard[n]=0;
    FILE *f=fopen(tmp,"wb");if(!f){fail(error,cap,"Could not write generated sprite header");return 0;}
    fprintf(f,"#ifndef %s_H\n#define %s_H\n\n",guard,guard);
    comment(f,"SpriteSheet",s->name);
    fprintf(f,"\n#include \"gbs_types.h\"\n\nBANKREF_EXTERN(%s)\nextern const struct spritesheet_t %s;\n\n#endif\n",s->symbol,s->symbol);
    int ok=!ferror(f);if(fclose(f)!=0)ok=0;
    if(!ok||rename(tmp,path)!=0){remove(tmp);fail(error,cap,"Could not finish generated sprite header");return 0;}
    return 1;
}

static int write_source(const char *root,const SpSprite *s,size_t sprite_index,
                        const SpStateName *global_names,size_t global_name_count,
                        char state_refs[SP_GLOBAL_STATES][SP_TEXT],
                        const SpOutFrame *metas,size_t meta_count,
                        const size_t *ordered,size_t ordered_count,
                        const SpOffset *offsets,size_t offset_count,int max_state,
                        const char *tile1,const char *tile2,
                        char *error,size_t cap){
    char dir[SP_PATH],path[SP_PATH],tmp[SP_PATH];
    if(snprintf(dir,sizeof(dir),"%s/src/data",root)>=(int)sizeof(dir)||!mkdir_tree(dir)||
       snprintf(path,sizeof(path),"%s/%s.c",dir,s->symbol)>=(int)sizeof(path)||
       snprintf(tmp,sizeof(tmp),"%s/%s.c.tmp",dir,s->symbol)>=(int)sizeof(tmp)){
        fail(error,cap,"Could not create generated sprite source path");return 0;
    }
    FILE *f=fopen(tmp,"wb");if(!f){fail(error,cap,"Could not write generated sprite C source");return 0;}
    fputs("#pragma bank 255\n",f);comment(f,"SpriteSheet",s->name);
    fputs("\n#include \"gbs_types.h\"\n",f);
    if(tile1[0])fprintf(f,"#include \"data/%s.h\"\n",tile1);
    if(tile2[0])fprintf(f,"#include \"data/%s.h\"\n",tile2);
    fprintf(f,"\nBANKREF(%s)\n\n",s->symbol);

    for(size_t n=0;n<=global_name_count;n++){
        const char *name=n==0?"":global_names[n-1].name;
        int local=local_state_index(s,name);if(local<0)local=0;
        fprintf(f,"#define SPRITE_%lu_%s %d\n",(unsigned long)sprite_index,
                state_refs[n],local*8);
    }
    fputc('\n',f);
    for(size_t m=0;m<meta_count;m++){
        fprintf(f,"const metasprite_t %s_metasprite_%lu[] = {\n    ",s->symbol,(unsigned long)m);
        for(size_t t=0;t<metas[m].count;t++){
            const SpOutTile *v=&metas[m].tiles[t];
            fprintf(f,"{ %d, %d, %d, %d }%s",v->y,v->x,v->tile,v->props,
                    t+1<metas[m].count?", ":"");
            if((t+1)%4==0&&t+1<metas[m].count)fputs("\n    ",f);
        }
        if(metas[m].count)fputc('\n',f);
        fputs("    {metasprite_end}\n};\n\n",f);
    }
    fprintf(f,"const metasprite_t * const %s_metasprites[] = {\n",s->symbol);
    if(!ordered_count)fputs("    NULL\n",f);
    for(size_t i=0;i<ordered_count;i++)
        fprintf(f,"    %s_metasprite_%lu%s\n",s->symbol,(unsigned long)ordered[i],i+1<ordered_count?",":"");
    fputs("};\n\n",f);

    fprintf(f,"const struct animation_t %s_animations[] = {\n",s->symbol);
    for(size_t i=0;i<offset_count;i++)
        fprintf(f,"    { .start = %lu, .end = %lu }%s\n",
                (unsigned long)offsets[i].start,(unsigned long)offsets[i].end,
                i+1<offset_count?",":"");
    fputs("};\n\n",f);

    fprintf(f,"const UWORD %s_animations_lookup[] = {\n",s->symbol);
    for(int i=0;i<=max_state;i++)
        fprintf(f,"    SPRITE_%lu_%s%s\n",(unsigned long)sprite_index,state_refs[i],i<max_state?",":"");
    fputs("};\n\n",f);

    int bw=s->bounds_w?s->bounds_w:16,bh=s->bounds_h?s->bounds_h:16;
    fprintf(f,
        "const struct spritesheet_t %s = {\n"
        "    .n_metasprites = %lu,\n"
        "    .emote_origin = { .x = 0, .y = %d },\n"
        "    .metasprites = %s_metasprites,\n"
        "    .animations = %s_animations,\n"
        "    .animations_lookup = %s_animations_lookup,\n"
        "    .bounds = {\n"
        "        .left = PX_TO_SUBPX(%d),\n"
        "        .bottom = PX_TO_SUBPX(%d) - 1,\n"
        "        .right = PX_TO_SUBPX(%d) - 1,\n"
        "        .top = PX_TO_SUBPX(%d)\n"
        "    },\n"
        "    .tileset = ",
        s->symbol,(unsigned long)ordered_count,-s->canvas_h,
        s->symbol,s->symbol,s->symbol,
        s->bounds_x,s->bounds_y+bh,s->bounds_x+bw,s->bounds_y);
    if(tile1[0])fprintf(f,"TO_FAR_PTR_T(%s)",tile1);else fputs("{ NULL, NULL }",f);
    fputs(",\n    .cgb_tileset = ",f);
    if(tile2[0])fprintf(f,"TO_FAR_PTR_T(%s)",tile2);else fputs("{ NULL, NULL }",f);
    fputs("\n};\n",f);

    int ok=!ferror(f);if(fclose(f)!=0)ok=0;
    if(!ok||rename(tmp,path)!=0){remove(tmp);fail(error,cap,"Could not finish generated sprite C source");return 0;}
    return 1;
}

static int compile_sprite(const SpRef *ref,const char *project_root,
                          const char *default_mode,int color_only,
                          const char *build_root,size_t sprite_index,
                          const SpStateName *global_names,size_t global_name_count,
                          char state_refs[SP_GLOBAL_STATES][SP_TEXT],
                          char *error,size_t cap){
    SpSprite s;
    if(!parse_sprite(ref->resource,default_mode,&s,error,cap))return 0;

    char image_path[SP_PATH];
    int n=s.plugin[0]
        ?snprintf(image_path,sizeof(image_path),"%s/plugins/%s/sprites/%s",project_root,s.plugin,s.filename)
        :snprintf(image_path,sizeof(image_path),"%s/assets/sprites/%s",project_root,s.filename);
    if(n<0||(size_t)n>=sizeof(image_path)){free_sprite(&s);fail(error,cap,"Sprite image path is too long");return 0;}

    uint16_t iw=0,ih=0;uint8_t *image=NULL;char detail[256]="";
    if(!gbs_read_png_sprite_pixels(image_path,&iw,&ih,&image,detail,sizeof(detail))){
        free_sprite(&s);fail(error,cap,detail);return 0;
    }
    if((int)iw!=s.image_w||(int)ih!=s.image_h){
        free(image);free_sprite(&s);fail(error,cap,"Sprite PNG dimensions do not match resource metadata");return 0;
    }
    if(!prepare_tiles(&s,image,error,cap)){free(image);free_sprite(&s);return 0;}
    free(image);

    int th=16;size_t unique_count=0;
    size_t pixel_bytes=(size_t)8*(strcmp(s.mode,"8x8")==0?8u:16u);
    uint8_t *unique=(uint8_t *)calloc(SP_UNIQUE_TILES,pixel_bytes);
    if(!unique){free_sprite(&s);fail(error,cap,"Not enough memory for sprite tile optimisation");return 0;}
    if(!optimise_tiles(&s,unique,&unique_count,&th,error,cap)){
        free(unique);free_sprite(&s);return 0;
    }
    int tile_total=0;char tile1[SP_TEXT]="",tile2[SP_TEXT]="";
    if(!write_tilesets(&s,unique,unique_count,th,color_only,build_root,
                       &tile_total,tile1,sizeof(tile1),tile2,sizeof(tile2),error,cap)){
        free(unique);free_sprite(&s);return 0;
    }

    int bank1=tile_total;
    if(color_only)bank1=th==16?(int)(((unique_count+3u)/4u)*2u):(tile_total+1)/2;
    if(bank1>tile_total)bank1=tile_total;
    for(size_t si=0;si<s.state_count;si++)
        for(size_t ai=0;ai<s.states[si].count;ai++)
            for(size_t fi=0;fi<s.states[si].animations[ai].count;fi++){
                SpFrame *fr=&s.states[si].animations[ai].frames[fi];
                for(size_t ti=0;ti<fr->count;ti++){
                    SpTile *t=&fr->tiles[ti];
                    if(t->valid&&color_only&&t->tile>=bank1){t->vram2=1;t->tile-=bank1;}
                }
            }

    SpOutFrame *metas=(SpOutFrame *)calloc(SP_METASPRITES,sizeof(SpOutFrame));
    size_t *ordered=(size_t *)malloc(SP_ORDERED_FRAMES*sizeof(size_t));
    SpOffset *offsets=(SpOffset *)calloc(SP_STATES*8u,sizeof(SpOffset));
    SpSequence *seq=(SpSequence *)calloc(SP_STATES*8u,sizeof(SpSequence));
    if(!metas||!ordered||!offsets||!seq){
        free(metas);free(ordered);free(offsets);free(seq);free(unique);free_sprite(&s);
        fail(error,cap,"Not enough memory for sprite animation tables");return 0;
    }

    const int engine_order[8]={3,0,2,1,7,4,6,5};
    size_t seq_count=0,meta_count=0;
    for(size_t si=0;si<s.state_count;si++){
        SpState *st=&s.states[si];
        for(int slot=0;slot<8;slot++){
            int flip=0;int ai=map_animation(st,engine_order[slot],&flip);
            SpAnimation *a=(ai>=0&&(size_t)ai<st->count)?&st->animations[ai]:NULL;
            SpSequence *q=&seq[seq_count++];
            if(!a||!a->count)continue;
            q->frames=(size_t *)malloc(a->count*sizeof(size_t));
            if(!q->frames){fail(error,cap,"Not enough memory for sprite animation frame references");goto bad;}
            q->count=a->count;
            for(size_t fi=0;fi<a->count;fi++){
                SpOutFrame out;memset(&out,0,sizeof(out));
                if(!make_out_frame(&s,&a->frames[fi],flip,&out,error,cap))goto bad;
                size_t index=0;
                if(!add_metasprite(metas,&meta_count,&out,&index)){
                    fail(error,cap,"Sprite exceeds the native metasprite count limit");goto bad;
                }
                q->frames[fi]=index;
            }
        }
    }

    size_t ordered_count=0;
    for(size_t i=0;i<seq_count;i++){
        size_t start=find_sequence(ordered,ordered_count,seq[i].frames,seq[i].count);
        if(start==(size_t)-1){
            start=ordered_count;
            if(ordered_count+seq[i].count>SP_ORDERED_FRAMES){
                fail(error,cap,"Sprite animation table exceeds the native sequence limit");goto bad;
            }
            for(size_t j=0;j<seq[i].count;j++)ordered[ordered_count++]=seq[i].frames[j];
        }
        offsets[i].start=start;
        offsets[i].end=start+(seq[i].count?seq[i].count-1:0);
    }

    int max_state=0;
    for(size_t si=0;si<s.state_count;si++){
        for(size_t nstate=0;nstate<=global_name_count;nstate++){
            const char *name=nstate==0?"":global_names[nstate-1].name;
            if(strcmp(s.states[si].name,name)==0&&(int)nstate>max_state)
                max_state=(int)nstate;
        }
    }
    if(!write_header(build_root,&s,error,cap)||
       !write_source(build_root,&s,sprite_index,global_names,global_name_count,
                     state_refs,metas,meta_count,ordered,ordered_count,
                     offsets,seq_count,max_state,tile1,tile2,error,cap))goto bad;

    for(size_t i=0;i<seq_count;i++)free(seq[i].frames);
    free(seq);free(offsets);free(ordered);free(metas);free(unique);free_sprite(&s);
    return 1;
bad:
    for(size_t i=0;i<seq_count;i++)free(seq[i].frames);
    free(seq);free(offsets);free(ordered);free(metas);free(unique);free_sprite(&s);
    return 0;
}

int gbs_compile_project_sprites(const char *project_root,const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error,size_t error_capacity){
    if(!project_root||!project_root[0]||!build_root||!build_root[0]||!report){
        fail(error,error_capacity,"Missing project or generated build path");return 0;
    }
    report->sprites_total=0;report->sprites_compiled=0;report->sprites_failed=0;
    if(error&&error_capacity)error[0]='\0';
    GbsProject *project=(GbsProject *)malloc(sizeof(*project));
    if(!project){fail(error,error_capacity,"Not enough memory for project sprite index");return 0;}
    if(!gbs_project_open(project_root,project)||project->truncated||project->invalid_resource_count){
        free(project);fail(error,error_capacity,"Project resource index is incomplete or contains invalid JSON resources");return 0;
    }

    size_t count=gbs_project_count_type(project,"sprite");
    report->sprites_total=count;
    if(!count){free(project);fail(error,error_capacity,"");return 1;}
    SpRef *refs=(SpRef *)calloc(count,sizeof(SpRef));
    if(!refs){free(project);fail(error,error_capacity,"Not enough memory for sprite ordering");return 0;}
    size_t ref_count=0;
    for(size_t i=0;i<project->resource_count;i++){
        const GbsResource *resource=&project->resources[i];
        if(strcmp(resource->type,"sprite")!=0)continue;
        GbsJsonDocument d={0};
        if(!gbs_json_document_open(&d,resource->path)){
            free(refs);free(project);fail(error,error_capacity,"Could not read sprite symbol");return 0;
        }
        int valid=gbs_json_document_read_string(&d,"/symbol",refs[ref_count].symbol,
                                                 sizeof(refs[ref_count].symbol))&&symbol_ok(refs[ref_count].symbol);
        gbs_json_document_close(&d);
        if(!valid){free(refs);free(project);fail(error,error_capacity,"Sprite resource has an invalid C symbol");return 0;}
        refs[ref_count].resource=resource;ref_count++;
    }
    qsort(refs,ref_count,sizeof(SpRef),cmp_refs);
    for (size_t i = 1; i < ref_count; i++) {
        if (strcmp(refs[i-1].symbol, refs[i].symbol) == 0) {
            free(refs); free(project);
            fail(error, error_capacity, "Sprite resources contain duplicate C symbols");
            report->sprites_failed++;
            return 0;
        }
    }

    char settings[SP_PATH],default_mode[16]="8x16",color_mode[16]="mono";
    if(snprintf(settings,sizeof(settings),"%s/project/settings.gbsres",project_root)>=(int)sizeof(settings)){
        free(refs);free(project);fail(error,error_capacity,"Project settings path is too long");return 0;
    }
    (void)gbs_json_read_string(settings,"spriteMode",default_mode,sizeof(default_mode));
    (void)gbs_json_read_string(settings,"colorMode",color_mode,sizeof(color_mode));
    int color_only=strcmp(color_mode,"color")==0;

    SpStateName names[SP_GLOBAL_STATES];memset(names,0,sizeof(names));
    size_t global_count=0;
    char state_refs[SP_GLOBAL_STATES][SP_TEXT];memset(state_refs,0,sizeof(state_refs));
    if(!collect_states(refs,ref_count,names,&global_count,state_refs,error,error_capacity)){
        free(refs);free(project);report->sprites_failed++;return 0;
    }

    int success=1;
    for(size_t i=0;i<ref_count;i++){
        if(!compile_sprite(&refs[i],project_root,default_mode,color_only,build_root,i,
                           names,global_count,state_refs,error,error_capacity)){
            report->sprites_failed++;success=0;break;
        }
        report->sprites_compiled++;
    }
    free(refs);free(project);
    if(!success)return 0;
    if(report->sprites_compiled!=report->sprites_total){
        fail(error,error_capacity,"Sprite compile count does not match indexed sprite resources");return 0;
    }
    fail(error,error_capacity,"");
    return 1;
}

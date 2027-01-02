#include "settings_editor.h"
#include "project_model.h"
#include <stdio.h>
#include <string.h>

static const char *modes[]={"mono","color"};
static const char *carts[]={"mbc5","mbc3"};
static const char *directions[]={"down","up","left","right"};
static const char *scene_types[]={"TOPDOWN","PLATFORM","ADVENTURE","SHMUP","POINTNCLICK","LOGO"};
static const char *fields[]={"Game title","Author","Cartridge mapper","Color mode","Start direction","Start move speed","Start animation speed","Default scene type","Compiler preset","ROM filename"};
static void read_settings(const char *root,char *title,char *author,char *cart,
                          char *mode,char *direction,int *move,int *anim,
                          char *scene,int *preset,char *rom) {
    char path[GBS_MODEL_PATH_CAP];
    snprintf(path,sizeof(path),"%s/project.gbsproj",root);
    gbs_json_read_string(path,"name",title,96);
    gbs_json_read_string(path,"author",author,96);
    snprintf(path,sizeof(path),"%s/project/settings.gbsres",root);
    gbs_json_read_string(path,"cartType",cart,16);
    gbs_json_read_string(path,"colorMode",mode,16);
    gbs_json_read_string(path,"startDirection",direction,16);
    gbs_json_read_integer(path,"startMoveSpeed",move);
    gbs_json_read_integer(path,"startAnimSpeed",anim);
    gbs_json_read_string(path,"defaultSceneTypeId",scene,24);
    gbs_json_read_integer(path,"compilerPreset",preset);
    gbs_json_read_string(path,"romFilename",rom,64);
}
static void draw_settings(PrintConsole *top, PrintConsole *bottom,
                           const char *title, const char *author,
                           const char *cart, const char *mode,
                           const char *direction, int move, int anim,
                           const char *scene, int preset, const char *rom,
                           int field, const char *message) {
    consoleSelect(top); consoleClear();
    printf("GB STUDIO - PROJECT SETTINGS\n\n");
    printf("Title: %.38s\nAuthor: %.39s\nMapper: %s\nColor: %s\n",
           title, author, cart, mode);
    printf("Start direction: %s\nMove speed: %d\nAnimation speed: %d\n",
           direction, move, anim);
    printf("Default scene: %s\nCompiler preset: %d\nROM filename: %.38s\n",
           scene, preset, rom);
    consoleSelect(bottom); consoleClear();
    printf("PROJECT SETTINGS\n\n");
    for(int i=0;i<10;i++) printf("%s %s\n", i==field?">":" ", fields[i]);
    printf("\n%.46s\n\nUP/DOWN: select\nA: edit/save   B: return", message);
}
void run_settings_editor(const char *root,PrintConsole *top,PrintConsole *bottom) {
    char title[96]="",author[96]="",cart[16]="mbc5",mode[16]="mono";
    char direction[16]="down",scene[24]="TOPDOWN",rom[64]="";
    int move=1,anim=15,preset=3000,field=0;
    char project_file[GBS_MODEL_PATH_CAP],settings_file[GBS_MODEL_PATH_CAP];
    snprintf(project_file,sizeof(project_file),"%s/project.gbsproj",root);
    snprintf(settings_file,sizeof(settings_file),"%s/project/settings.gbsres",root);
    read_settings(root,title,author,cart,mode,direction,&move,&anim,scene,&preset,rom);
    const char *message="Select a setting and press A to edit.";
    draw_settings(top,bottom,title,author,cart,mode,direction,move,anim,
                  scene,preset,rom,field,message);
    while(aptMainLoop()) {
        hidScanInput(); u32 down=hidKeysDown();
        if(down&KEY_B) break;
        if(down&KEY_UP) field=(field+9)%10;
        if(down&KEY_DOWN) field=(field+1)%10;
        if(down&KEY_A) {
            int ok=0;
            if(field==0||field==1||field==9) {
                static SwkbdState keyboard;
                char edited[96];
                char *target=field==0?title:field==1?author:rom;
                snprintf(edited,sizeof(edited),"%s",target);
                swkbdInit(&keyboard,SWKBD_TYPE_NORMAL,2,sizeof(edited)-1);
                swkbdSetHintText(&keyboard,field==0?"Game title":field==1?"Author":"ROM filename");
                if(swkbdInputText(&keyboard,edited,sizeof(edited))!=SWKBD_BUTTON_NONE) {
                    snprintf(target,field==9?64:96,"%s",edited);
                    ok=gbs_json_write_string(field==9?settings_file:project_file,
                        field==0?"name":field==1?"author":"romFilename",target);
                } else ok=1;
            } else if(field==2) {
                int n=strcmp(cart,carts[0])==0?1:0;
                snprintf(cart,sizeof(cart),"%s",carts[n]);
                ok=gbs_json_write_string(settings_file,"cartType",cart);
            } else if(field==3) {
                int n=strcmp(mode,modes[0])==0?1:0;
                snprintf(mode,sizeof(mode),"%s",modes[n]);
                ok=gbs_json_write_string(settings_file,"colorMode",mode);
            } else if(field==4) {
                int n=0; for(int i=0;i<4;i++)if(strcmp(direction,directions[i])==0)n=i;
                snprintf(direction,sizeof(direction),"%s",directions[(n+1)%4]);
                ok=gbs_json_write_string(settings_file,"startDirection",direction);
            } else if(field==5) {
                move=move>=4?0:move+1;
                ok=gbs_json_write_integer(settings_file,"startMoveSpeed",move);
            } else if(field==6) {
                anim=anim>=30?1:anim+1;
                ok=gbs_json_write_integer(settings_file,"startAnimSpeed",anim);
            } else if(field==7) {
                int n=0;for(int i=0;i<6;i++)if(strcmp(scene,scene_types[i])==0)n=i;
                snprintf(scene,sizeof(scene),"%s",scene_types[(n+1)%6]);
                ok=gbs_json_write_string(settings_file,"defaultSceneTypeId",scene);
            } else {
                preset=preset>=6000?1000:preset+500;
                ok=gbs_json_write_integer(settings_file,"compilerPreset",preset);
            }
            message=ok?"Setting saved to the original GB Studio project file.":"Could not save this setting.";
        }
        if (down) {
            draw_settings(top,bottom,title,author,cart,mode,direction,move,anim,
                          scene,preset,rom,field,message);
        }
        gspWaitForVBlank();
    }
}

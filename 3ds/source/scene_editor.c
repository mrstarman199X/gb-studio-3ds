#include "scene_editor.h"
#include "project_model.h"
#include <stdio.h>
#include <string.h>

#define SCENE_TYPES 6
static const char *scene_types[SCENE_TYPES] = {
    "TOPDOWN", "PLATFORM", "ADVENTURE", "SHMUP", "POINTNCLICK", "LOGO"
};
static const char *field_names[4] = {"Scene name", "Scene type", "Map width", "Map height"};

typedef struct {
    const GbsResource *resource;
    char name[GBS_MODEL_TEXT_CAP];
    char type[32];
    int width, height;
} SceneView;

static int load_scene(SceneView *view) {
    if (!view || !view->resource) return 0;
    if (!gbs_json_read_string(view->resource->path, "name", view->name, sizeof(view->name)))
        snprintf(view->name, sizeof(view->name), "%s", view->resource->name);
    if (!gbs_json_read_string(view->resource->path, "type", view->type, sizeof(view->type)))
        snprintf(view->type, sizeof(view->type), "TOPDOWN");
    if (!gbs_json_read_integer(view->resource->path, "width", &view->width)) view->width = 20;
    if (!gbs_json_read_integer(view->resource->path, "height", &view->height)) view->height = 18;
    return 1;
}
static int save_scene_field(SceneView *view, int field) {
    if (field == 0) return gbs_json_write_string(view->resource->path, "name", view->name);
    if (field == 1) return gbs_json_write_string(view->resource->path, "type", view->type);
    if (field == 2) return gbs_json_write_integer(view->resource->path, "width", view->width);
    if (field == 3) return gbs_json_write_integer(view->resource->path, "height", view->height);
    return 0;
}
static void draw_scene_editor(PrintConsole *top, PrintConsole *bottom,
                              const SceneView *view, size_t index, size_t total,
                              int field, const char *message) {
    consoleSelect(top);
    consoleClear();
    printf("\x1b[1;1HGB STUDIO - SCENE EDITOR");
    printf("\x1b[3;1HScene %lu / %lu", (unsigned long)(index+1), (unsigned long)total);
    printf("\x1b[5;1HName: %.44s", view->name);
    printf("\x1b[7;1HType: %s", view->type);
    printf("\x1b[9;1HMap size: %d x %d tiles", view->width, view->height);
    printf("\x1b[12;1HScene resource: %.33s", view->resource->path);
    printf("\x1b[15;1HScene data remains in GB Studio JSON format.");
    consoleSelect(bottom);
    consoleClear();
    printf("\x1b[1;1HSCENE PROPERTIES");
    for (int i=0;i<4;i++)
        printf("\x1b[%d;2H%s %s", 4+i*2, i==field?">":" ", field_names[i]);
    printf("\x1b[14;1H%s", message);
    printf("\x1b[18;1HUP/DOWN: select scene");
    printf("\x1b[19;1HL/R: select property");
    printf("\x1b[20;1HA: edit   X: decrease");
    printf("\x1b[21;1HY: save   B: exit");
}
void run_scene_editor(const char *project_path, PrintConsole *top,
                      PrintConsole *bottom) {
    GbsProject project;
    if (!gbs_project_open(project_path, &project)) return;
    const GbsResource *scenes[128];
    size_t total=0;
    for (size_t i=0;i<project.resource_count && total<128;i++)
        if (strcmp(project.resources[i].type,"scene")==0)
            scenes[total++]=&project.resources[i];
    if (!total) {
        consoleSelect(bottom); consoleClear();
        printf("This project has no scenes yet.\n");
        printf("Create a scene from the full scene editor when available.");
        gspWaitForVBlank(); svcSleepThread(1000000000LL); return;
    }
    size_t selected=0;
    int field=0;
    SceneView view;
    view.resource=scenes[selected];
    load_scene(&view);
    const char *message="Select a property, edit it, then save.";
    draw_scene_editor(top,bottom,&view,selected,total,field,message);
    while (aptMainLoop()) {
        hidScanInput();
        u32 down=hidKeysDown();
        if (down & KEY_B) break;
        if (down & KEY_UP) {
            selected=(selected+total-1)%total;
            view.resource=scenes[selected]; load_scene(&view);
        }
        if (down & KEY_DOWN) {
            selected=(selected+1)%total;
            view.resource=scenes[selected]; load_scene(&view);
        }
        if (down & KEY_L) field=(field+3)%4;
        if (down & KEY_R) field=(field+1)%4;
        if (down & KEY_A) {
            if (field==0) {
                static SwkbdState keyboard;
                char edited[GBS_MODEL_TEXT_CAP];
                snprintf(edited,sizeof(edited),"%s",view.name);
                swkbdInit(&keyboard,SWKBD_TYPE_NORMAL,2,GBS_MODEL_TEXT_CAP-1);
                swkbdSetHintText(&keyboard,"Scene name");
                swkbdSetValidation(&keyboard,SWKBD_NOTEMPTY_NOTBLANK,0,0);
                if (swkbdInputText(&keyboard,edited,sizeof(edited))!=SWKBD_BUTTON_NONE) {
                    snprintf(view.name,sizeof(view.name),"%s",edited);
                    message=save_scene_field(&view,field)?"Scene name saved.":"Could not save scene name.";
                }
            } else if (field==1) {
                int current=0;
                for(int i=0;i<SCENE_TYPES;i++) if(strcmp(view.type,scene_types[i])==0) current=i;
                snprintf(view.type,sizeof(view.type),"%s",scene_types[(current+1)%SCENE_TYPES]);
                message=save_scene_field(&view,field)?"Scene type saved.":"Could not save scene type.";
            } else {
                int *dimension=field==2?&view.width:&view.height;
                if(*dimension<64) (*dimension)++;
                message=save_scene_field(&view,field)?"Scene dimensions saved.":"Could not save scene dimensions.";
            }
        }
        if (down & KEY_X) {
            if (field==2 || field==3) {
                int *dimension=field==2?&view.width:&view.height;
                if(*dimension>1) (*dimension)--;
                message=save_scene_field(&view,field)?"Scene dimensions saved.":"Could not save scene dimensions.";
            }
        }
        if (down & KEY_Y) {
            message=save_scene_field(&view,field)?"Selected scene property saved.":"Could not save scene property.";
        }
        if (down) draw_scene_editor(top,bottom,&view,selected,total,field,message);
        gspWaitForVBlank();
    }
}

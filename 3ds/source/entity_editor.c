#include "entity_editor.h"
#include "project_model.h"
#include <stdio.h>
#include <string.h>

#define ENTITY_LIMIT 128
#define FIELD_LIMIT 5
static const char *actor_fields[FIELD_LIMIT]={"Name","X position","Y position","Direction","Sprite resource ID"};
static const char *trigger_fields[FIELD_LIMIT]={"Name","X position","Y position","Width","Height"};
static const char *directions[]={"down","up","left","right"};

typedef struct {
    const GbsResource *resource;
    char name[GBS_MODEL_TEXT_CAP];
    char direction[16];
    char sprite_id[GBS_MODEL_TEXT_CAP];
    int x,y,width,height;
} EntityView;

static void read_entity(EntityView *e, const char *type) {
    gbs_json_read_string(e->resource->path,"name",e->name,sizeof(e->name));
    gbs_json_read_integer(e->resource->path,"x",&e->x);
    gbs_json_read_integer(e->resource->path,"y",&e->y);
    if(strcmp(type,"actor")==0) {
        gbs_json_read_string(e->resource->path,"direction",e->direction,sizeof(e->direction));
        gbs_json_read_string(e->resource->path,"spriteSheetId",e->sprite_id,sizeof(e->sprite_id));
    } else {
        gbs_json_read_integer(e->resource->path,"width",&e->width);
        gbs_json_read_integer(e->resource->path,"height",&e->height);
    }
}
static int save_text(EntityView *e,const char *key,const char *value) {
    return gbs_json_write_string(e->resource->path,key,value);
}
static int save_number(EntityView *e,const char *key,int value) {
    return gbs_json_write_integer(e->resource->path,key,value);
}
static void draw_entity_editor(const EntityView *e, const char *type,
                                 int actor, size_t selected, size_t total,
                                 int field, int field_count,
                                 const char *message, PrintConsole *top,
                                 PrintConsole *bottom) {
    consoleSelect(top); consoleClear();
    printf("GB STUDIO - %s EDITOR\n\n",actor?"ACTOR":"TRIGGER");
    printf("Resource %lu / %lu\n", (unsigned long)(selected+1),(unsigned long)total);
    printf("Name: %.40s\nX: %d  Y: %d\n",e->name,e->x,e->y);
    if(actor) printf("Direction: %s\nSprite ID: %.32s\n",e->direction,e->sprite_id);
    else printf("Size: %d x %d tiles\n",e->width,e->height);
    printf("\n%.47s\n",e->resource->path);
    consoleSelect(bottom); consoleClear();
    printf("%s properties\n\n",actor?"ACTOR":"TRIGGER");
    for(int i=0;i<field_count;i++)
        printf("%s %s\n",i==field?">":" ",actor?actor_fields[i]:trigger_fields[i]);
    printf("\n%.45s\n",message);
    printf("\nUP/DOWN: choose   L/R: property\nA: edit/increase   X: decrease\nB: exit");
}
void run_entity_editor(const char *project_path,const char *type,
                       PrintConsole *top,PrintConsole *bottom) {
    GbsProject project;
    if(!gbs_project_open(project_path,&project)) return;
    const GbsResource *items[ENTITY_LIMIT];
    size_t total=0;
    for(size_t i=0;i<project.resource_count && total<ENTITY_LIMIT;i++)
        if(strcmp(project.resources[i].type,type)==0) items[total++]=&project.resources[i];
    if(!total) {
        consoleSelect(bottom); consoleClear();
        printf("No %s resources exist in this project.",type);
        gspWaitForVBlank(); svcSleepThread(900000000LL); return;
    }
    size_t selected=0;
    int field=0;
    EntityView e; memset(&e,0,sizeof(e)); e.resource=items[0];
    read_entity(&e,type);
    const char *message="Edits are written directly to the original .gbsres file.";
    int actor=strcmp(type,"actor")==0;
    int field_count=actor?5:5;
    draw_entity_editor(&e,type,actor,selected,total,field,field_count,
                       message,top,bottom);
    while(aptMainLoop()) {
        hidScanInput();
        u32 down=hidKeysDown();
        if(down&KEY_B) break;
        if(down&KEY_UP) selected=(selected+total-1)%total;
        if(down&KEY_DOWN) selected=(selected+1)%total;
        if(down&(KEY_UP|KEY_DOWN)) {
            memset(&e,0,sizeof(e)); e.resource=items[selected]; read_entity(&e,type);
        }
        if(down&KEY_L) field=(field+field_count-1)%field_count;
        if(down&KEY_R) field=(field+1)%field_count;
        if(down&KEY_A) {
            int ok=0;
            if(field==0 || (actor&&field==4)) {
                static SwkbdState keyboard;
                char edited[GBS_MODEL_TEXT_CAP];
                const char *current=field==0?e.name:e.sprite_id;
                snprintf(edited,sizeof(edited),"%s",current);
                swkbdInit(&keyboard,SWKBD_TYPE_NORMAL,2,GBS_MODEL_TEXT_CAP-1);
                swkbdSetHintText(&keyboard,field==0?"Entity name":"Sprite resource ID");
                if(swkbdInputText(&keyboard,edited,sizeof(edited))!=SWKBD_BUTTON_NONE) {
                    ok=save_text(&e,field==0?"name":"spriteSheetId",edited);
                    if(ok) {
                        if(field==0) snprintf(e.name,sizeof(e.name),"%s",edited);
                        else snprintf(e.sprite_id,sizeof(e.sprite_id),"%s",edited);
                    }
                } else ok=1;
            } else if(actor&&field==3) {
                int current=0;
                for(int i=0;i<4;i++) if(strcmp(e.direction,directions[i])==0) current=i;
                snprintf(e.direction,sizeof(e.direction),"%s",directions[(current+1)%4]);
                ok=save_text(&e,"direction",e.direction);
            } else {
                const char *key;
                int *value;
                if(field==1){key="x";value=&e.x;}
                else if(field==2){key="y";value=&e.y;}
                else if(actor){key="x";value=&e.x;}
                else if(field==3){key="width";value=&e.width;}
                else {key="height";value=&e.height;}
                if(*value<255)(*value)++;
                ok=save_number(&e,key,*value);
            }
            message=ok?"Entity property saved.":"Could not save entity property.";
        }
        if((down&KEY_X) && !(actor&&(field==0||field==3||field==4))) {
            const char *key=NULL; int *value=NULL;
            if(field==1){key="x";value=&e.x;}
            else if(field==2){key="y";value=&e.y;}
            else if(!actor&&field==3){key="width";value=&e.width;}
            else if(!actor&&field==4){key="height";value=&e.height;}
            if(value&&*value>0)(*value)--;
            if(key) message=save_number(&e,key,*value)?"Entity property saved.":"Could not save entity property.";
        }
        if (down) {
            draw_entity_editor(&e,type,actor,selected,total,field,field_count,
                               message,top,bottom);
        }
        gspWaitForVBlank();
    }
}

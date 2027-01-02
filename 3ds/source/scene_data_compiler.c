#include "native_compiler.h"
#include "project_model.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SD_PATH 1024
#define SD_TEXT 96
#define SD_CHILDREN 192

typedef struct {
    char symbol[SD_TEXT], background[SD_TEXT], player_sprite[SD_TEXT], type[24];
    int width, height, left, right, top, bottom, has_init_script, has_player_hit_script;
} SceneRecord;
typedef struct {
    char sprite[SD_TEXT], collision[24], symbol[SD_TEXT];
    int x, y, pixel_coords, direction, anim_speed, pinned, persistent, has_script, has_update_script;
    int bx, by, bw, bh;
    double move_speed;
    unsigned collision_flags;
} ActorRecord;
typedef struct { int x,y,w,h,has_script; char symbol[SD_TEXT]; } TriggerRecord;

static void sd_error(char *out,size_t cap,const char *msg){if(out&&cap)snprintf(out,cap,"%s",msg?msg:"Scene data compile error");}
static int sd_symbol(const char *s){if(!s||!s[0]||!(isalpha((unsigned char)s[0])||s[0]=='_'))return 0;for(size_t i=1;s[i];i++)if(!(isalnum((unsigned char)s[i])||s[i]=='_'))return 0;return 1;}
static int sd_mkdir(const char *path){char b[SD_PATH];size_t n=strlen(path);if(!n||n>=sizeof(b))return 0;memcpy(b,path,n+1);for(size_t i=1;i<n;i++)if(b[i]=='/'){b[i]=0;if(mkdir(b,0777)!=0&&errno!=EEXIST)return 0;b[i]='/';}return mkdir(b,0777)==0||errno==EEXIST;}
static int sd_parent(const char *path,char *out,size_t cap){size_t n=strlen(path);if(!n||n>=cap)return 0;memcpy(out,path,n+1);char *p=strrchr(out,'/');if(!p)return 0;*p=0;return 1;}
static int sd_join_pointer(char *out,size_t cap,const char *base,const char *field){
    int n=snprintf(out,cap,"%s/%s",base?base:"",field);
    return n>=0&&(size_t)n<cap;
}
static int sd_empty_scripts_at(const GbsJsonDocument *d,const char *base,
                               const char *const *fields,size_t n,
                               const char *label,char *err,size_t cap){
    for(size_t i=0;i<n;i++){
        char pointer[160];
        if(!sd_join_pointer(pointer,sizeof(pointer),base,fields[i])){
            sd_error(err,cap,"Script JSON pointer exceeds native limit");return 0;
        }
        GbsJsonValueType t=gbs_json_document_value_type(d,pointer);
        if(t==GBS_JSON_INVALID||t==GBS_JSON_NULL)continue;
        if(t!=GBS_JSON_ARRAY){
            if(err&&cap)snprintf(err,cap,"%s has invalid event data in %s",label,pointer);
            return 0;
        }
        size_t len=0;
        if(!gbs_json_document_array_length(d,pointer,&len)){
            sd_error(err,cap,"Could not inspect event list");return 0;
        }
        if(len){
            if(err&&cap)snprintf(err,cap,"%s has events in %s; native GBVM script compilation is not yet present",label,pointer);
            return 0;
        }
    }
    return 1;
}

static int sd_empty_scripts(const GbsJsonDocument *d,const char *const *fields,size_t n,const char *label,char *err,size_t cap){
    for(size_t i=0;i<n;i++){GbsJsonValueType t=gbs_json_document_value_type(d,fields[i]);if(t==GBS_JSON_INVALID||t==GBS_JSON_NULL)continue;if(t!=GBS_JSON_ARRAY){if(err&&cap)snprintf(err,cap,"%s has invalid event data in %s",label,fields[i]);return 0;}size_t len=0;if(!gbs_json_document_array_length(d,fields[i],&len)){sd_error(err,cap,"Could not inspect event list");return 0;}if(len){if(err&&cap)snprintf(err,cap,"%s has events in %s; native GBVM script compilation is not yet present",label,fields[i]);return 0;}}
    return 1;
}
static int sd_sprite(const GbsProject *p,const char *id,char *symbol,size_t cap,int *bx,int *by,int *bw,int *bh){
    const GbsResource *r=id&&id[0]?gbs_project_find_id(p,id):NULL;if(!r||strcmp(r->type,"sprite")){r=NULL;for(size_t i=0;i<p->resource_count;i++)if(!strcmp(p->resources[i].type,"sprite")){r=&p->resources[i];break;}}if(!r)return 0;
    GbsJsonDocument d={0};if(!gbs_json_document_open(&d,r->path))return 0;int ok=gbs_json_document_read_string(&d,"/symbol",symbol,cap)&&sd_symbol(symbol);*bx=0;*by=0;*bw=16;*bh=16;(void)gbs_json_document_read_integer(&d,"/boundsX",bx);(void)gbs_json_document_read_integer(&d,"/boundsY",by);(void)gbs_json_document_read_integer(&d,"/boundsWidth",bw);(void)gbs_json_document_read_integer(&d,"/boundsHeight",bh);gbs_json_document_close(&d);return ok;
}
static int sd_player_sprite(const GbsProject *p,const char *root,const char *type,char *out,size_t cap){
    char path[SD_PATH],ptr[96],id[SD_TEXT]="";if(snprintf(path,sizeof(path),"%s/project/settings.gbsres",root)>=(int)sizeof(path))return 0;snprintf(ptr,sizeof(ptr),"/defaultPlayerSprites/%s",type);
    if(gbs_json_read_string_path(path,ptr,id,sizeof(id))&&id[0]){const GbsResource *r=gbs_project_find_id(p,id);if(r&&!strcmp(r->type,"sprite")&&gbs_json_read_string_path(r->path,"/symbol",out,cap)&&sd_symbol(out))return 1;}
    for(size_t i=0;i<p->resource_count;i++)if(!strcmp(p->resources[i].type,"sprite"))return gbs_json_read_string_path(p->resources[i].path,"/symbol",out,cap)&&sd_symbol(out);
    return 0;
}
static int sd_scene_record(const GbsProject *p,const char *root,const GbsResource *r,SceneRecord *s,char *err,size_t cap){
    GbsJsonDocument d={0};if(!gbs_json_document_open(&d,r->path)){sd_error(err,cap,"Could not open scene resource");return 0;}
    int ok=gbs_json_document_read_string(&d,"/symbol",s->symbol,sizeof(s->symbol))&&gbs_json_document_read_string(&d,"/type",s->type,sizeof(s->type))&&gbs_json_document_read_integer(&d,"/width",&s->width)&&gbs_json_document_read_integer(&d,"/height",&s->height)&&sd_symbol(s->symbol)&&s->width>0&&s->height>0&&s->width<=255&&s->height<=255;
    const char *types[]={"TOPDOWN","PLATFORM","ADVENTURE","SHMUP","POINTNCLICK","LOGO"};int valid_type=0;for(size_t i=0;i<6;i++)if(!strcmp(s->type,types[i]))valid_type=1;
    if(!ok||!valid_type){gbs_json_document_close(&d);sd_error(err,cap,"Scene has invalid dimensions, symbol, or type");return 0;}
    if(!strcmp(s->type,"LOGO")){s->width=20;s->height=18;}
    static const char *const hit_keys[] = {
        "playerHit1Script", "playerHit2Script", "playerHit3Script"
    };
    s->has_player_hit_script = 0;
    for (size_t i = 0; i < 3; i++) {
        char hit_path[160];
        size_t hit_count = 0;
        if (!sd_join_pointer(hit_path, sizeof(hit_path), "", hit_keys[i])) {
            gbs_json_document_close(&d);
            sd_error(err, cap, "Scene player-hit script path is too long");
            return 0;
        }
        GbsJsonValueType hit_type = gbs_json_document_value_type(&d, hit_path);
        if (hit_type != GBS_JSON_INVALID && hit_type != GBS_JSON_NULL &&
            (hit_type != GBS_JSON_ARRAY ||
             !gbs_json_document_array_length(&d, hit_path, &hit_count))) {
            gbs_json_document_close(&d);
            sd_error(err, cap, "Scene player-hit script data is malformed");
            return 0;
        }
        if (hit_count) s->has_player_hit_script = 1;
    }
    size_t init_count=0;
    if(!gbs_json_document_array_length(&d,"/script",&init_count) &&
       gbs_json_document_value_type(&d,"/script")!=GBS_JSON_INVALID &&
       gbs_json_document_value_type(&d,"/script")!=GBS_JSON_NULL) {
        gbs_json_document_close(&d);sd_error(err,cap,"Scene initialization script is malformed");return 0;
    }
    s->has_init_script=init_count>0;
    if(gbs_json_document_value_type(&d,"/tilemap")==GBS_JSON_OBJECT)snprintf(s->background,sizeof(s->background),"%s_bg",s->symbol);
    else{char id[SD_TEXT]="";if(!gbs_json_document_read_string(&d,"/backgroundId",id,sizeof(id))){gbs_json_document_close(&d);sd_error(err,cap,"Scene is missing its background reference");return 0;}const GbsResource *bg=gbs_project_find_id(p,id);if(!bg||strcmp(bg->type,"background")||!gbs_json_read_string_path(bg->path,"/symbol",s->background,sizeof(s->background))||!sd_symbol(s->background)){gbs_json_document_close(&d);sd_error(err,cap,"Scene references a missing background");return 0;}}
    if(!sd_player_sprite(p,root,s->type,s->player_sprite,sizeof(s->player_sprite))){gbs_json_document_close(&d);sd_error(err,cap,"Scene has no default player sprite resource");return 0;}
    GbsJsonValueType parallax=gbs_json_document_value_type(&d,"/parallax");if(parallax==GBS_JSON_ARRAY){size_t count=0;if(!gbs_json_document_array_length(&d,"/parallax",&count)||count){gbs_json_document_close(&d);sd_error(err,cap,"Scene parallax is not yet supported by native scene-data compiler");return 0;}}
    GbsJsonValueType bounds=gbs_json_document_value_type(&d,"/scrollBounds");if(bounds==GBS_JSON_OBJECT){gbs_json_document_close(&d);sd_error(err,cap,"Custom scroll bounds are not yet supported by native scene-data compiler");return 0;}
    s->left=0;s->top=0;s->right=(s->width>20?s->width-20:0)*8;s->bottom=(s->height>18?s->height-18:0)*8;gbs_json_document_close(&d);return 1;
}
static int sd_read_actor(const GbsProject *p,const GbsJsonDocument *d,
                         const char *base,ActorRecord *a,char *err,size_t cap){
    char script_pointer[192];size_t script_count=0;
    if(!sd_join_pointer(script_pointer,sizeof(script_pointer),base,"script"))return 0;
    GbsJsonValueType script_type=gbs_json_document_value_type(d,script_pointer);
    if(script_type!=GBS_JSON_INVALID&&script_type!=GBS_JSON_NULL &&
       (script_type!=GBS_JSON_ARRAY||!gbs_json_document_array_length(d,script_pointer,&script_count))){
        sd_error(err,cap,"Actor interaction script is malformed");return 0;
    }
    a->has_script=script_count>0;
    if(!sd_join_pointer(script_pointer,sizeof(script_pointer),base,"symbol")||
       !gbs_json_document_read_string(d,script_pointer,a->symbol,sizeof(a->symbol))||
       !sd_symbol(a->symbol)){sd_error(err,cap,"Actor has an invalid GB Studio symbol");return 0;}
    char path[192],id[SD_TEXT]="",coord[16]="tiles",dir[16]="down";
    int ok=1;
#define READ_STR(field,out) do{if(!sd_join_pointer(path,sizeof(path),base,field)||!gbs_json_document_read_string(d,path,out,sizeof(out)))ok=0;}while(0)
#define READ_INT(field,out) do{if(!sd_join_pointer(path,sizeof(path),base,field)||!gbs_json_document_read_integer(d,path,&out))ok=0;}while(0)
#define READ_BOOL(field,out) do{if(!sd_join_pointer(path,sizeof(path),base,field)||!gbs_json_document_read_boolean(d,path,&out))ok=0;}while(0)
    READ_STR("spriteSheetId",id);READ_STR("coordinateType",coord);READ_STR("direction",dir);
    READ_INT("x",a->x);READ_INT("y",a->y);READ_INT("animSpeed",a->anim_speed);
    READ_BOOL("isPinned",a->pinned);READ_BOOL("persistent",a->persistent);
    if(!sd_join_pointer(path,sizeof(path),base,"moveSpeed")||!gbs_json_document_read_number(d,path,&a->move_speed))ok=0;
    a->collision[0]='\0';
    if(sd_join_pointer(path,sizeof(path),base,"collisionGroup"))
        (void)gbs_json_document_read_string(d,path,a->collision,sizeof(a->collision));
    /* GB Studio compiles update scripts separately and collision-group hit
       scripts into the same parameter-dispatched interaction routine. */
    size_t update_count = 0;
    if (!sd_join_pointer(script_pointer, sizeof(script_pointer), base, "updateScript")) return 0;
    GbsJsonValueType update_type = gbs_json_document_value_type(d, script_pointer);
    if (update_type != GBS_JSON_INVALID && update_type != GBS_JSON_NULL &&
        (update_type != GBS_JSON_ARRAY ||
         !gbs_json_document_array_length(d, script_pointer, &update_count))) {
        sd_error(err, cap, "Actor update script is malformed");
        return 0;
    }
    a->has_update_script = update_count > 0;
    if (a->collision[0]) {
        static const char *const hit_keys[] = {"hit1Script", "hit2Script", "hit3Script"};
        for (size_t i = 0; i < 3; i++) {
            size_t hit_count = 0;
            if (!sd_join_pointer(script_pointer, sizeof(script_pointer), base, hit_keys[i]))
                return 0;
            GbsJsonValueType hit_type = gbs_json_document_value_type(d, script_pointer);
            if (hit_type != GBS_JSON_INVALID && hit_type != GBS_JSON_NULL &&
                (hit_type != GBS_JSON_ARRAY ||
                 !gbs_json_document_array_length(d, script_pointer, &hit_count))) {
                sd_error(err, cap, "Actor collision hit script is malformed");
                return 0;
            }
            if (hit_count) a->has_script = 1;
        }
    }
#undef READ_STR
#undef READ_INT
#undef READ_BOOL
    if(!ok||(strcmp(coord,"tiles")&&strcmp(coord,"pixels"))||
       a->move_speed<0||a->move_speed>255||a->anim_speed<0||
       (strcmp(dir,"down")&&strcmp(dir,"left")&&strcmp(dir,"right")&&strcmp(dir,"up"))||
       (a->collision[0]&&strcmp(a->collision,"player")&&strcmp(a->collision,"1")&&
        strcmp(a->collision,"2")&&strcmp(a->collision,"3"))){
        sd_error(err,cap,"Actor coordinates, speed, direction, collision group, or metadata are unsupported");return 0;
    }
    a->pixel_coords=!strcmp(coord,"pixels");
    a->direction=!strcmp(dir,"left")?1:!strcmp(dir,"right")?2:!strcmp(dir,"up")?3:0;
    a->collision_flags=0;
    if(sd_join_pointer(path,sizeof(path),base,"collisionExtraFlags")){
        GbsJsonValueType et=gbs_json_document_value_type(d,path);
        if(et!=GBS_JSON_INVALID&&et!=GBS_JSON_NULL){
            size_t count=0;
            if(et!=GBS_JSON_ARRAY||!gbs_json_document_array_length(d,path,&count)||count>6){
                sd_error(err,cap,"Actor collision extra flags are malformed or exceed six flags");return 0;
            }
            for(size_t i=0;i<count;i++){
                char flag[24]="";
                if(!gbs_json_document_array_read_string(d,path,i,flag,sizeof(flag))){
                    sd_error(err,cap,"Actor collision extra flag is not a string");return 0;
                }
                if(!strcmp(flag,"1"))a->collision_flags|=1u<<0;
                else if(!strcmp(flag,"2"))a->collision_flags|=1u<<1;
                else if(!strcmp(flag,"3"))a->collision_flags|=1u<<2;
                else if(!strcmp(flag,"4"))a->collision_flags|=1u<<3;
                else if(!strcmp(flag,"solid"))a->collision_flags|=1u<<4;
                else if(!strcmp(flag,"platform"))a->collision_flags|=1u<<5;
                else{sd_error(err,cap,"Actor uses an unsupported collision extra flag");return 0;}
            }
        }
    }
    if(!sd_sprite(p,id,a->sprite,sizeof(a->sprite),&a->bx,&a->by,&a->bw,&a->bh)){
        sd_error(err,cap,"Actor references a missing sprite");return 0;
    }
    return 1;
}

static int sd_read_trigger(const GbsJsonDocument *d,const char *base,
                           TriggerRecord *t,char *err,size_t cap){
    char path[192];size_t enter_count=0,leave_count=0;
    if(!sd_join_pointer(path,sizeof(path),base,"script"))return 0;
    GbsJsonValueType enter_type=gbs_json_document_value_type(d,path);
    if(enter_type!=GBS_JSON_INVALID&&enter_type!=GBS_JSON_NULL&&
       (enter_type!=GBS_JSON_ARRAY||!gbs_json_document_array_length(d,path,&enter_count))){sd_error(err,cap,"Trigger interaction script is malformed");return 0;}
    if(!sd_join_pointer(path,sizeof(path),base,"leaveScript"))return 0;
    GbsJsonValueType leave_type=gbs_json_document_value_type(d,path);
    if(leave_type!=GBS_JSON_INVALID&&leave_type!=GBS_JSON_NULL&&
       (leave_type!=GBS_JSON_ARRAY||!gbs_json_document_array_length(d,path,&leave_count))){sd_error(err,cap,"Trigger leave script is malformed");return 0;}
    t->has_script=(enter_count+leave_count)>0;
    if(!sd_join_pointer(path,sizeof(path),base,"symbol")||
       !gbs_json_document_read_string(d,path,t->symbol,sizeof(t->symbol))||
       !sd_symbol(t->symbol)){sd_error(err,cap,"Trigger has an invalid GB Studio symbol");return 0;}
    if(!sd_join_pointer(path,sizeof(path),base,"x")||!gbs_json_document_read_integer(d,path,&t->x)||
       !sd_join_pointer(path,sizeof(path),base,"y")||!gbs_json_document_read_integer(d,path,&t->y)||
       !sd_join_pointer(path,sizeof(path),base,"width")||!gbs_json_document_read_integer(d,path,&t->w)||
       !sd_join_pointer(path,sizeof(path),base,"height")||!gbs_json_document_read_integer(d,path,&t->h)||
       t->x<0||t->y<0||t->w<=0||t->h<=0||t->x+t->w>255||t->y+t->h>255){
        sd_error(err,cap,"Trigger has invalid grid bounds");return 0;
    }
    return 1;
}

static int sd_write_header(const char *root,const char *symbol,const char *type,int array,char *err,size_t cap){
    char dir[SD_PATH],path[SD_PATH],tmp[SD_PATH],guard[SD_TEXT*2];if(snprintf(dir,sizeof(dir),"%s/include/data",root)>=(int)sizeof(dir)||!sd_mkdir(dir)||snprintf(path,sizeof(path),"%s/%s.h",dir,symbol)>=(int)sizeof(path)||snprintf(tmp,sizeof(tmp),"%s/%s.h.tmp",dir,symbol)>=(int)sizeof(tmp)){sd_error(err,cap,"Could not create scene data header path");return 0;}
    size_t n=0;for(size_t i=0;symbol[i]&&n+1<sizeof(guard);i++)guard[n++]=(char)toupper((unsigned char)symbol[i]);guard[n]=0;
    FILE *f=fopen(tmp,"wb");if(!f){sd_error(err,cap,"Could not create scene data header");return 0;}
    fprintf(f,"#ifndef %s_H\n#define %s_H\n\n#include \"gbs_types.h\"\n\nBANKREF_EXTERN(%s)\nextern const %s %s%s;\n\n#endif\n",guard,guard,symbol,type,symbol,array?"[]":"");
    int ok=!ferror(f);if(fclose(f)!=0)ok=0;if(!ok||rename(tmp,path)!=0){remove(tmp);sd_error(err,cap,"Could not finish scene data header");return 0;}return 1;
}
static int sd_write_actor_array(const char *root,const SceneRecord *scene,
                                const GbsProject *p,const GbsResource *scene_resource,
                                size_t count,char *err,size_t cap){
    char symbol[SD_TEXT+16],dir[SD_PATH],path[SD_PATH],tmp[SD_PATH];
    snprintf(symbol,sizeof(symbol),"%s_actors",scene->symbol);
    ActorRecord *actors=count?calloc(count,sizeof(*actors)):NULL;
    if(count&&!actors){sd_error(err,cap,"Not enough memory for scene actors");return 0;}
    GbsJsonDocument d={0};
    if(!gbs_json_document_open(&d,scene_resource->path)){free(actors);sd_error(err,cap,"Could not reopen scene actor data");return 0;}
    for(size_t i=0;i<count;i++){
        char base[48];snprintf(base,sizeof(base),"/actors/%lu",(unsigned long)i);
        if(!sd_read_actor(p,&d,base,&actors[i],err,cap)){gbs_json_document_close(&d);free(actors);return 0;}
    }
    gbs_json_document_close(&d);
    if(snprintf(dir,sizeof(dir),"%s/src/data",root)>=(int)sizeof(dir)||!sd_mkdir(dir)||
       snprintf(path,sizeof(path),"%s/%s.c",dir,symbol)>=(int)sizeof(path)||
       snprintf(tmp,sizeof(tmp),"%s/%s.c.tmp",dir,symbol)>=(int)sizeof(tmp)){
        free(actors);sd_error(err,cap,"Could not create actor array source path");return 0;
    }
    FILE *f=fopen(tmp,"wb");if(!f){free(actors);sd_error(err,cap,"Could not create actor array source");return 0;}
    fprintf(f,"#pragma bank 255\n\n#include \"gbs_types.h\"\n");
    for(size_t i=0;i<count;i++){fprintf(f,"#include \"data/%s.h\"\n",actors[i].sprite);if(actors[i].has_script)fprintf(f,"#include \"data/%s_interact.h\"\n",actors[i].symbol);if(actors[i].has_update_script)fprintf(f,"#include \"data/%s_update.h\"\n",actors[i].symbol);}
    fprintf(f,"\nBANKREF(%s)\nconst struct actor_t %s[] = {\n",symbol,symbol);
    for(size_t i=0;i<count;i++){
        const ActorRecord *a=&actors[i];int factor=a->pixel_coords?1:8;
        const char *direnum=a->direction==1?"DIR_LEFT":a->direction==2?"DIR_RIGHT":a->direction==3?"DIR_UP":"DIR_DOWN";
        fprintf(f,"    { .pos = { .x = PX_TO_SUBPX(%d), .y = PX_TO_SUBPX(%d) },\n",a->x*factor,a->y*factor);
        fprintf(f,"      .bounds = { .left = PX_TO_SUBPX(%d), .bottom = PX_TO_SUBPX(%d) - 1, .right = PX_TO_SUBPX(%d) - 1, .top = PX_TO_SUBPX(%d) },\n",a->bx,a->by+a->bh,a->bx+a->bw,a->by);
        fprintf(f,"      .dir = %s, .sprite = TO_FAR_PTR_T(%s), .move_speed = PX_TO_SUBPX(%.8g), .anim_tick = %d,\n",direnum,a->sprite,a->move_speed,a->anim_speed);
        fputs("      .flags = ",f);fputs(a->pinned?"ACTOR_FLAG_PINNED":"ACTOR_FLAG_COLLISION",f);if(a->persistent)fputs(" | ACTOR_FLAG_PERSISTENT",f);fputs(",\n      .collision_group = ",f);
        if(!strcmp(a->collision,"player"))fputs("COLLISION_GROUP_PLAYER",f);else if(!strcmp(a->collision,"1"))fputs("COLLISION_GROUP_1",f);else if(!strcmp(a->collision,"2"))fputs("COLLISION_GROUP_2",f);else if(!strcmp(a->collision,"3"))fputs("COLLISION_GROUP_3",f);else fputs("COLLISION_GROUP_NONE",f);
        if(a->collision_flags&(1u<<0))fputs(" | COLLISION_GROUP_FLAG_1",f);
        if(a->collision_flags&(1u<<1))fputs(" | COLLISION_GROUP_FLAG_2",f);
        if(a->collision_flags&(1u<<2))fputs(" | COLLISION_GROUP_FLAG_3",f);
        if(a->collision_flags&(1u<<3))fputs(" | COLLISION_GROUP_FLAG_4",f);
        if(a->collision_flags&(1u<<4))fputs(" | COLLISION_GROUP_FLAG_SOLID",f);
        if(a->collision_flags&(1u<<5))fputs(" | COLLISION_GROUP_FLAG_PLATFORM",f);
        if(a->has_script)fprintf(f,", .script = TO_FAR_PTR_T(%s_interact)",a->symbol);
        if(a->has_update_script)fprintf(f,", .script_update = TO_FAR_PTR_T(%s_update)",a->symbol);
        fputs(", .reserve_tiles = 0 },\n",f);
    }
    fputs("};\n",f);int ok=!ferror(f);if(fclose(f)!=0)ok=0;free(actors);
    if(!ok||rename(tmp,path)!=0){remove(tmp);sd_error(err,cap,"Could not finish actor array source");return 0;}return 1;
}

static int sd_write_trigger_array(const char *root,const SceneRecord *scene,
                                  const GbsResource *scene_resource,size_t count,
                                  char *err,size_t cap){
    char symbol[SD_TEXT+16],dir[SD_PATH],path[SD_PATH],tmp[SD_PATH];
    snprintf(symbol,sizeof(symbol),"%s_triggers",scene->symbol);
    TriggerRecord *tr=count?calloc(count,sizeof(*tr)):NULL;
    if(count&&!tr){sd_error(err,cap,"Not enough memory for scene triggers");return 0;}
    GbsJsonDocument d={0};
    if(!gbs_json_document_open(&d,scene_resource->path)){free(tr);sd_error(err,cap,"Could not reopen scene trigger data");return 0;}
    for(size_t i=0;i<count;i++){char base[48];snprintf(base,sizeof(base),"/triggers/%lu",(unsigned long)i);if(!sd_read_trigger(&d,base,&tr[i],err,cap)){gbs_json_document_close(&d);free(tr);return 0;}}
    gbs_json_document_close(&d);
    if(snprintf(dir,sizeof(dir),"%s/src/data",root)>=(int)sizeof(dir)||!sd_mkdir(dir)||
       snprintf(path,sizeof(path),"%s/%s.c",dir,symbol)>=(int)sizeof(path)||
       snprintf(tmp,sizeof(tmp),"%s/%s.c.tmp",dir,symbol)>=(int)sizeof(tmp)){
        free(tr);sd_error(err,cap,"Could not create trigger array path");return 0;
    }
    FILE *f=fopen(tmp,"wb");if(!f){free(tr);sd_error(err,cap,"Could not create trigger array source");return 0;}
    fprintf(f,"#pragma bank 255\n\n#include \"gbs_types.h\"\n",symbol);
    for(size_t i=0;i<count;i++)if(tr[i].has_script)fprintf(f,"#include \"data/%s_interact.h\"\n",tr[i].symbol);
    fprintf(f,"\nBANKREF(%s)\nconst struct trigger_t %s[] = {\n",symbol,symbol);
    for(size_t i=0;i<count;i++){
        fprintf(f,"    { .left = %d, .top = %d, .right = %d, .bottom = %d,",tr[i].x,tr[i].y,tr[i].x+tr[i].w-1,tr[i].y+tr[i].h-1);
        if(tr[i].has_script)fprintf(f," .script = TO_FAR_PTR_T(%s_interact)",tr[i].symbol);
        fprintf(f,", .script_flags = 0 },\n");
    }
    fputs("};\n",f);int ok=!ferror(f);if(fclose(f)!=0)ok=0;free(tr);
    if(!ok||rename(tmp,path)!=0){remove(tmp);sd_error(err,cap,"Could not finish trigger array source");return 0;}return 1;
}

static int sd_write_scene(const char *root,const SceneRecord *s,size_t actors,size_t triggers,char *err,size_t cap){
    char dir[SD_PATH],path[SD_PATH],tmp[SD_PATH],as[SD_TEXT+16],ts[SD_TEXT+16];snprintf(as,sizeof(as),"%s_actors",s->symbol);snprintf(ts,sizeof(ts),"%s_triggers",s->symbol);
    if(snprintf(dir,sizeof(dir),"%s/src/data",root)>=(int)sizeof(dir)||!sd_mkdir(dir)||snprintf(path,sizeof(path),"%s/%s.c",dir,s->symbol)>=(int)sizeof(path)||snprintf(tmp,sizeof(tmp),"%s/%s.c.tmp",dir,s->symbol)>=(int)sizeof(tmp)){sd_error(err,cap,"Could not create scene descriptor path");return 0;}
    FILE *f=fopen(tmp,"wb");if(!f){sd_error(err,cap,"Could not create scene descriptor source");return 0;}
    fprintf(f,"#pragma bank 255\n\n#include \"gbs_types.h\"\n#include \"data/%s.h\"\n#include \"data/%s_collisions.h\"\n#include \"data/scene_palette_map.h\"\n",s->background,s->symbol);
    if(s->has_init_script)fprintf(f,"#include \"data/%s_init.h\"\n",s->symbol);
    if(s->has_player_hit_script)fprintf(f,"#include \"data/%s_p_hit1.h\"\n",s->symbol);
    if(actors)fprintf(f,"#include \"data/%s.h\"\n",as);if(triggers)fprintf(f,"#include \"data/%s.h\"\n",ts);fprintf(f,"#include \"data/%s.h\"\n\nBANKREF(%s)\n\n",s->player_sprite,s->symbol);
    fprintf(f,"const struct scene_t %s = {\n    .width = %d, .height = %d, .type = SCENE_TYPE_%s,\n",s->symbol,s->width,s->height,s->type);
    fprintf(f,"    .background = TO_FAR_PTR_T(%s), .collisions = TO_FAR_PTR_T(%s_collisions),\n",s->background,s->symbol);
    fprintf(f,"    .parallax_rows = { PARALLAX_STEP(0, 0, 0) },\n    .scroll_bounds = { .left = %d, .right = %d, .top = %d, .bottom = %d },\n",s->left,s->right,s->top,s->bottom);
    fprintf(f,"    .palette = TO_FAR_PTR_T(SCENE_BG_PALETTE_%s), .sprite_palette = TO_FAR_PTR_T(SCENE_ACTOR_PALETTE_%s),\n",s->symbol,s->symbol);
    fprintf(f,"    .reserve_tiles = 0, .player_sprite = TO_FAR_PTR_T(%s),\n",s->player_sprite);
    fprintf(f,"    .n_actors = %lu, .n_triggers = %lu, .n_sprites = 0, .n_projectiles = 0,\n",(unsigned long)actors,(unsigned long)triggers);
    if(actors)fprintf(f,"    .actors = TO_FAR_PTR_T(%s),\n",as);if(triggers)fprintf(f,"    .triggers = TO_FAR_PTR_T(%s),\n",ts);
    if(s->has_init_script)fprintf(f,"    .script_init = TO_FAR_PTR_T(%s_init),\n",s->symbol);
    if(s->has_player_hit_script)fprintf(f,"    .script_p_hit1 = TO_FAR_PTR_T(%s_p_hit1),\n",s->symbol);
    fputs("};\n",f);int ok=!ferror(f);if(fclose(f)!=0)ok=0;if(!ok||rename(tmp,path)!=0){remove(tmp);sd_error(err,cap,"Could not finish scene descriptor source");return 0;}return 1;
}

int gbs_compile_project_scene_data(const char *project_root,const char *build_root,
                                   GbsNativeCompileReport *report,char *error,size_t error_capacity){
    if(!project_root||!project_root[0]||!build_root||!build_root[0]||!report){sd_error(error,error_capacity,"Missing project or generated build path");return 0;}
    report->scenes_total=0;report->scenes_compiled=0;report->scenes_failed=0;if(error&&error_capacity)error[0]=0;
    GbsProject *p=malloc(sizeof(*p));if(!p){sd_error(error,error_capacity,"Not enough memory for scene resource index");return 0;}
    if(!gbs_project_open(project_root,p)||p->truncated||p->invalid_resource_count){free(p);sd_error(error,error_capacity,"Project resource index is incomplete or contains invalid resources");return 0;}
    report->scenes_total=gbs_project_count_type(p,"scene");if(!report->scenes_total){free(p);return 1;}
    for(size_t i=0;i<p->resource_count;i++){
        const GbsResource *r=&p->resources[i];if(strcmp(r->type,"scene"))continue;
        report->scenes_failed++;
        SceneRecord scene;if(!sd_scene_record(p,project_root,r,&scene,error,error_capacity)){free(p);return 0;}
        GbsJsonDocument d={0};if(!gbs_json_document_open(&d,r->path)){free(p);sd_error(error,error_capacity,"Could not reopen scene resource");return 0;}
        size_t ac=0,tc=0;
        GbsJsonValueType at=gbs_json_document_value_type(&d,"/actors"),tt=gbs_json_document_value_type(&d,"/triggers");
        if((at!=GBS_JSON_INVALID&&at!=GBS_JSON_NULL&&(at!=GBS_JSON_ARRAY||!gbs_json_document_array_length(&d,"/actors",&ac)))||
           (tt!=GBS_JSON_INVALID&&tt!=GBS_JSON_NULL&&(tt!=GBS_JSON_ARRAY||!gbs_json_document_array_length(&d,"/triggers",&tc)))){
            gbs_json_document_close(&d);free(p);sd_error(error,error_capacity,"Scene actors or triggers field is malformed");return 0;
        }
        gbs_json_document_close(&d);
        if(ac>SD_CHILDREN||tc>SD_CHILDREN){free(p);sd_error(error,error_capacity,"Scene exceeds native actor/trigger count limits");return 0;}
        if((ac&&!sd_write_actor_array(build_root,&scene,p,r,ac,error,error_capacity))||
           (tc&&!sd_write_trigger_array(build_root,&scene,r,tc,error,error_capacity))){free(p);return 0;}
        char as[SD_TEXT+16],ts[SD_TEXT+16];snprintf(as,sizeof(as),"%s_actors",scene.symbol);snprintf(ts,sizeof(ts),"%s_triggers",scene.symbol);
        if((ac&&!sd_write_header(build_root,as,"struct actor_t",1,error,error_capacity))||
           (tc&&!sd_write_header(build_root,ts,"struct trigger_t",1,error,error_capacity))||
           !sd_write_header(build_root,scene.symbol,"struct scene_t",0,error,error_capacity)||
           !sd_write_scene(build_root,&scene,ac,tc,error,error_capacity)){free(p);return 0;}
        report->scenes_failed--;report->scenes_compiled++;
    }
    free(p);sd_error(error,error_capacity,"");return report->scenes_compiled==report->scenes_total;
}

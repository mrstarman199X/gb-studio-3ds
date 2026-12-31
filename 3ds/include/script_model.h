#ifndef GB_STUDIO_SCRIPT_MODEL_H
#define GB_STUDIO_SCRIPT_MODEL_H

#include "project_model.h"
#include <stddef.h>

#define GBS_SCRIPT_MAX_PATH 512
#define GBS_SCRIPT_ID_CAP 64
#define GBS_SCRIPT_COMMAND_CAP 64
#define GBS_SCRIPT_BRANCH_CAP 48
#define GBS_SCRIPT_MAX_EVENTS 8192
#define GBS_SCRIPT_MAX_DEPTH 48

typedef struct {
    char id[GBS_SCRIPT_ID_CAP];
    char command[GBS_SCRIPT_COMMAND_CAP];
    char custom_event_id[GBS_SCRIPT_ID_CAP];
    char branch[GBS_SCRIPT_BRANCH_CAP];
    char path[GBS_SCRIPT_MAX_PATH];
    size_t ordinal;
    size_t parent_ordinal;
    size_t array_index;
    unsigned depth;
    int commented;
    const GbsJsonDocument *document; /* Valid only during the visitor callback. */
} GbsScriptEvent;

typedef int (*GbsScriptEventVisitor)(const GbsScriptEvent *event, void *context);

typedef struct {
    size_t event_count;
    size_t invalid_event_count;
    unsigned maximum_depth;
    int truncated;
    int aborted;
} GbsScriptWalkStats;

typedef struct {
    char resource_type[32];
    char owner_type[32];
    char owner_id[GBS_MODEL_TEXT_CAP];
    char owner_name[GBS_MODEL_TEXT_CAP];
    char script_key[48];
    char pointer[GBS_SCRIPT_MAX_PATH];
    char resource_path[GBS_MODEL_PATH_CAP];
    size_t entity_index;
} GbsScriptSource;

typedef int (*GbsProjectScriptEventVisitor)(
    const GbsScriptSource *source,
    const GbsScriptEvent *event,
    void *context
);

typedef struct {
    size_t resource_count;
    size_t script_count;
    size_t event_count;
    size_t invalid_event_count;
    size_t malformed_field_count;
    size_t unresolved_custom_event_count;
    unsigned maximum_depth;
    int truncated;
    int aborted;
} GbsProjectScriptWalkStats;

/*
 * Walk one GB Studio ScriptEvent[] JSON Pointer (for example "/script").
 * Nested "children" branch arrays are visited depth-first. The callback receives
 * temporary event storage and must copy it if it needs to retain the event.
 */
int gbs_script_walk(const char *resource_path, const char *script_pointer,
                    GbsScriptEventVisitor visitor, void *context,
                    GbsScriptWalkStats *stats);

/*
 * Walk every script-bearing resource in a project using GB Studio's resource
 * layout: scene scripts, embedded actor/trigger scripts, actor/trigger prefabs,
 * and custom-event scripts. The callback receives the owning resource and the
 * JSON Pointer of each script. Custom-event calls are checked for a valid
 * customEventId reference; custom-event bodies are also visited as resources.
 *
 * This is a structural project walk, not yet the GBVM bytecode compiler.
 */
int gbs_project_script_walk(const GbsProject *project,
                            GbsProjectScriptEventVisitor visitor,
                            void *context,
                            GbsProjectScriptWalkStats *stats);

/* Same resource traversal order as GB Studio's used-asset prepass:
 * scene scripts first, followed by actor scripts, then trigger scripts. */
int gbs_project_script_walk_asset_order(
    const GbsProject *project,
    GbsProjectScriptEventVisitor visitor,
    void *context,
    GbsProjectScriptWalkStats *stats
);

#endif

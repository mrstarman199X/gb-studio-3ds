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
    char branch[GBS_SCRIPT_BRANCH_CAP];
    char path[GBS_SCRIPT_MAX_PATH];
    size_t ordinal;
    size_t parent_ordinal;
    size_t array_index;
    unsigned depth;
    int commented;
} GbsScriptEvent;

typedef int (*GbsScriptEventVisitor)(const GbsScriptEvent *event, void *context);

typedef struct {
    size_t event_count;
    size_t invalid_event_count;
    unsigned maximum_depth;
    int truncated;
    int aborted;
} GbsScriptWalkStats;

/*
 * Walk one GB Studio ScriptEvent[] JSON Pointer (for example "/script").
 * Nested "children" branch arrays are visited depth-first. The callback receives
 * temporary event storage and must copy it if it needs to retain the event.
 * Return nonzero from the callback to continue, zero to stop the walk.
 */
int gbs_script_walk(const char *resource_path, const char *script_pointer,
                   GbsScriptEventVisitor visitor, void *context,
                   GbsScriptWalkStats *stats);

#endif

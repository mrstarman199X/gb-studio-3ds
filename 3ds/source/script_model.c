#include "script_model.h"

#include <stdio.h>
#include <string.h>

static int append_path(char *out, size_t capacity, const char *base,
                       const char *segment) {
    size_t used = strlen(base);
    if (used + 1 >= capacity) return 0;
    memcpy(out, base, used);
    out[used++] = '/';
    for (size_t i = 0; segment[i]; i++) {
        if (segment[i] == '~' || segment[i] == '/') {
            if (used + 2 >= capacity) return 0;
            out[used++] = '~';
            out[used++] = segment[i] == '~' ? '0' : '1';
        } else {
            if (used + 1 >= capacity) return 0;
            out[used++] = segment[i];
        }
    }
    out[used] = '\0';
    return 1;
}

static int append_index(char *out, size_t capacity, const char *base,
                        size_t index) {
    size_t used = strlen(base);
    if (used + 2 >= capacity) return 0;
    int written = snprintf(out + used, capacity - used, "/%lu",
                           (unsigned long)index);
    return written >= 0 && (size_t)written < capacity - used;
}

static int walk_array(const GbsJsonDocument *document, const char *array_path,
                      const char *branch, unsigned depth, size_t parent_ordinal,
                      GbsScriptEventVisitor visitor, void *context,
                      GbsScriptWalkStats *stats) {
    if (depth > GBS_SCRIPT_MAX_DEPTH) {
        stats->truncated = 1;
        return 1;
    }

    size_t length = 0;
    if (!gbs_json_document_array_length(document, array_path, &length))
        return 0;

    for (size_t i = 0; i < length; i++) {
        if (stats->event_count >= GBS_SCRIPT_MAX_EVENTS) {
            stats->truncated = 1;
            return 1;
        }

        GbsScriptEvent event;
        memset(&event, 0, sizeof(event));
        event.document = document;
        if (!append_index(event.path, sizeof(event.path), array_path, i)) {
            stats->truncated = 1;
            return 1;
        }
        snprintf(event.branch, sizeof(event.branch), "%s", branch ? branch : "");
        event.ordinal = stats->event_count++;
        event.parent_ordinal = parent_ordinal;
        event.array_index = i;
        event.depth = depth;
        if (depth > stats->maximum_depth) stats->maximum_depth = depth;

        char id_path[GBS_SCRIPT_MAX_PATH];
        int has_id = append_path(id_path, sizeof(id_path), event.path, "id") &&
            gbs_json_document_read_string(
                document, id_path, event.id, sizeof(event.id));
        char field_path[GBS_SCRIPT_MAX_PATH];
        if (!append_path(field_path, sizeof(field_path), event.path, "command")) {
            stats->truncated = 1;
            return 1;
        }
        int has_command = gbs_json_document_read_string(
            document, field_path, event.command, sizeof(event.command));
        if (!has_id || !event.id[0] || !has_command || !event.command[0])
            stats->invalid_event_count++;

        char args_path[GBS_SCRIPT_MAX_PATH];
        char comment_path[GBS_SCRIPT_MAX_PATH];
        if (append_path(args_path, sizeof(args_path), event.path, "args")) {
            if (append_path(comment_path, sizeof(comment_path), args_path, "__comment")) {
                int commented = 0;
                if (gbs_json_document_read_boolean(document, comment_path, &commented))
                    event.commented = commented;
            }
            char custom_event_path[GBS_SCRIPT_MAX_PATH];
            if (append_path(custom_event_path, sizeof(custom_event_path),
                            args_path, "customEventId")) {
                (void)gbs_json_document_read_string(
                    document, custom_event_path, event.custom_event_id,
                    sizeof(event.custom_event_id));
            }
        }

        if (visitor && !visitor(&event, context)) {
            stats->aborted = 1;
            return 0;
        }

        /* GB Studio's compiler omits an event and its children when commented. */
        if (event.commented) continue;

        char children_path[GBS_SCRIPT_MAX_PATH];
        if (!append_path(children_path, sizeof(children_path), event.path, "children") ||
            gbs_json_document_value_type(document, children_path) != GBS_JSON_OBJECT)
            continue;

        size_t branches = 0;
        if (!gbs_json_document_object_length(document, children_path, &branches))
            continue;
        for (size_t b = 0; b < branches; b++) {
            char branch_name[GBS_SCRIPT_BRANCH_CAP];
            if (!gbs_json_document_object_read_key(
                    document, children_path, b, branch_name, sizeof(branch_name))) {
                stats->invalid_event_count++;
                continue;
            }
            char branch_path[GBS_SCRIPT_MAX_PATH];
            if (!append_path(branch_path, sizeof(branch_path), children_path, branch_name)) {
                stats->truncated = 1;
                return 1;
            }
            if (gbs_json_document_value_type(document, branch_path) != GBS_JSON_ARRAY)
                continue;
            if (!walk_array(document, branch_path, branch_name, depth + 1,
                            event.ordinal, visitor, context, stats))
                return 0;
            if (stats->truncated || stats->aborted) return !stats->aborted;
        }
    }
    return 1;
}

static void merge_walk_stats(GbsProjectScriptWalkStats *total,
                             const GbsScriptWalkStats *one) {
    total->event_count += one->event_count;
    total->invalid_event_count += one->invalid_event_count;
    if (one->maximum_depth > total->maximum_depth)
        total->maximum_depth = one->maximum_depth;
    if (one->truncated) total->truncated = 1;
    if (one->aborted) total->aborted = 1;
}

int gbs_script_walk(const char *resource_path, const char *script_pointer,
                    GbsScriptEventVisitor visitor, void *context,
                    GbsScriptWalkStats *stats) {
    if (!resource_path || !script_pointer || !stats) return 0;
    memset(stats, 0, sizeof(*stats));
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource_path)) return 0;
    if (gbs_json_document_value_type(&document, script_pointer) != GBS_JSON_ARRAY) {
        gbs_json_document_close(&document);
        return 0;
    }
    int ok = walk_array(&document, script_pointer, "", 0, (size_t)-1,
                        visitor, context, stats);
    gbs_json_document_close(&document);
    return ok;
}

typedef struct {
    const GbsProject *project;
    const GbsScriptSource *source;
    GbsProjectScriptEventVisitor visitor;
    void *visitor_context;
    GbsProjectScriptWalkStats *stats;
} ProjectWalkBridge;

static int project_event_bridge(const GbsScriptEvent *event, void *context) {
    ProjectWalkBridge *bridge = (ProjectWalkBridge *)context;
    if (strcmp(event->command, "EVENT_CALL_CUSTOM_EVENT") == 0) {
        const GbsResource *target = event->custom_event_id[0]
            ? gbs_project_find_id(bridge->project, event->custom_event_id)
            : NULL;
        if (!target || strcmp(target->type, "script") != 0)
            bridge->stats->unresolved_custom_event_count++;
    }
    if (bridge->visitor)
        return bridge->visitor(bridge->source, event, bridge->visitor_context);
    return 1;
}

static int walk_project_pointer(const GbsProject *project,
                                const GbsResource *resource,
                                GbsJsonDocument *document,
                                const char *owner_type,
                                const char *owner_id,
                                const char *owner_name,
                                const char *script_key,
                                const char *pointer,
                                size_t entity_index,
                                GbsProjectScriptEventVisitor visitor,
                                void *context,
                                GbsProjectScriptWalkStats *stats) {
    GbsJsonValueType value_type =
        gbs_json_document_value_type(document, pointer);
    if (value_type == GBS_JSON_INVALID) return 1;
    if (value_type != GBS_JSON_ARRAY) {
        stats->malformed_field_count++;
        return 1;
    }

    GbsScriptSource source;
    memset(&source, 0, sizeof(source));
    snprintf(source.resource_type, sizeof(source.resource_type), "%s", resource->type);
    snprintf(source.owner_type, sizeof(source.owner_type), "%s", owner_type);
    snprintf(source.owner_id, sizeof(source.owner_id), "%s", owner_id ? owner_id : "");
    snprintf(source.owner_name, sizeof(source.owner_name), "%s",
             owner_name ? owner_name : "");
    snprintf(source.script_key, sizeof(source.script_key), "%s", script_key);
    snprintf(source.pointer, sizeof(source.pointer), "%s", pointer);
    snprintf(source.resource_path, sizeof(source.resource_path), "%s", resource->path);
    source.entity_index = entity_index;

    GbsScriptWalkStats one;
    memset(&one, 0, sizeof(one));
    ProjectWalkBridge bridge = {
        project, &source, visitor, context, stats
    };
    stats->script_count++;
    int ok = walk_array(document, pointer, "", 0, (size_t)-1,
                        project_event_bridge, &bridge, &one);
    merge_walk_stats(stats, &one);
    return ok;
}

static int read_owner_fields(const GbsJsonDocument *document,
                             const char *base_pointer,
                             char *id, size_t id_capacity,
                             char *name, size_t name_capacity) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    id[0] = '\0';
    name[0] = '\0';
    if (append_path(pointer, sizeof(pointer), base_pointer, "id"))
        (void)gbs_json_document_read_string(
            document, pointer, id, id_capacity);
    if (append_path(pointer, sizeof(pointer), base_pointer, "name"))
        (void)gbs_json_document_read_string(
            document, pointer, name, name_capacity);
    return 1;
}

static int walk_resource_fields(const GbsProject *project,
                                const GbsResource *resource,
                                GbsJsonDocument *document,
                                const char *owner_type,
                                const char *owner_id,
                                const char *owner_name,
                                const char *const *keys,
                                size_t key_count,
                                const char *base_pointer,
                                size_t entity_index,
                                GbsProjectScriptEventVisitor visitor,
                                void *context,
                                GbsProjectScriptWalkStats *stats) {
    for (size_t i = 0; i < key_count; i++) {
        char pointer[GBS_SCRIPT_MAX_PATH];
        if (!append_path(pointer, sizeof(pointer), base_pointer, keys[i])) {
            stats->truncated = 1;
            return 1;
        }
        if (!walk_project_pointer(project, resource, document, owner_type,
                                  owner_id, owner_name, keys[i], pointer,
                                  entity_index, visitor, context, stats))
            return 0;
        if (stats->aborted || stats->truncated) return !stats->aborted;
    }
    return 1;
}

static int walk_embedded_entities(const GbsProject *project,
                                  const GbsResource *resource,
                                  GbsJsonDocument *document,
                                  const char *array_key,
                                  const char *owner_type,
                                  const char *const *script_keys,
                                  size_t script_key_count,
                                  GbsProjectScriptEventVisitor visitor,
                                  void *context,
                                  GbsProjectScriptWalkStats *stats) {
    char array_pointer[GBS_SCRIPT_MAX_PATH];
    snprintf(array_pointer, sizeof(array_pointer), "/%s", array_key);
    GbsJsonValueType type =
        gbs_json_document_value_type(document, array_pointer);
    if (type == GBS_JSON_INVALID) return 1;
    if (type != GBS_JSON_ARRAY) {
        stats->malformed_field_count++;
        return 1;
    }

    size_t count = 0;
    if (!gbs_json_document_array_length(document, array_pointer, &count)) {
        stats->malformed_field_count++;
        return 1;
    }
    for (size_t i = 0; i < count; i++) {
        char entity_pointer[GBS_SCRIPT_MAX_PATH];
        if (!append_index(entity_pointer, sizeof(entity_pointer), array_pointer, i)) {
            stats->truncated = 1;
            return 1;
        }
        char id[GBS_MODEL_TEXT_CAP], name[GBS_MODEL_TEXT_CAP];
        read_owner_fields(document, entity_pointer, id, sizeof(id), name, sizeof(name));
        if (!walk_resource_fields(project, resource, document, owner_type,
                                  id, name, script_keys, script_key_count,
                                  entity_pointer, i, visitor, context, stats))
            return 0;
        if (stats->aborted || stats->truncated) return !stats->aborted;
    }
    return 1;
}

static int project_script_walk_internal(const GbsProject *project,
                                        GbsProjectScriptEventVisitor visitor,
                                        void *context,
                                        GbsProjectScriptWalkStats *stats,
                                        int desktop_asset_order) {
    static const char *const scene_start_keys[] = { "script" };
    static const char *const scene_hit_keys[] = {
        "playerHit1Script", "playerHit2Script", "playerHit3Script"
    };
    static const char *const actor_start_keys[] = { "startScript" };
    static const char *const actor_other_keys[] = {
        /* Compile the actor update routine first, then keep collision-group
           scripts adjacent so they can share the interaction dispatcher. */
        "updateScript", "script", "hit1Script", "hit2Script", "hit3Script"
    };
    static const char *const actor_keys[] = {
        "script", "startScript", "updateScript",
        "hit1Script", "hit2Script", "hit3Script"
    };
    static const char *const trigger_keys[] = {
        "script", "leaveScript"
    };
    static const char *const custom_event_keys[] = { "script" };

    if (!project || !stats) return 0;
    memset(stats, 0, sizeof(*stats));
    if (project->truncated) stats->truncated = 1;

    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = gbs_project_resource(project, i);
        if (!resource) continue;

        const char *owner_type = NULL;
        const char *const *keys = NULL;
        size_t key_count = 0;
        if (strcmp(resource->type, "scene") == 0) {
            owner_type = "scene";
            keys = scene_start_keys;
            key_count = sizeof(scene_start_keys) / sizeof(scene_start_keys[0]);
        } else if (strcmp(resource->type, "actor") == 0 ||
                   strcmp(resource->type, "actorPrefab") == 0) {
            owner_type = strcmp(resource->type, "actor") == 0 ? "actor" : "actorPrefab";
            keys = actor_keys;
            key_count = sizeof(actor_keys) / sizeof(actor_keys[0]);
        } else if (strcmp(resource->type, "trigger") == 0 ||
                   strcmp(resource->type, "triggerPrefab") == 0) {
            owner_type = strcmp(resource->type, "trigger") == 0 ? "trigger" : "triggerPrefab";
            keys = trigger_keys;
            key_count = sizeof(trigger_keys) / sizeof(trigger_keys[0]);
        } else if (strcmp(resource->type, "script") == 0) {
            owner_type = "customEvent";
            keys = custom_event_keys;
            key_count = sizeof(custom_event_keys) / sizeof(custom_event_keys[0]);
        } else {
            continue;
        }

        stats->resource_count++;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            stats->malformed_field_count++;
            continue;
        }

        int ok = 1;
        if (strcmp(resource->type, "scene") == 0) {
            if (desktop_asset_order) {
                static const char *const desktop_scene_keys[] = {
                    "script", "playerHit1Script", "playerHit2Script", "playerHit3Script"
                };
                ok = walk_resource_fields(
                    project, resource, &document, owner_type,
                    resource->id, resource->name,
                    desktop_scene_keys,
                    sizeof(desktop_scene_keys) / sizeof(desktop_scene_keys[0]),
                    "", (size_t)-1, visitor, context, stats);
                if (ok && !stats->aborted && !stats->truncated) {
                    ok = walk_embedded_entities(
                        project, resource, &document, "actors", "actor",
                        actor_keys, sizeof(actor_keys) / sizeof(actor_keys[0]),
                        visitor, context, stats);
                }
                if (ok && !stats->aborted && !stats->truncated) {
                    ok = walk_embedded_entities(
                        project, resource, &document, "triggers", "trigger",
                        trigger_keys, sizeof(trigger_keys) / sizeof(trigger_keys[0]),
                        visitor, context, stats);
                }
            } else {
                /* GB Studio concatenates actor start scripts before the scene script. */
                ok = walk_embedded_entities(
                    project, resource, &document, "actors", "actor",
                    actor_start_keys, sizeof(actor_start_keys) / sizeof(actor_start_keys[0]),
                    visitor, context, stats);
                if (ok && !stats->aborted && !stats->truncated) {
                    ok = walk_resource_fields(
                        project, resource, &document, owner_type,
                        resource->id, resource->name,
                        scene_start_keys, sizeof(scene_start_keys) / sizeof(scene_start_keys[0]),
                        "", (size_t)-1, visitor, context, stats);
                }
                if (ok && !stats->aborted && !stats->truncated) {
                    ok = walk_resource_fields(
                        project, resource, &document, owner_type,
                        resource->id, resource->name,
                        scene_hit_keys, sizeof(scene_hit_keys) / sizeof(scene_hit_keys[0]),
                        "", (size_t)-1, visitor, context, stats);
                }
                if (ok && !stats->aborted && !stats->truncated) {
                    ok = walk_embedded_entities(
                        project, resource, &document, "actors", "actor",
                        actor_other_keys, sizeof(actor_other_keys) / sizeof(actor_other_keys[0]),
                        visitor, context, stats);
                }
                if (ok && !stats->aborted && !stats->truncated) {
                    ok = walk_embedded_entities(
                        project, resource, &document, "triggers", "trigger",
                        trigger_keys, sizeof(trigger_keys) / sizeof(trigger_keys[0]),
                        visitor, context, stats);
                }
            }
        } else {
            ok = walk_resource_fields(
                project, resource, &document, owner_type,
                resource->id, resource->name, keys, key_count, "",
                (size_t)-1, visitor, context, stats);
        }
        gbs_json_document_close(&document);
        if (!ok || stats->aborted) {
            stats->aborted = 1;
            return 0;
        }
        if (stats->truncated) return 1;
    }
    return 1;
}

int gbs_project_script_walk(const GbsProject *project,
                            GbsProjectScriptEventVisitor visitor,
                            void *context,
                            GbsProjectScriptWalkStats *stats) {
    return project_script_walk_internal(project, visitor, context, stats, 0);
}

int gbs_project_script_walk_asset_order(
    const GbsProject *project,
    GbsProjectScriptEventVisitor visitor,
    void *context,
    GbsProjectScriptWalkStats *stats
) {
    return project_script_walk_internal(project, visitor, context, stats, 1);
}

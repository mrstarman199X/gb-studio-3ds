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
        return 1;

    for (size_t i = 0; i < length; i++) {
        if (stats->event_count >= GBS_SCRIPT_MAX_EVENTS) {
            stats->truncated = 1;
            return 1;
        }

        GbsScriptEvent event;
        memset(&event, 0, sizeof(event));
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
        (void)has_id;

        char args_path[GBS_SCRIPT_MAX_PATH];
        char comment_path[GBS_SCRIPT_MAX_PATH];
        if (append_path(args_path, sizeof(args_path), event.path, "args") &&
            append_path(comment_path, sizeof(comment_path), args_path, "__comment")) {
            int commented = 0;
            if (gbs_json_document_read_boolean(document, comment_path, &commented))
                event.commented = commented;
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

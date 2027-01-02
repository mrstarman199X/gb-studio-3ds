#include "native_compiler.h"
#include "project_model.h"
#include "script_model.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SC_PATH_CAP 1024
#define SC_TEXT_CAP 128
#define SC_BODY_LIMIT (256u * 1024u)

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} ScBuffer;

typedef struct {
    char id[GBS_MODEL_TEXT_CAP];
    char symbol[SC_TEXT_CAP];
    size_t offset;
    size_t length;
    int is_array;
    int used;
} ScVariable;

typedef struct {
    char id[GBS_MODEL_TEXT_CAP];
    char symbol[SC_TEXT_CAP];
    int value;
} ScConstant;

typedef struct {
    char symbol[SC_TEXT_CAP];
} ScSoundDependency;

typedef struct {
    char symbol[SC_TEXT_CAP];
} ScEmittedSymbol;

typedef struct {
    unsigned parent_depth;
    size_t parent_ordinal;
    char true_label[SC_TEXT_CAP];
    char false_label[SC_TEXT_CAP];
    char end_label[SC_TEXT_CAP];
    int is_loop;
    int is_param;
    int true_branch_started;
    int false_branch_started;
} ScConditionalFrame;

typedef struct {
    char build_root[SC_PATH_CAP];
    char current_key[SC_PATH_CAP];
    char current_segment_key[SC_PATH_CAP];
    char current_parameter_end_label[SC_TEXT_CAP];
    char current_symbol[SC_TEXT_CAP];
    ScBuffer body;
    int current_open;
    int current_lock;
    int current_return_far;
    int current_loop;
    int source_parameter_active;
    int has_wait_local;
    int has_random_local;
    int has_camera_local;
    int has_camera_move_local;
    int has_camera_dependency;
    int has_array_local;
    int has_actor_local;
    int has_actor_bounds_local;
    int has_param_local;
    int has_wait_call;
    int has_fade_dependency;
    int has_text_dependency;
    int has_overlay_dependency;
    int has_camera_settings_dependency;
    int has_scene_update_dependency;
    ScVariable *variables;
    size_t variable_count;
    size_t variable_capacity;
    ScConstant *constants;
    size_t constant_count;
    ScConstant *states;
    size_t state_count;
    size_t next_variable_offset;
    int current_scene_auto_fade;
    int current_scene_auto_fade_speed;
    int current_scene_manual_fade;
    char default_sprite_mode[16];
    const GbsProject *project;
    GbsScriptSource current_source;
    const GbsScriptEvent *current_event;
    unsigned next_sfx_index;
    ScSoundDependency sound_dependencies[64];
    size_t sound_dependency_count;
    ScEmittedSymbol *emitted_symbols;
    ScEmittedSymbol asset_dependencies[64];
    size_t asset_dependency_count;
    ScEmittedSymbol script_dependencies[64];
    size_t script_dependency_count;
    ScConditionalFrame conditional_stack[GBS_SCRIPT_MAX_DEPTH + 1];
    size_t conditional_depth;
    size_t emitted_symbol_count;
    size_t emitted_symbol_capacity;
    size_t compiled_count;
    char error[512];
} ScContext;

static void set_error(char *out, size_t cap, const char *message) {
    if (out && cap) snprintf(out, cap, "%s", message ? message : "GBVM script compiler error");
}

static int safe_symbol(const char *value) {
    if (!value || !value[0] ||
        !(isalpha((unsigned char)value[0]) || value[0] == '_')) return 0;
    for (size_t i = 1; value[i]; i++) {
        if (!(isalnum((unsigned char)value[i]) || value[i] == '_')) return 0;
    }
    return 1;
}

static int append_pointer(char *out, size_t cap,
                          const char *base, const char *segment) {
    size_t used = strlen(base);
    if (used + 1 >= cap) return 0;
    memcpy(out, base, used);
    out[used++] = '/';
    for (size_t i = 0; segment[i]; i++) {
        if (segment[i] == '~' || segment[i] == '/') {
            if (used + 2 >= cap) return 0;
            out[used++] = '~';
            out[used++] = segment[i] == '~' ? '0' : '1';
        } else {
            if (used + 1 >= cap) return 0;
            out[used++] = segment[i];
        }
    }
    out[used] = '\0';
    return 1;
}

static int buffer_append(ScBuffer *buffer, const char *format, ...) {
    if (!buffer || !format) return 0;
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    int needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return 0;
    }
    size_t required = buffer->length + (size_t)needed + 1u;
    if (required > SC_BODY_LIMIT) {
        va_end(args);
        return 0;
    }
    if (required > buffer->capacity) {
        size_t next = buffer->capacity ? buffer->capacity : 512u;
        while (next < required) {
            if (next > SC_BODY_LIMIT / 2u) {
                next = SC_BODY_LIMIT;
                break;
            }
            next *= 2u;
        }
        char *grown = (char *)realloc(buffer->data, next);
        if (!grown) {
            va_end(args);
            return 0;
        }
        buffer->data = grown;
        buffer->capacity = next;
    }
    (void)vsnprintf(buffer->data + buffer->length,
                    buffer->capacity - buffer->length, format, args);
    va_end(args);
    buffer->length += (size_t)needed;
    return 1;
}

static int mkdir_tree(const char *path) {
    char copy[SC_PATH_CAP];
    size_t length = strlen(path);
    if (!length || length >= sizeof(copy)) return 0;
    memcpy(copy, path, length + 1);
    for (size_t i = 1; i < length; i++) {
        if (copy[i] == '/') {
            copy[i] = '\0';
            if (mkdir(copy, 0777) != 0 && errno != EEXIST) return 0;
            copy[i] = '/';
        }
    }
    if (mkdir(copy, 0777) != 0 && errno != EEXIST) return 0;
    return 1;
}

static int path_join(char *out, size_t cap, const char *a, const char *b) {
    int n = snprintf(out, cap, "%s%s%s", a, (a[0] && a[strlen(a)-1] == '/') ? "" : "/", b);
    return n >= 0 && (size_t)n < cap;
}

static void to_asm_symbol(const char *input, char *output, size_t capacity) {
    size_t used = 0;
    if (!capacity) return;
    for (size_t i = 0; input && input[i] && used + 1 < capacity; i++) {
        unsigned char c = (unsigned char)input[i];
        output[used++] = (char)(isalnum(c) ? toupper(c) : '_');
    }
    output[used] = '\0';
}

static int append_index(char *out, size_t cap,
                        const char *base, size_t index) {
    size_t used = strlen(base);
    if (used + 2 >= cap) return 0;
    int n = snprintf(out + used, cap - used, "/%lu", (unsigned long)index);
    return n >= 0 && (size_t)n < cap - used;
}

static int read_field_string(const GbsJsonDocument *document,
                             const char *base, const char *key,
                             char *out, size_t capacity) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    return append_pointer(pointer, sizeof(pointer), base, key) &&
           gbs_json_document_read_string(document, pointer, out, capacity);
}

static int load_project_variables(const GbsProject *project, ScContext *ctx) {
    const GbsResource *resource = NULL;
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *candidate = &project->resources[i];
        if (strcmp(candidate->type, "variables") == 0) {
            if (resource) {
                snprintf(ctx->error, sizeof(ctx->error),
                         "Project contains multiple variables resources");
                return 0;
            }
            resource = candidate;
        }
    }
    if (!resource) return 1;

    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not read project variables resource");
        return 0;
    }

    size_t variables = 0, constants = 0;
    if (!gbs_json_document_array_length(&document, "/variables", &variables)) {
        gbs_json_document_close(&document);
        snprintf(ctx->error, sizeof(ctx->error), "Variables resource is missing its variables array");
        return 0;
    }
    if (!gbs_json_document_array_length(&document, "/constants", &constants))
        constants = 0;
    if (variables > 1024 || constants > 1024) {
        gbs_json_document_close(&document);
        snprintf(ctx->error, sizeof(ctx->error), "Project variable or constant table exceeds the native limit");
        return 0;
    }

    ctx->variable_capacity = variables + 16u;
    ctx->variables = (ScVariable *)calloc(ctx->variable_capacity ? ctx->variable_capacity : 1u,
                                          sizeof(ScVariable));
    ctx->constants = constants
        ? (ScConstant *)calloc(constants, sizeof(ScConstant)) : NULL;
    if (!ctx->variables || (constants && !ctx->constants)) {
        gbs_json_document_close(&document);
        snprintf(ctx->error, sizeof(ctx->error), "Not enough memory for project variable tables");
        return 0;
    }

    for (size_t i = 0; i < variables; i++) {
        char base[GBS_SCRIPT_MAX_PATH], type[24] = "", raw_symbol[SC_TEXT_CAP] = "";
        if (!append_index(base, sizeof(base), "/variables", i) ||
            !read_field_string(&document, base, "id", ctx->variables[i].id,
                               sizeof(ctx->variables[i].id)) ||
            !read_field_string(&document, base, "symbol", raw_symbol, sizeof(raw_symbol))) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Project variable metadata is incomplete");
            return 0;
        }
        /* Standard GB Studio variable entries contain id/name/symbol; type is optional. */
        char type_path[GBS_SCRIPT_MAX_PATH];
        if (append_pointer(type_path, sizeof(type_path), base, "type"))
            (void)gbs_json_document_read_string(&document, type_path, type, sizeof(type));
        int length = 1;
        char length_path[GBS_SCRIPT_MAX_PATH];
        if (append_pointer(length_path, sizeof(length_path), base, "length")) {
            int parsed_length = 0;
            if (gbs_json_document_read_integer(&document, length_path, &parsed_length))
                length = parsed_length;
        }
        if (length < 1 || length > 256) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Project variable has an invalid array length");
            return 0;
        }
        to_asm_symbol(raw_symbol, ctx->variables[i].symbol,
                      sizeof(ctx->variables[i].symbol));
        if (!safe_symbol(ctx->variables[i].symbol)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error),
                     "Project variable has an invalid GBVM symbol");
            return 0;
        }
        for (size_t previous = 0; previous < i; previous++) {
            if (strcmp(ctx->variables[previous].id, ctx->variables[i].id) == 0 ||
                strcmp(ctx->variables[previous].symbol, ctx->variables[i].symbol) == 0) {
                gbs_json_document_close(&document);
                snprintf(ctx->error, sizeof(ctx->error),
                         "Project variables contain duplicate IDs or GBVM symbols");
                return 0;
            }
        }
        ctx->variables[i].is_array =
            strcmp(type, "array") == 0 || length > 1;
        ctx->variables[i].length = (size_t)length;
        ctx->variables[i].offset = (size_t)-1;
        ctx->variable_count++;
    }

    for (size_t i = 0; i < constants; i++) {
        char base[GBS_SCRIPT_MAX_PATH], raw_symbol[SC_TEXT_CAP] = "";
        double value = 0;
        if (!append_index(base, sizeof(base), "/constants", i) ||
            !read_field_string(&document, base, "id", ctx->constants[i].id,
                               sizeof(ctx->constants[i].id)) ||
            !read_field_string(&document, base, "symbol", raw_symbol,
                               sizeof(raw_symbol))) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Project constant metadata is incomplete");
            return 0;
        }
        char value_path[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value_path, sizeof(value_path), base, "value") ||
            !gbs_json_document_read_number(&document, value_path, &value) ||
            value < -32768.0 || value > 65535.0 || floor(value) != value) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Project constant value is not an integer GBVM constant");
            return 0;
        }
        to_asm_symbol(raw_symbol, ctx->constants[i].symbol,
                      sizeof(ctx->constants[i].symbol));
        if (!safe_symbol(ctx->constants[i].symbol)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error),
                     "Project constant has an invalid GBVM symbol");
            return 0;
        }
        for (size_t previous = 0; previous < variables; previous++) {
            if (strcmp(ctx->variables[previous].symbol,
                       ctx->constants[i].symbol) == 0) {
                gbs_json_document_close(&document);
                snprintf(ctx->error, sizeof(ctx->error),
                         "Project variable and constant symbols collide");
                return 0;
            }
        }
        for (size_t previous = 0; previous < i; previous++) {
            if (strcmp(ctx->constants[previous].id, ctx->constants[i].id) == 0 ||
                strcmp(ctx->constants[previous].symbol, ctx->constants[i].symbol) == 0) {
                gbs_json_document_close(&document);
                snprintf(ctx->error, sizeof(ctx->error),
                         "Project constants contain duplicate IDs or GBVM symbols");
                return 0;
            }
        }
        ctx->constants[i].value = (int)value;
        ctx->constant_count++;
    }

    gbs_json_document_close(&document);
    return 1;
}

static int resolve_variable(ScContext *ctx, const char *raw_id,
                            char *symbol, size_t symbol_capacity) {
    if (!raw_id || !raw_id[0] || strcmp(raw_id, "LAST_VARIABLE") == 0) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "The variable reference is empty or uses the unported LAST_VARIABLE alias");
        return 0;
    }

    char id[GBS_MODEL_TEXT_CAP];
    if (strlen(raw_id) >= sizeof(id)) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable id is too long");
        return 0;
    }
    snprintf(id, sizeof(id), "%s", raw_id);

    char *end = NULL;
    long numeric_id = strtol(id, &end, 10);
    int is_numeric_id = end && *end == '\0' && id[0] != '\0';
    if (is_numeric_id) {
        if (numeric_id < 0 || numeric_id > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "Numeric variable id is outside GB Studio's range");
            return 0;
        }
        snprintf(id, sizeof(id), "%ld", numeric_id);
    }

    size_t index = ctx->variable_count;
    for (size_t i = 0; i < ctx->variable_count; i++) {
        if (strcmp(ctx->variables[i].id, id) == 0) {
            index = i;
            break;
        }
    }

    if (index == ctx->variable_count) {
        if (!is_numeric_id) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Variable %s does not exist in the project's variables resource", raw_id);
            return 0;
        }
        if (ctx->variable_count == ctx->variable_capacity) {
            size_t next = ctx->variable_capacity ? ctx->variable_capacity * 2u : 16u;
            if (next > 1024u) {
                snprintf(ctx->error, sizeof(ctx->error), "Too many project variables");
                return 0;
            }
            ScVariable *grown = (ScVariable *)realloc(ctx->variables, next * sizeof(ScVariable));
            if (!grown) {
                snprintf(ctx->error, sizeof(ctx->error), "Not enough memory for synthetic variables");
                return 0;
            }
            memset(grown + ctx->variable_capacity, 0,
                   (next - ctx->variable_capacity) * sizeof(ScVariable));
            ctx->variables = grown;
            ctx->variable_capacity = next;
        }
        index = ctx->variable_count++;
        snprintf(ctx->variables[index].id, sizeof(ctx->variables[index].id), "%s", id);
        snprintf(ctx->variables[index].symbol, sizeof(ctx->variables[index].symbol),
                 "VAR_%ld", numeric_id);
        ctx->variables[index].offset = (size_t)-1;
    }

    ScVariable *variable = &ctx->variables[index];
    if (strstr(variable->id, "__L") != NULL) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Local variables require GB Studio's entity-local variable compiler");
        return 0;
    }
    if (variable->is_array) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Array variables require GB Studio's indexed-array compiler");
        return 0;
    }
    if (!safe_symbol(variable->symbol)) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Variable %s has an invalid GBVM symbol", raw_id);
        return 0;
    }
    if (!variable->used) {
        size_t allocation = variable->length ? variable->length : 1u;
        if (allocation > 256u || ctx->next_variable_offset > 256u - allocation) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Referenced project variables exceed the 256-byte GBVM global variable area");
            return 0;
        }
        variable->used = 1;
        variable->offset = ctx->next_variable_offset;
        ctx->next_variable_offset += allocation;
    }
    if (strlen(variable->symbol) >= symbol_capacity) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable symbol buffer is too small");
        return 0;
    }
    snprintf(symbol, symbol_capacity, "%s", variable->symbol);
    return 1;
}

static int reserve_array_variable(ScContext *ctx, const char *raw_id,
                                  ScVariable **variable_out) {
    ScVariable *variable = NULL;
    for (size_t i = 0; i < ctx->variable_count; i++) {
        if (strcmp(ctx->variables[i].id, raw_id) == 0) {
            variable = &ctx->variables[i];
            break;
        }
    }
    if (!variable || !variable->is_array || !variable->length) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Array reference %s does not identify a declared array", raw_id);
        return 0;
    }
    if (strstr(variable->id, "__L") != NULL) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Entity-local array references are not supported by this compiler pass");
        return 0;
    }
    if (!safe_symbol(variable->symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Array reference has an invalid GBVM symbol");
        return 0;
    }
    if (!variable->used) {
        size_t allocation = variable->length;
        if (allocation > 256u || ctx->next_variable_offset > 256u - allocation) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Referenced arrays exceed the 256-byte GBVM global variable area");
            return 0;
        }
        variable->used = 1;
        variable->offset = ctx->next_variable_offset;
        ctx->next_variable_offset += allocation;
    }
    *variable_out = variable;
    return 1;
}


typedef struct {
    char name[GBS_MODEL_TEXT_CAP];
    unsigned count;
    unsigned first;
} ScStateName;

static int load_project_states(const GbsProject *project, ScContext *ctx) {
    ScStateName names[512];
    size_t name_count = 0;
    unsigned order = 0;
    memset(names, 0, sizeof(names));
    for (size_t r = 0; r < project->resource_count; r++) {
        const GbsResource *resource = &project->resources[r];
        if (strcmp(resource->type, "sprite") != 0) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) continue;
        size_t count = 0;
        if (!gbs_json_document_array_length(&document, "/states", &count)) {
            gbs_json_document_close(&document);
            continue;
        }
        if (count > 512u) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Sprite has too many animation states");
            return 0;
        }
        for (size_t i = 0; i < count; i++) {
            char base[GBS_SCRIPT_MAX_PATH], name_path[GBS_SCRIPT_MAX_PATH];
            char name[GBS_MODEL_TEXT_CAP] = "";
            if (!append_index(base, sizeof(base), "/states", i) ||
                !append_pointer(name_path, sizeof(name_path), base, "name")) continue;
            if (!gbs_json_document_read_string(&document, name_path, name, sizeof(name)) ||
                !name[0]) continue;
            size_t found = 0;
            while (found < name_count && strcmp(names[found].name, name) != 0) found++;
            if (found == name_count) {
                if (name_count >= sizeof(names) / sizeof(names[0])) {
                    gbs_json_document_close(&document);
                    snprintf(ctx->error, sizeof(ctx->error), "Project exceeds the native 512-state limit");
                    return 0;
                }
                snprintf(names[name_count].name, sizeof(names[name_count].name), "%s", name);
                names[name_count].first = order++;
                name_count++;
            }
            names[found].count++;
        }
        gbs_json_document_close(&document);
    }
    /* GB Studio orders names by descending frequency; ties preserve first appearance. */
    for (size_t i = 0; i < name_count; i++) {
        for (size_t j = i + 1; j < name_count; j++) {
            if (names[j].count > names[i].count ||
                (names[j].count == names[i].count && names[j].first < names[i].first)) {
                ScStateName swap = names[i];
                names[i] = names[j];
                names[j] = swap;
            }
        }
    }
    ctx->states = (ScConstant *)calloc(name_count + 1u, sizeof(ScConstant));
    if (!ctx->states) {
        snprintf(ctx->error, sizeof(ctx->error), "Not enough memory for project animation states");
        return 0;
    }
    snprintf(ctx->states[0].id, sizeof(ctx->states[0].id), "");
    snprintf(ctx->states[0].symbol, sizeof(ctx->states[0].symbol), "STATE_DEFAULT");
    ctx->states[0].value = 0;
    ctx->state_count = 1;
    for (size_t i = 0; i < name_count; i++) {
        char ref[SC_TEXT_CAP] = "STATE_";
        size_t used = strlen(ref);
        for (size_t j = 0; names[i].name[j] && used + 1u < sizeof(ref); j++) {
            unsigned char ch = (unsigned char)names[i].name[j];
            if (ch == ' ') continue;
            if (isalnum(ch) || ch == '_') ref[used++] = (char)toupper(ch);
        }
        ref[used] = '\0';
        if (used == strlen("STATE_")) strcat(ref, "S");
        unsigned suffix = 1;
        int collision = 1;
        while (collision) {
            collision = 0;
            for (size_t j = 0; j < ctx->state_count; j++) {
                if (strcmp(ctx->states[j].symbol, ref) == 0) {
                    collision = 1;
                    int n = snprintf(ref, sizeof(ref), "STATE_");
                    if (n < 0) return 0;
                    used = strlen(ref);
                    for (size_t k = 0; names[i].name[k] && used + 1u < sizeof(ref); k++) {
                        unsigned char ch = (unsigned char)names[i].name[k];
                        if (ch == ' ') continue;
                        if (isalnum(ch) || ch == '_') ref[used++] = (char)toupper(ch);
                    }
                    ref[used] = '\0';
                    if (used == strlen("STATE_")) strcat(ref, "S");
                    snprintf(ref + strlen(ref), sizeof(ref) - strlen(ref), "_%u", suffix++);
                    break;
                }
            }
        }
        ScConstant *state = &ctx->states[ctx->state_count++];
        snprintf(state->id, sizeof(state->id), "%s", names[i].name);
        snprintf(state->symbol, sizeof(state->symbol), "%s", ref);
        state->value = (int)i + 1;
    }
    return 1;
}

static int resolve_constant(ScContext *ctx, const char *id,
                            char *symbol, size_t symbol_capacity) {
    for (size_t i = 0; i < ctx->constant_count; i++) {
        if (strcmp(ctx->constants[i].id, id) == 0) {
            if (!safe_symbol(ctx->constants[i].symbol)) break;
            snprintf(symbol, symbol_capacity, "%s", ctx->constants[i].symbol);
            return 1;
        }
    }
    snprintf(ctx->error, sizeof(ctx->error),
             "Constant %s does not exist or has an invalid symbol", id ? id : "");
    return 0;
}

static int write_global_tables(ScContext *ctx) {
    char include_dir[SC_PATH_CAP], inc_path[SC_PATH_CAP], header_path[SC_PATH_CAP];
    if (!path_join(include_dir, sizeof(include_dir), ctx->build_root, "include/data") ||
        !mkdir_tree(include_dir) ||
        !path_join(inc_path, sizeof(inc_path), include_dir, "game_globals.i") ||
        !path_join(header_path, sizeof(header_path), include_dir, "game_globals.h")) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated global variable include files");
        return 0;
    }

    char inc_tmp[SC_PATH_CAP], header_tmp[SC_PATH_CAP];
    if (!path_join(inc_tmp, sizeof(inc_tmp), include_dir, "game_globals.i.tmp") ||
        !path_join(header_tmp, sizeof(header_tmp), include_dir, "game_globals.h.tmp")) {
        snprintf(ctx->error, sizeof(ctx->error), "Global variable include path is too long");
        return 0;
    }

    FILE *inc = fopen(inc_tmp, "wb");
    FILE *header = fopen(header_tmp, "wb");
    if (!inc || !header) {
        if (inc) fclose(inc);
        if (header) fclose(header);
        remove(inc_tmp);
        remove(header_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not open generated global variable include files");
        return 0;
    }

    int ok = fputs("#ifndef GAME_GLOBALS_H\n#define GAME_GLOBALS_H\n\n", header) >= 0;
    for (size_t i = 0; ok && i < ctx->variable_count; i++) {
        const ScVariable *variable = &ctx->variables[i];
        if (!variable->used) continue;
        if (fprintf(inc, "%s = %lu\n", variable->symbol,
                    (unsigned long)variable->offset) < 0 ||
            fprintf(header, "#define %s %lu\n", variable->symbol,
                    (unsigned long)variable->offset) < 0) ok = 0;
    }
    if (ok && (fprintf(inc, "MAX_GLOBAL_VARS = %lu\n",
                       (unsigned long)ctx->next_variable_offset) < 0 ||
               fprintf(header, "#define MAX_GLOBAL_VARS %lu\n",
                       (unsigned long)ctx->next_variable_offset) < 0)) ok = 0;
    for (size_t i = 0; ok && i < ctx->constant_count; i++) {
        const ScConstant *constant = &ctx->constants[i];
        if (!constant->symbol[0]) continue;
        if (fprintf(inc, "%s = %d\n", constant->symbol, constant->value) < 0 ||
            fprintf(header, "#define %s %d\n", constant->symbol, constant->value) < 0)
            ok = 0;
    }
    for (size_t i = 0; ok && i < ctx->state_count; i++) {
        const ScConstant *state = &ctx->states[i];
        if (fprintf(inc, "%s = %d\n", state->symbol, state->value) < 0 ||
            fprintf(header, "#define %s %d\n", state->symbol, state->value) < 0)
            ok = 0;
    }
    if (ok && fputs("\n#endif\n", header) < 0) ok = 0;
    if (fclose(inc) != 0) ok = 0;
    if (fclose(header) != 0) ok = 0;
    if (!ok || rename(inc_tmp, inc_path) != 0 ||
        rename(header_tmp, header_path) != 0) {
        remove(inc_tmp);
        remove(header_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not install global variable include files");
        return 0;
    }
    return 1;
}



static int add_sound_dependency(ScContext *ctx, const char *symbol) {
    for (size_t i = 0; i < ctx->sound_dependency_count; i++) {
        if (strcmp(ctx->sound_dependencies[i].symbol, symbol) == 0) return 1;
    }
    if (ctx->sound_dependency_count >=
        sizeof(ctx->sound_dependencies) / sizeof(ctx->sound_dependencies[0])) {
        snprintf(ctx->error, sizeof(ctx->error), "A script references more than 64 sound effects");
        return 0;
    }
    snprintf(ctx->sound_dependencies[ctx->sound_dependency_count].symbol,
             sizeof(ctx->sound_dependencies[0].symbol), "%s", symbol);
    ctx->sound_dependency_count++;
    return 1;
}

static int register_emitted_script_symbol(ScContext *ctx) {
    for (size_t i = 0; i < ctx->emitted_symbol_count; i++) {
        if (strcmp(ctx->emitted_symbols[i].symbol, ctx->current_symbol) == 0) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Duplicate generated GBVM script symbol '%s'; project resource symbols must be unique",
                     ctx->current_symbol);
            return 0;
        }
    }
    if (ctx->emitted_symbol_count >= GBS_SCRIPT_MAX_EVENTS) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Project exceeds the generated script symbol limit");
        return 0;
    }
    if (ctx->emitted_symbol_count == ctx->emitted_symbol_capacity) {
        size_t next = ctx->emitted_symbol_capacity
            ? ctx->emitted_symbol_capacity * 2u : 32u;
        if (next > GBS_SCRIPT_MAX_EVENTS) next = GBS_SCRIPT_MAX_EVENTS;
        ScEmittedSymbol *grown = (ScEmittedSymbol *)realloc(
            ctx->emitted_symbols, next * sizeof(ScEmittedSymbol));
        if (!grown) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Not enough memory to track generated GBVM script symbols");
            return 0;
        }
        ctx->emitted_symbols = grown;
        ctx->emitted_symbol_capacity = next;
    }
    snprintf(ctx->emitted_symbols[ctx->emitted_symbol_count].symbol,
             sizeof(ctx->emitted_symbols[0].symbol), "%s", ctx->current_symbol);
    ctx->emitted_symbol_count++;
    return 1;
}

static int output_script(ScContext *ctx) {
    if (!ctx->current_open) return 1;
    if (!register_emitted_script_symbol(ctx)) return 0;
    if (ctx->current_scene_auto_fade && !ctx->current_scene_manual_fade) {
        static const unsigned fade_speeds[] = {0x00, 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F};
        int speed = ctx->current_scene_auto_fade_speed;
        if (speed < 0 || speed > 6) speed = 1;
        ctx->has_fade_dependency = 1;
        if (!buffer_append(&ctx->body,
            "        VM_IDLE\n"
            "        VM_SET_CONST_INT8 _fade_frames_per_step, 0x%02X\n"
            "        VM_FADE_IN 1\n", fade_speeds[speed])) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not append automatic scene fade");
            return 0;
        }
    }
    char source_dir[SC_PATH_CAP], include_dir[SC_PATH_CAP];
    char source_path[SC_PATH_CAP], source_tmp[SC_PATH_CAP];
    char header_path[SC_PATH_CAP], header_tmp[SC_PATH_CAP];
    if (!path_join(source_dir, sizeof(source_dir), ctx->build_root, "src/data") ||
        !path_join(include_dir, sizeof(include_dir), ctx->build_root, "include/data") ||
        !mkdir_tree(source_dir) || !mkdir_tree(include_dir)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated GBVM script folders");
        return 0;
    }

    char filename[SC_TEXT_CAP + 8];
    snprintf(filename, sizeof(filename), "%s.s", ctx->current_symbol);
    if (!path_join(source_path, sizeof(source_path), source_dir, filename)) {
        snprintf(ctx->error, sizeof(ctx->error), "Generated GBVM source path is too long");
        return 0;
    }
    snprintf(filename, sizeof(filename), "%s.s.tmp", ctx->current_symbol);
    if (!path_join(source_tmp, sizeof(source_tmp), source_dir, filename)) {
        snprintf(ctx->error, sizeof(ctx->error), "Generated GBVM temporary source path is too long");
        return 0;
    }
    snprintf(filename, sizeof(filename), "%s.h", ctx->current_symbol);
    if (!path_join(header_path, sizeof(header_path), include_dir, filename)) {
        snprintf(ctx->error, sizeof(ctx->error), "Generated GBVM header path is too long");
        return 0;
    }
    snprintf(filename, sizeof(filename), "%s.h.tmp", ctx->current_symbol);
    if (!path_join(header_tmp, sizeof(header_tmp), include_dir, filename)) {
        snprintf(ctx->error, sizeof(ctx->error), "Generated GBVM temporary header path is too long");
        return 0;
    }

    FILE *source = fopen(source_tmp, "wb");
    if (!source) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated GBVM script source");
        return 0;
    }

    int ok = fprintf(source,
        ".module %s\n\n"
        ".include \"vm.i\"\n"
        ".include \"data/game_globals.i\"\n\n",
        ctx->current_symbol) >= 0;
    if (ok && ctx->has_wait_call &&
        fputs(".globl b_wait_frames, _wait_frames\n", source) < 0) ok = 0;
    if (ok && ctx->has_camera_dependency &&
        fputs(".globl b_camera_shake_frames, _camera_shake_frames\n", source) < 0) ok = 0;
    if (ok && ctx->has_fade_dependency &&
        fputs(".globl _fade_frames_per_step\n", source) < 0) ok = 0;
    if (ok && ctx->has_text_dependency &&
        fputs(".globl _text_ff_joypad, _text_draw_speed, _text_out_speed, _text_in_speed\n", source) < 0) ok = 0;
    if (ok && ctx->has_overlay_dependency &&
        fputs(".globl _overlay_cut_scanline\n", source) < 0) ok = 0;
    if (ok && ctx->has_camera_settings_dependency &&
        fputs(".globl _camera_settings\n", source) < 0) ok = 0;
    if (ok && ctx->has_scene_update_dependency &&
        fputs(".globl _pause_state_update\n", source) < 0) ok = 0;
    for (size_t i = 0; ok && i < ctx->sound_dependency_count; i++) {
        const char *symbol = ctx->sound_dependencies[i].symbol;
        if (fprintf(source, ".globl ___bank_%s, _%s, ___mute_mask_%s\n",
                    symbol, symbol, symbol) < 0) ok = 0;
    }
    for (size_t i = 0; ok && i < ctx->script_dependency_count; i++) {
        const char *symbol = ctx->script_dependencies[i].symbol;
        if (fprintf(source, ".globl ___bank_%s, _%s\n", symbol, symbol) < 0) ok = 0;
    }
    for (size_t i = 0; ok && i < ctx->asset_dependency_count; i++) {
        const char *symbol = ctx->asset_dependencies[i].symbol;
        if (fprintf(source, ".globl ___bank_%s, _%s\n", symbol, symbol) < 0) ok = 0;
    }
    if (ok && fputs("\n.area _CODE_255\n", source) < 0) ok = 0;
    if (ok && ctx->has_wait_local &&
        fputs(".LOCAL_TMP0_WAIT_ARGS = -1\n", source) < 0) ok = 0;
    if (ok && ctx->has_random_local &&
        fputs(".LOCAL_TMP0_RAND = -1\n", source) < 0) ok = 0;
    if (ok && ctx->has_camera_local &&
        fputs(".LOCAL_TMP0_CAMERA_SHAKE_ARGS = -3\n", source) < 0) ok = 0;
    if (ok && ctx->has_camera_move_local &&
        fputs(".LOCAL_TMP0_CAMERA_MOVE_ARGS = -2\n", source) < 0) ok = 0;
    if (ok && ctx->has_array_local &&
        fputs(".LOCAL_TMP0_ARRAY_PTR = -1\n", source) < 0) ok = 0;
    if (ok && ctx->has_actor_local &&
        fputs(".LOCAL_TMP0_ACTOR = -4\n", source) < 0) ok = 0;
    if (ok && ctx->has_actor_bounds_local &&
        fputs(".LOCAL_TMP0_ACTOR_BOUNDS = -5\n", source) < 0) ok = 0;
    if (ok && ctx->has_param_local &&
        fputs(".LOCAL_TMP0_PARAM = -1\n", source) < 0) ok = 0;
    if (ok && fprintf(source,
        "___bank_%s = 255\n"
        ".globl ___bank_%s\n\n"
        "_%s::\n",
        ctx->current_symbol, ctx->current_symbol, ctx->current_symbol) < 0) ok = 0;
    if (ok && ctx->current_lock && fputs("        VM_LOCK\n", source) < 0) ok = 0;
    if (ok && (ctx->has_wait_local || ctx->has_random_local || ctx->has_camera_local || ctx->has_camera_move_local || ctx->has_array_local || ctx->has_actor_local || ctx->has_actor_bounds_local || ctx->has_param_local) &&
        fprintf(source, "        VM_RESERVE %d\n",
                ctx->has_actor_bounds_local ? 5 :
                (ctx->has_actor_local ? 4 :
                 (ctx->has_camera_local ? 3 :
                  (ctx->has_camera_move_local ? 2 : 1)))) < 0) ok = 0;
    if (ok && ctx->current_loop &&
        fprintf(source, "UPDATE_LOOP_%s$:\n", ctx->current_symbol) < 0) ok = 0;
    if (ok && ctx->body.length &&
        fwrite(ctx->body.data, 1, ctx->body.length, source) != ctx->body.length) ok = 0;
    if (ok && ctx->current_loop &&
        fprintf(source, "        VM_IDLE\n        VM_JUMP UPDATE_LOOP_%s$\n", ctx->current_symbol) < 0) ok = 0;
    if (ok && fputs(ctx->current_return_far ? "        VM_RET_FAR\n" : "        VM_STOP\n", source) < 0) ok = 0;
    if (fclose(source) != 0) ok = 0;
    if (!ok) {
        remove(source_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not write generated GBVM script source");
        return 0;
    }

    char guard[SC_TEXT_CAP * 2];
    size_t symbol_length = strlen(ctx->current_symbol);
    if (symbol_length + 3u >= sizeof(guard)) {
        remove(source_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "GBVM script symbol is too long");
        return 0;
    }
    for (size_t i = 0; i < symbol_length; i++)
        guard[i] = (char)toupper((unsigned char)ctx->current_symbol[i]);
    guard[symbol_length] = '\0';
    strcat(guard, "_H");

    FILE *header = fopen(header_tmp, "wb");
    if (!header) {
        remove(source_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated GBVM script header");
        return 0;
    }
    if (fprintf(header,
        "#ifndef %s\n#define %s\n\n"
        "// Script %s\n\n"
        "#include \"gbs_types.h\"\n\n"
        "BANKREF_EXTERN(%s)\n"
        "extern const unsigned char %s[];\n\n"
        "#endif\n",
        guard, guard, ctx->current_symbol,
        ctx->current_symbol, ctx->current_symbol) < 0) ok = 0;
    if (fclose(header) != 0) ok = 0;
    if (!ok || rename(source_tmp, source_path) != 0 ||
        rename(header_tmp, header_path) != 0) {
        remove(source_tmp);
        remove(header_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not install generated GBVM script files");
        return 0;
    }

    ctx->compiled_count++;
    free(ctx->body.data);
    memset(&ctx->body, 0, sizeof(ctx->body));
    ctx->current_key[0] = '\0';
    ctx->current_symbol[0] = '\0';
    ctx->current_open = 0;
    ctx->current_lock = 0;
    ctx->current_return_far = 0;
    ctx->current_loop = 0;
    ctx->source_parameter_active = 0;
    ctx->current_segment_key[0] = '\0';
    ctx->current_parameter_end_label[0] = '\0';
    ctx->script_dependency_count = 0;
    ctx->has_wait_local = 0;
    ctx->has_random_local = 0;
    ctx->has_camera_local = 0;
    ctx->has_camera_move_local = 0;
    ctx->has_camera_dependency = 0;
    ctx->has_array_local = 0;
    ctx->has_actor_local = 0;
    ctx->has_param_local = 0;
    ctx->has_wait_call = 0;
    ctx->has_fade_dependency = 0;
    ctx->has_text_dependency = 0;
    ctx->has_overlay_dependency = 0;
    ctx->sound_dependency_count = 0;
    ctx->current_scene_auto_fade = 0;
    ctx->current_scene_auto_fade_speed = 1;
    ctx->current_scene_manual_fade = 0;
    return 1;
}

static int owner_base_pointer(const GbsScriptSource *source,
                              char *out, size_t cap) {
    size_t n = strlen(source->pointer);
    if (!n || n >= cap) return 0;
    memcpy(out, source->pointer, n + 1);
    char *slash = strrchr(out, '/');
    if (!slash) return 0;
    *slash = '\0';
    return 1;
}

static int read_owner_string(const GbsScriptEvent *event,
                             const char *base, const char *key,
                             char *out, size_t cap) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    if (!append_pointer(pointer, sizeof(pointer), base, key)) return 0;
    return gbs_json_document_read_string(event->document, pointer, out, cap);
}

typedef struct {
    int enabled;
    int parameter;
    int value;
    char output_key[SC_PATH_CAP];
} ScGroupedScript;

static int classify_grouped_script(const GbsScriptSource *source,
                                   const GbsScriptEvent *event,
                                   ScGroupedScript *group) {
    memset(group, 0, sizeof(*group));
    char base[GBS_SCRIPT_MAX_PATH];
    if (!owner_base_pointer(source, base, sizeof(base))) return 1;
    if (strcmp(source->owner_type, "scene") == 0 &&
        strncmp(source->script_key, "playerHit", 9) == 0) {
        group->enabled = 1;
        group->parameter = 0;
        if (strcmp(source->script_key, "playerHit1Script") == 0) group->value = 2;
        else if (strcmp(source->script_key, "playerHit2Script") == 0) group->value = 4;
        else if (strcmp(source->script_key, "playerHit3Script") == 0) group->value = 8;
        else group->enabled = 0;
        if (group->enabled)
            snprintf(group->output_key, sizeof(group->output_key),
                     "%s|scene_player_hit", source->resource_path);
        return 1;
    }
    if (strcmp(source->owner_type, "actor") == 0) {
        char collision_group[32] = "";
        (void)read_owner_string(event, base, "collisionGroup",
                                collision_group, sizeof(collision_group));
        if (!collision_group[0]) return 1;
        if (strcmp(source->script_key, "script") == 0) {
            group->enabled = 1;
            group->parameter = 0;
            group->value = 0;
        } else if (strcmp(source->script_key, "hit1Script") == 0) {
            group->enabled = 1; group->parameter = 0; group->value = 2;
        } else if (strcmp(source->script_key, "hit2Script") == 0) {
            group->enabled = 1; group->parameter = 0; group->value = 4;
        } else if (strcmp(source->script_key, "hit3Script") == 0) {
            group->enabled = 1; group->parameter = 0; group->value = 8;
        }
        if (group->enabled)
            snprintf(group->output_key, sizeof(group->output_key),
                     "%s|actor_collision|%s", source->resource_path,
                     source->owner_id);
        return 1;
    }
    if (strcmp(source->owner_type, "trigger") == 0) {
        char enter_pointer[GBS_SCRIPT_MAX_PATH], leave_pointer[GBS_SCRIPT_MAX_PATH];
        size_t enter_count = 0, leave_count = 0;
        if (!append_pointer(enter_pointer, sizeof(enter_pointer), base, "script") ||
            !append_pointer(leave_pointer, sizeof(leave_pointer), base, "leaveScript"))
            return 0;
        if (!gbs_json_document_array_length(event->document, enter_pointer, &enter_count) ||
            !gbs_json_document_array_length(event->document, leave_pointer, &leave_count) ||
            !enter_count || !leave_count) return 1;
        if (strcmp(source->script_key, "script") == 0) {
            group->enabled = 1; group->parameter = 0; group->value = 1;
        } else if (strcmp(source->script_key, "leaveScript") == 0) {
            group->enabled = 1; group->parameter = 0; group->value = 2;
        }
        if (group->enabled)
            snprintf(group->output_key, sizeof(group->output_key),
                     "%s|trigger_interaction|%s", source->resource_path,
                     source->owner_id);
    }
    return 1;
}

static int begin_source_parameter(ScContext *ctx, size_t ordinal,
                                  int parameter, int value) {
    if (ctx->source_parameter_active) return 1;
    if (snprintf(ctx->current_parameter_end_label,
                 sizeof(ctx->current_parameter_end_label),
                 "SOURCE_PARAM_END_%lu", (unsigned long)ordinal) >=
        (int)sizeof(ctx->current_parameter_end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Source parameter label is too long");
        return 0;
    }
    ctx->has_param_local = 1;
    if (!buffer_append(&ctx->body,
        "        VM_GET_TLOCAL .LOCAL_TMP0_PARAM, %d\n"
        "        VM_IF_CONST .EQ, .LOCAL_TMP0_PARAM, %d, SOURCE_PARAM_TRUE_%lu$, 0\n"
        "        VM_JUMP %s$\n"
        "SOURCE_PARAM_TRUE_%lu$:\n",
        parameter, value, (unsigned long)ordinal,
        ctx->current_parameter_end_label, (unsigned long)ordinal)) return 0;
    ctx->source_parameter_active = 1;
    return 1;
}

static int finish_source_parameter(ScContext *ctx) {
    if (!ctx->source_parameter_active) return 1;
    if (!buffer_append(&ctx->body,
        "        VM_STOP\n"
        "%s$:\n", ctx->current_parameter_end_label)) return 0;
    ctx->source_parameter_active = 0;
    ctx->current_parameter_end_label[0] = '\0';
    return 1;
}

static int make_script_symbol(const GbsScriptSource *source,
                              const GbsScriptEvent *event,
                              char *symbol, size_t cap, int *lock_script,
                              int *skip_script, char *error, size_t error_cap) {
    char base[GBS_SCRIPT_MAX_PATH];
    if (!owner_base_pointer(source, base, sizeof(base))) {
        set_error(error, error_cap, "Could not determine GB Studio script owner path");
        return 0;
    }

    char owner_symbol[SC_TEXT_CAP] = "";
    int actor_start = strcmp(source->owner_type, "actor") == 0 &&
                      strcmp(source->script_key, "startScript") == 0;
    int custom_event = strcmp(source->owner_type, "customEvent") == 0;
    int owner_symbol_ok = (actor_start || custom_event)
        ? gbs_json_document_read_string(event->document, "/symbol",
                                        owner_symbol, sizeof(owner_symbol))
        : read_owner_string(event, base, "symbol", owner_symbol,
                            sizeof(owner_symbol));
    if (!owner_symbol_ok || !safe_symbol(owner_symbol)) {
        set_error(error, error_cap, actor_start
            ? "Actor start script cannot resolve its containing scene symbol"
            : "Script owner has a missing or unsafe GB Studio symbol");
        return 0;
    }

    *lock_script = 0;
    *skip_script = 0;
    const char *suffix = NULL;

    if (strcmp(source->owner_type, "scene") == 0) {
        if (strcmp(source->script_key, "script") == 0) {
            suffix = "init";
            *lock_script = 1;
        } else if (strncmp(source->script_key, "playerHit", 9) == 0) {
            suffix = "p_hit1";
            *lock_script = 0;
        } else {
            snprintf(error, error_cap, "Unsupported scene script type");
            return 0;
        }
    } else if (strcmp(source->owner_type, "actor") == 0) {
        if (strcmp(source->script_key, "startScript") == 0) {
            if (!gbs_json_document_read_string(event->document, "/symbol",
                                               owner_symbol, sizeof(owner_symbol)) ||
                !safe_symbol(owner_symbol)) {
                set_error(error, error_cap, "Actor start script cannot resolve its scene symbol");
                return 0;
            }
            suffix = "init";
            *lock_script = 1;
        } else if (strcmp(source->script_key, "updateScript") == 0) {
            suffix = "update";
            *lock_script = 0;
        }
        if (strcmp(source->script_key, "script") == 0) {
            suffix = "interact";
            *lock_script = 1;
        } else if (strncmp(source->script_key, "hit", 3) == 0) {
            char group_name[32] = "";
            (void)read_owner_string(event, base, "collisionGroup", group_name, sizeof(group_name));
            if (!group_name[0]) {
                *skip_script = 1;
                return 1;
            }
            suffix = "interact";
            *lock_script = 0;
        } else if (strcmp(source->script_key, "updateScript") != 0 &&
                   strcmp(source->script_key, "startScript") != 0) {
            snprintf(error, error_cap, "Unsupported actor script type");
            return 0;
        }
    } else if (strcmp(source->owner_type, "trigger") == 0) {
        if (strcmp(source->script_key, "script") != 0 &&
            strcmp(source->script_key, "leaveScript") != 0) {
            snprintf(error, error_cap, "Unsupported trigger script type");
            return 0;
        }
        char enter_pointer[GBS_SCRIPT_MAX_PATH];
        char leave_pointer[GBS_SCRIPT_MAX_PATH];
        size_t enter_count = 0, leave_count = 0;
        if (!append_pointer(enter_pointer, sizeof(enter_pointer), base, "script") ||
            !append_pointer(leave_pointer, sizeof(leave_pointer), base, "leaveScript")) {
            set_error(error, error_cap, "Trigger script paths are too long");
            return 0;
        }
        (void)gbs_json_document_array_length(event->document, enter_pointer, &enter_count);
        (void)gbs_json_document_array_length(event->document, leave_pointer, &leave_count);
        suffix = "interact";
        *lock_script = 1;
    } else if (strcmp(source->owner_type, "customEvent") == 0) {
        snprintf(symbol, cap, "%s", owner_symbol);
        *lock_script = 0;
        *skip_script = 0;
        return 1;
    } else if (strcmp(source->owner_type, "actorPrefab") == 0 ||
               strcmp(source->owner_type, "triggerPrefab") == 0) {
        *skip_script = 1;
        return 1;
    } else {
        snprintf(error, error_cap, "Unsupported script owner type");
        return 0;
    }

    int n = snprintf(symbol, cap, "%s_%s", owner_symbol, suffix);
    if (n < 0 || (size_t)n >= cap || !safe_symbol(symbol)) {
        set_error(error, error_cap, "Generated GBVM script symbol is invalid or too long");
        return 0;
    }
    return 1;
}

static int args_pointer(char *out, size_t cap,
                        const GbsScriptEvent *event, const char *key) {
    char args[GBS_SCRIPT_MAX_PATH];
    if (!append_pointer(args, sizeof(args), event->path, "args"))
        return 0;
    return append_pointer(out, cap, args, key);
}

static int read_script_number(const GbsJsonDocument *doc, const char *pointer,
                              double fallback, double *out) {
    GbsJsonValueType type = gbs_json_document_value_type(doc, pointer);
    if (type == GBS_JSON_NUMBER) return gbs_json_document_read_number(doc, pointer, out);
    if (type != GBS_JSON_OBJECT) {
        *out = fallback;
        return 1;
    }
    char type_path[GBS_SCRIPT_MAX_PATH], value_path[GBS_SCRIPT_MAX_PATH];
    char value_type[32] = "";
    if (!append_pointer(type_path, sizeof(type_path), pointer, "type") ||
        !gbs_json_document_read_string(doc, type_path, value_type, sizeof(value_type)) ||
        !append_pointer(value_path, sizeof(value_path), pointer, "value"))
        return 0;
    if (strcmp(value_type, "number") == 0)
        return gbs_json_document_read_number(doc, value_path, out);
    if (strcmp(value_type, "true") == 0) {
        *out = 1.0;
        return 1;
    }
    if (strcmp(value_type, "false") == 0) {
        *out = 0.0;
        return 1;
    }
    return 0;
}


static int write_legacy_sfx(ScContext *ctx, int channel, double frames,
                            const uint8_t *register_data, size_t register_count,
                            char *symbol, size_t symbol_capacity) {
    static const uint8_t channel_masks[5] = {0, 0xF8, 0x79, 0xFA, 0x7B};
    static const char *const mute_mask_bits[5] = {
        "", "00000001", "00000010", "00000100", "00001000"
    };
    static const uint8_t channel_stop[5][4] = {
        {0,0,0,0}, {0x01,0x28,0x00,0xC0}, {0x01,0x29,0x00,0xC0},
        {0x01,0x2A,0x00,0xC0}, {0x01,0x2B,0x00,0xC0}
    };
    if (channel < 1 || channel > 4 || frames < 0.0 || frames > 255.0) {
        snprintf(ctx->error, sizeof(ctx->error), "Legacy sound parameters are outside GB Studio's range");
        return 0;
    }

    int n = snprintf(symbol, symbol_capacity, "%s_legacy_%u",
                     ctx->current_symbol, ctx->next_sfx_index++);
    if (n < 0 || (size_t)n >= symbol_capacity || !safe_symbol(symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Generated legacy sound symbol is too long");
        return 0;
    }

    char source_dir[SC_PATH_CAP], include_dir[SC_PATH_CAP];
    char source_path[SC_PATH_CAP], source_tmp[SC_PATH_CAP];
    char header_path[SC_PATH_CAP], header_tmp[SC_PATH_CAP];
    char filename[SC_TEXT_CAP + 16];
    if (!path_join(source_dir, sizeof(source_dir), ctx->build_root, "src/data/sounds") ||
        !path_join(include_dir, sizeof(include_dir), ctx->build_root, "include/data") ||
        !mkdir_tree(source_dir) || !mkdir_tree(include_dir)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated legacy sound folders");
        return 0;
    }
    snprintf(filename, sizeof(filename), "%s.c", symbol);
    if (!path_join(source_path, sizeof(source_path), source_dir, filename)) return 0;
    snprintf(filename, sizeof(filename), "%s.c.tmp", symbol);
    if (!path_join(source_tmp, sizeof(source_tmp), source_dir, filename)) return 0;
    snprintf(filename, sizeof(filename), "%s.h", symbol);
    if (!path_join(header_path, sizeof(header_path), include_dir, filename)) return 0;
    snprintf(filename, sizeof(filename), "%s.h.tmp", symbol);
    if (!path_join(header_tmp, sizeof(header_tmp), include_dir, filename)) return 0;

    FILE *source = fopen(source_tmp, "wb");
    if (!source) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated legacy sound C file");
        return 0;
    }
    uint8_t mute_mask = (uint8_t)(1u << (unsigned)(channel - 1));
    int ok = fprintf(source,
        "#pragma bank 255\n\n"
        "#include <gbdk/platform.h>\n"
        "#include <stdint.h>\n\n"
        "BANKREF(%s)\n"
        "const uint8_t %s[] = {\n",
        symbol, symbol) >= 0;

    for (double i = 0.0; ok && i < frames; i += 4.0) {
        double block_frames = frames - i;
        if (block_frames > 4.0) block_frames = 4.0;
        int extra_frames = (int)(block_frames * 4.0 - 1.0);
        /* Match GB Studio's first-block start marker and subsequent duration bytes. */
        unsigned duration_byte = ((unsigned)extra_frames << 4) | (i == 0.0 ? 1u : 0u);
        if (fprintf(source, "    0x%02X%s", duration_byte & 0xFFu,
                    i == 0.0 ? ", " : ",\n") < 0) ok = 0;
        if (i == 0.0 && ok) {
            if (fprintf(source, "0x%02X", channel_masks[channel]) < 0) ok = 0;
            for (size_t r = 0; ok && r < register_count; r++)
                if (fprintf(source, ", 0x%02X", register_data[r]) < 0) ok = 0;
            if (ok && fputc('\n', source) == EOF) ok = 0;
        }
    }

    if (ok && fprintf(source,
        "    0x%02X, 0x%02X, 0x%02X, 0x%02X,\n"
        "    0x01, 0b00000111\n"
        "};\n"
        "void AT(0b%s) __mute_mask_%s;\n",
        channel_stop[channel][0], channel_stop[channel][1],
        channel_stop[channel][2], channel_stop[channel][3],
        mute_mask_bits[channel], symbol) < 0) ok = 0;
    if (fclose(source) != 0) ok = 0;
    if (!ok) {
        remove(source_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not finish generated legacy sound C file");
        return 0;
    }

    char guard[SC_TEXT_CAP * 2];
    size_t symbol_length = strlen(symbol);
    if (symbol_length + 3u >= sizeof(guard)) {
        remove(source_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Legacy sound symbol is too long");
        return 0;
    }
    snprintf(guard, sizeof(guard), "__%s_INCLUDE__", symbol);
    FILE *header = fopen(header_tmp, "wb");
    if (!header) {
        remove(source_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not create generated legacy sound header");
        return 0;
    }
    if (fprintf(header,
        "#ifndef %s\n#define %s\n\n"
        "#include <gbdk/platform.h>\n"
        "#include <stdint.h>\n\n"
        "#define MUTE_MASK_%s 0b%s\n"
        "BANKREF_EXTERN(%s)\n"
        "extern const uint8_t %s[];\n"
        "extern void __mute_mask_%s;\n\n"
        "#endif\n",
        guard, guard, symbol, mute_mask_bits[channel],
        symbol, symbol, symbol) < 0) ok = 0;
    if (fclose(header) != 0) ok = 0;
    if (!ok || rename(source_tmp, source_path) != 0 ||
        rename(header_tmp, header_path) != 0) {
        remove(source_tmp);
        remove(header_tmp);
        snprintf(ctx->error, sizeof(ctx->error), "Could not install generated legacy sound files");
        return 0;
    }
    return 1;
}

static const char *sound_priority_symbol(const char *priority) {
    if (strcmp(priority, "low") == 0) return ".SFX_PRIORITY_MINIMAL";
    if (strcmp(priority, "high") == 0) return ".SFX_PRIORITY_HIGH";
    if (strcmp(priority, "medium") == 0 || !priority[0])
        return ".SFX_PRIORITY_NORMAL";
    return NULL;
}

static int append_wait_frames(ScContext *ctx, long frames) {
    if (frames < 5) {
        for (long i = 0; i < frames; i++) {
            if (!buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
        }
        return 1;
    }
    ctx->has_wait_local = 1;
    ctx->has_wait_call = 1;
    return buffer_append(&ctx->body,
        "        VM_SET_CONST .LOCAL_TMP0_WAIT_ARGS, %ld\n"
        "        VM_INVOKE b_wait_frames, _wait_frames, 0, .LOCAL_TMP0_WAIT_ARGS\n",
        frames);
}

static int compile_sound_play_effect(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    char type[GBS_MODEL_TEXT_CAP] = "";
    char priority[24] = "medium";
    char pointer[GBS_SCRIPT_MAX_PATH];
    double duration = 0.5;

    if (!args_pointer(pointer, sizeof(pointer), event, "type")) {
        snprintf(ctx->error, sizeof(ctx->error), "Sound event argument path is too long");
        return 0;
    }
    (void)gbs_json_document_read_string(event->document, pointer, type, sizeof(type));

    if (!args_pointer(pointer, sizeof(pointer), event, "priority")) return 0;
    (void)gbs_json_document_read_string(event->document, pointer, priority, sizeof(priority));
    const char *priority_symbol = sound_priority_symbol(priority);
    if (!priority_symbol) {
        snprintf(ctx->error, sizeof(ctx->error), "Sound priority must be low, medium, or high");
        return 0;
    }

    int should_wait = 0;
    if (args_pointer(pointer, sizeof(pointer), event, "wait"))
        (void)gbs_json_document_read_boolean(event->document, pointer, &should_wait);

    if (strcmp(type, "beep") == 0 || !type[0] ||
        strcmp(type, "tone") == 0 || strcmp(type, "crash") == 0) {
        if (!args_pointer(pointer, sizeof(pointer), event, "duration") ||
            !read_script_number(event->document, pointer, 0.5, &duration) ||
            duration < 0.0 || duration > 4.25) {
            snprintf(ctx->error, sizeof(ctx->error), "Built-in sound duration must be between 0 and 4.25 seconds");
            return 0;
        }
        double frames = duration * 60.0;
        uint8_t registers[5];
        size_t register_count = 0;
        int channel = 4;

        if (strcmp(type, "tone") == 0) {
            double frequency = 200.0;
            if (args_pointer(pointer, sizeof(pointer), event, "frequency"))
                (void)read_script_number(event->document, pointer, 200.0, &frequency);
            int32_t period = frequency <= 0.0 ? 0 :
                (int32_t)(2048.0 - (131072.0 / frequency) + 0.5);
            channel = 1;
            registers[0] = 0x00;
            registers[1] = 0x01;
            registers[2] = 0xF0;
            registers[3] = (uint8_t)(period & 0xFF);
            registers[4] = (uint8_t)(0x80u | ((period & 0x0700) >> 8));
            register_count = 5;
        } else if (strcmp(type, "crash") == 0) {
            registers[0] = 0x01;
            registers[1] = 0xF2;
            registers[2] = 0x13;
            registers[3] = 0x80;
            register_count = 4;
        } else {
            double pitch = 4.0;
            if (args_pointer(pointer, sizeof(pointer), event, "pitch"))
                (void)read_script_number(event->document, pointer, 4.0, &pitch);
            long pitch_value = 9L - (long)pitch - 1L;
            if (pitch_value < 0) pitch_value = 0;
            if (pitch_value > 7) pitch_value = 7;
            registers[0] = 0x01;
            registers[1] = 0xF2;
            registers[2] = (uint8_t)(0x28u | (unsigned)pitch_value);
            registers[3] = 0xC0;
            register_count = 4;
        }

        char symbol[SC_TEXT_CAP] = "";
        if (!write_legacy_sfx(ctx, channel, frames, registers, register_count,
                              symbol, sizeof(symbol))) return 0;
        if (!add_sound_dependency(ctx, symbol)) return 0;
        if (!buffer_append(&ctx->body,
            "        VM_SFX_PLAY ___bank_%s, _%s, ___mute_mask_%s, %s\n",
            symbol, symbol, symbol, priority_symbol)) return 0;

        if (should_wait) {
            long wait_frames = (long)floor(frames + 0.5);
            if (!append_wait_frames(ctx, wait_frames)) return 0;
        }
        return 1;
    }

    const GbsResource *sound = ctx->project
        ? gbs_project_find_id(ctx->project, type) : NULL;
    if (!sound || strcmp(sound->type, "sound") != 0) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Sound event references an unknown sound resource id");
        return 0;
    }

    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, sound->path)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not open referenced sound resource");
        return 0;
    }
    char symbol[SC_TEXT_CAP] = "";
    char sound_type[24] = "";
    int num_effects = 0;
    int valid = gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) &&
                gbs_json_document_read_string(&document, "/type", sound_type, sizeof(sound_type)) &&
                safe_symbol(symbol);
    if (!valid) {
        gbs_json_document_close(&document);
        snprintf(ctx->error, sizeof(ctx->error), "Referenced sound has an invalid symbol or type");
        return 0;
    }
    if (strcmp(sound_type, "wav") != 0) {
        gbs_json_document_close(&document);
        snprintf(ctx->error, sizeof(ctx->error),
                 "Referenced sound type '%s' needs the unported VGM/FXHammer compiler",
                 sound_type);
        return 0;
    }
    (void)gbs_json_document_read_integer(&document, "/numEffects", &num_effects);
    gbs_json_document_close(&document);
    (void)num_effects;

    if (!add_sound_dependency(ctx, symbol) ||
        !buffer_append(&ctx->body,
        "        VM_SFX_PLAY ___bank_%s, _%s, ___mute_mask_%s, %s\n",
        symbol, symbol, symbol, priority_symbol)) return 0;
    /* Desktop event compilation deliberately does not wait for referenced sound assets. */
    return 1;
}

static int read_fade_speed(const GbsScriptEvent *event, int *speed) {
    char pointer[GBS_SCRIPT_MAX_PATH], text[32] = "";
    int integer = 2;
    if (!args_pointer(pointer, sizeof(pointer), event, "speed")) return 0;
    if (gbs_json_document_read_integer(event->document, pointer, &integer)) {
        *speed = integer;
        return 1;
    }
    if (gbs_json_document_read_string(event->document, pointer, text, sizeof(text))) {
        char *end = NULL;
        long parsed = strtol(text, &end, 10);
        if (end && !*end && parsed >= 0 && parsed <= 6) {
            *speed = (int)parsed;
            return 1;
        }
    }
    *speed = 2;
    return 1;
}


static int read_argument_string(const GbsScriptEvent *event, const char *key,
                                char *out, size_t capacity) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    return args_pointer(pointer, sizeof(pointer), event, key) &&
           gbs_json_document_read_string(event->document, pointer, out, capacity);
}

static int emit_variable_increment(ScContext *ctx, const char *symbol, int decrement) {
    return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT8 1\n"
        "            .R_OPERATOR %s\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",
        symbol, decrement ? ".SUB" : ".ADD", symbol);
}


static int resolve_constant_value(ScContext *ctx, const char *id, int *value) {
    for (size_t i = 0; i < ctx->constant_count; i++) {
        if (strcmp(ctx->constants[i].id, id) == 0) {
            *value = ctx->constants[i].value;
            return 1;
        }
    }
    snprintf(ctx->error, sizeof(ctx->error),
             "Constant %s does not exist in the project variables resource",
             id ? id : "");
    return 0;
}

static int compile_expression_rpn(ScContext *ctx, const char *expression, int emit);

static int emit_script_value_rpn(ScContext *ctx,
                                 const GbsJsonDocument *document,
                                 const char *pointer,
                                 unsigned depth) {
    if (depth > 24u) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "ScriptValue expression exceeds the native nesting limit");
        return 0;
    }

    GbsJsonValueType json_type =
        gbs_json_document_value_type(document, pointer);
    if (json_type == GBS_JSON_NUMBER) {
        double value = 0;
        if (!gbs_json_document_read_number(document, pointer, &value) ||
            floor(value) != value || value < -32768.0 || value > 65535.0) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "RPN numeric values must be integers from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "            .R_INT16 %.0f\n", value);
    }
    if (json_type != GBS_JSON_OBJECT) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "ScriptValue must be a GB Studio value object");
        return 0;
    }

    char type_path[GBS_SCRIPT_MAX_PATH], value_path[GBS_SCRIPT_MAX_PATH];
    char value_type[32] = "";
    if (!append_pointer(type_path, sizeof(type_path), pointer, "type") ||
        !gbs_json_document_read_string(document, type_path, value_type, sizeof(value_type))) {
        snprintf(ctx->error, sizeof(ctx->error), "ScriptValue is missing its type");
        return 0;
    }

    if (strcmp(value_type, "number") == 0) {
        double value = 0;
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_number(document, value_path, &value) ||
            floor(value) != value || value < -32768.0 || value > 65535.0) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "ScriptValue number must be an integer from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "            .R_INT16 %.0f\n", value);
    }
    if (strcmp(value_type, "true") == 0)
        return buffer_append(&ctx->body, "            .R_INT8 1\n");
    if (strcmp(value_type, "false") == 0)
        return buffer_append(&ctx->body, "            .R_INT8 0\n");
    if (strcmp(value_type, "expression") == 0) {
        char expression[GBS_SCRIPT_MAX_PATH] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, expression, sizeof(expression))) {
            snprintf(ctx->error, sizeof(ctx->error), "ScriptValue expression text is invalid");
            return 0;
        }
        return compile_expression_rpn(ctx, expression, 1);
    }

    if (strcmp(value_type, "numberSymbol") == 0) {
        char symbol[SC_TEXT_CAP] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, symbol, sizeof(symbol)) ||
            !safe_symbol(symbol)) {
            snprintf(ctx->error, sizeof(ctx->error), "ScriptValue number symbol is invalid");
            return 0;
        }
        return buffer_append(&ctx->body, "            .R_INT16 %s\n", symbol);
    }
    if (strcmp(value_type, "property") == 0) {
        char target[GBS_MODEL_TEXT_CAP] = "", property[32] = "";
        char target_path[GBS_SCRIPT_MAX_PATH], property_path[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(target_path, sizeof(target_path), pointer, "target") ||
            !append_pointer(property_path, sizeof(property_path), pointer, "property") ||
            !gbs_json_document_read_string(document, target_path, target, sizeof(target)) ||
            !gbs_json_document_read_string(document, property_path, property, sizeof(property))) {
            snprintf(ctx->error, sizeof(ctx->error), "ScriptValue property reference is malformed");
            return 0;
        }
        if (strcmp(target, "camera") == 0) {
            const char *memory = NULL;
            const char *memory_type = ".MEM_I8";
            int shift = 0;
            if (strcmp(property, "xpos") == 0 || strcmp(property, "pxpos") == 0 ||
                strcmp(property, "spxpos") == 0) {
                memory = "camera_x"; memory_type = ".MEM_I16";
                shift = strcmp(property, "xpos") == 0 ? 8 :
                        strcmp(property, "pxpos") == 0 ? 5 : 0;
            } else if (strcmp(property, "ypos") == 0 || strcmp(property, "pypos") == 0 ||
                       strcmp(property, "spypos") == 0) {
                memory = "camera_y"; memory_type = ".MEM_I16";
                shift = strcmp(property, "ypos") == 0 ? 8 :
                        strcmp(property, "pypos") == 0 ? 5 : 0;
            } else if (strcmp(property, "xdeadzone") == 0) memory = "camera_deadzone_x";
            else if (strcmp(property, "ydeadzone") == 0) memory = "camera_deadzone_y";
            else if (strcmp(property, "xoffset") == 0) memory = "camera_offset_x";
            else if (strcmp(property, "yoffset") == 0) memory = "camera_offset_y";
            else if (strcmp(property, "xscroll") == 0) { memory = "scroll_x"; memory_type = ".MEM_I16"; }
            else if (strcmp(property, "yscroll") == 0) { memory = "scroll_y"; memory_type = ".MEM_I16"; }
            if (!memory) {
                snprintf(ctx->error, sizeof(ctx->error), "Unsupported camera ScriptValue property '%s'", property);
                return 0;
            }
            if (!buffer_append(&ctx->body, "            .R_REF_MEM %s, _%s\n",
                               memory_type, memory)) return 0;
            if (shift && !buffer_append(&ctx->body,
                "            .R_INT8 %d\n            .R_OPERATOR .SHR\n", shift)) return 0;
            return 1;
        }
        snprintf(ctx->error, sizeof(ctx->error),
                 "Actor ScriptValue properties require the fetch-operation precompiler; this reference cannot be emitted inline");
        return 0;
        snprintf(ctx->error, sizeof(ctx->error), "Unsupported actor ScriptValue property '%s'", property);
        return 0;
    }
    if (strcmp(value_type, "engineField") == 0) {
        char field[SC_TEXT_CAP] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, field, sizeof(field)) ||
            !safe_symbol(field)) {
            snprintf(ctx->error, sizeof(ctx->error), "Engine field ScriptValue reference is malformed");
            return 0;
        }
        snprintf(ctx->error, sizeof(ctx->error),
                 "Engine field '%s' requires the project's embedded engine schema compiler", field);
        return 0;
    }

    if (strcmp(value_type, "variable") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
        char index_path[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)) ||
            !append_pointer(index_path, sizeof(index_path), pointer, "index")) {
            snprintf(ctx->error, sizeof(ctx->error), "ScriptValue variable reference is malformed");
            return 0;
        }
        GbsJsonValueType index_type =
            gbs_json_document_value_type(document, index_path);
        ScVariable *array_variable = NULL;
        for (size_t i = 0; i < ctx->variable_count; i++) {
            if (strcmp(ctx->variables[i].id, id) == 0) {
                array_variable = &ctx->variables[i];
                break;
            }
        }
        if (array_variable && array_variable->is_array) {
            if (index_type == GBS_JSON_INVALID) {
                snprintf(ctx->error, sizeof(ctx->error), "Array ScriptValue requires an index");
                return 0;
            }
            if (!reserve_array_variable(ctx, id, &array_variable)) return 0;
            if (index_type == GBS_JSON_OBJECT) {
                char index_type_path[GBS_SCRIPT_MAX_PATH], index_kind[32] = "";
                double fixed_index = 0;
                if (append_pointer(index_type_path, sizeof(index_type_path), index_path, "type") &&
                    gbs_json_document_read_string(document, index_type_path,
                                                  index_kind, sizeof(index_kind)) &&
                    strcmp(index_kind, "number") == 0) {
                    char index_value_path[GBS_SCRIPT_MAX_PATH];
                    if (!append_pointer(index_value_path, sizeof(index_value_path),
                                        index_path, "value") ||
                        !gbs_json_document_read_number(document, index_value_path, &fixed_index) ||
                        floor(fixed_index) != fixed_index || fixed_index < 0 ||
                        fixed_index >= (double)array_variable->length) {
                        snprintf(ctx->error, sizeof(ctx->error), "Array ScriptValue index is outside the declared array length");
                        return 0;
                    }
                }
            } else if (index_type == GBS_JSON_NUMBER) {
                double fixed_index = 0;
                if (!gbs_json_document_read_number(document, index_path, &fixed_index) ||
                    floor(fixed_index) != fixed_index || fixed_index < 0 ||
                    fixed_index >= (double)array_variable->length) {
                    snprintf(ctx->error, sizeof(ctx->error), "Array ScriptValue index is outside the declared array length");
                    return 0;
                }
            } else {
                snprintf(ctx->error, sizeof(ctx->error), "Array ScriptValue index has an invalid type");
                return 0;
            }
            ctx->has_array_local = 1;
            if (!emit_script_value_rpn(ctx, document, index_path, depth + 1u) ||
                !buffer_append(&ctx->body,
                    "            .R_INT16 %s\n"
                    "            .R_OPERATOR .ADD\n"
                    "            .R_REF_SET .LOCAL_TMP0_ARRAY_PTR\n"
                    "            .R_REF_IND .LOCAL_TMP0_ARRAY_PTR\n",
                    array_variable->symbol)) return 0;
            return 1;
        }
        if (index_type != GBS_JSON_INVALID) {
            snprintf(ctx->error, sizeof(ctx->error), "A scalar variable cannot be indexed");
            return 0;
        }
        if (!resolve_variable(ctx, id, symbol, sizeof(symbol))) return 0;
        return buffer_append(&ctx->body, "            .R_REF %s\n", symbol);
    }
    if (strcmp(value_type, "constant") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        int value = 0;
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)) ||
            !resolve_constant_value(ctx, id, &value)) return 0;
        return buffer_append(&ctx->body, "            .R_INT16 %d\n", value);
    }
    if (strcmp(value_type, "direction") == 0) {
        char direction[16] = "down";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, direction, sizeof(direction))) {
            snprintf(ctx->error, sizeof(ctx->error), "Direction ScriptValue is malformed");
            return 0;
        }
        const char *dir = ".DIR_DOWN";
        if (!strcmp(direction, "left")) dir = ".DIR_LEFT";
        else if (!strcmp(direction, "right")) dir = ".DIR_RIGHT";
        else if (!strcmp(direction, "up")) dir = ".DIR_UP";
        else if (strcmp(direction, "down") != 0) {
            snprintf(ctx->error, sizeof(ctx->error), "Unknown direction ScriptValue '%s'", direction);
            return 0;
        }
        return buffer_append(&ctx->body, "            .R_INT16 %s\n", dir);
    }
    if (strcmp(value_type, "indirect") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Indirect ScriptValue reference is invalid");
            return 0;
        }
        return buffer_append(&ctx->body, "            .R_REF_IND %s\n", symbol);
    }
    if (strcmp(value_type, "len") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char array_value_path[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(array_value_path, sizeof(array_value_path), pointer, "value") ||
            !append_pointer(value_path, sizeof(value_path), array_value_path, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id))) {
            snprintf(ctx->error, sizeof(ctx->error), "Array length ScriptValue is malformed");
            return 0;
        }
        for (size_t i = 0; i < ctx->variable_count; i++) {
            if (strcmp(ctx->variables[i].id, id) == 0 && ctx->variables[i].is_array) {
                return buffer_append(&ctx->body, "            .R_INT16 %lu\n",
                                     (unsigned long)ctx->variables[i].length);
            }
        }
        snprintf(ctx->error, sizeof(ctx->error), "Array length ScriptValue refers to an unknown or non-array variable");
        return 0;
    }

    const char *unary_operator = NULL;
    if (strcmp(value_type, "not") == 0) unary_operator = ".NOT";
    else if (strcmp(value_type, "rnd") == 0) unary_operator = ".RND";
    else if (strcmp(value_type, "isqrt") == 0) unary_operator = ".ISQRT";
    else if (strcmp(value_type, "abs") == 0) unary_operator = ".ABS";
    else if (strcmp(value_type, "neg") == 0) unary_operator = ".NEG";
    else if (strcmp(value_type, "bNOT") == 0) unary_operator = ".B_NOT";
    if (unary_operator) {
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value")) {
            snprintf(ctx->error, sizeof(ctx->error), "Unary ScriptValue path is too long");
            return 0;
        }
        if (!emit_script_value_rpn(ctx, document, value_path, depth + 1u)) return 0;
        return buffer_append(&ctx->body, "            .R_OPERATOR %s\n", unary_operator);
    }

    const char *operator = NULL;
    if (strcmp(value_type, "add") == 0) operator = ".ADD";
    else if (strcmp(value_type, "sub") == 0) operator = ".SUB";
    else if (strcmp(value_type, "mul") == 0) operator = ".MUL";
    else if (strcmp(value_type, "div") == 0) operator = ".DIV";
    else if (strcmp(value_type, "mod") == 0) operator = ".MOD";
    else if (strcmp(value_type, "eq") == 0) operator = ".EQ";
    else if (strcmp(value_type, "ne") == 0) operator = ".NE";
    else if (strcmp(value_type, "lt") == 0) operator = ".LT";
    else if (strcmp(value_type, "gt") == 0) operator = ".GT";
    else if (strcmp(value_type, "lte") == 0) operator = ".LTE";
    else if (strcmp(value_type, "gte") == 0) operator = ".GTE";
    else if (strcmp(value_type, "min") == 0) operator = ".MIN";
    else if (strcmp(value_type, "max") == 0) operator = ".MAX";
    else if (strcmp(value_type, "and") == 0) operator = ".AND";
    else if (strcmp(value_type, "or") == 0) operator = ".OR";
    else if (strcmp(value_type, "atan2") == 0) operator = ".ATAN2";
    else if (strcmp(value_type, "shl") == 0) operator = ".SHL";
    else if (strcmp(value_type, "shr") == 0) operator = ".SHR";
    else if (strcmp(value_type, "bAND") == 0) operator = ".B_AND";
    else if (strcmp(value_type, "bOR") == 0) operator = ".B_OR";
    else if (strcmp(value_type, "bXOR") == 0) operator = ".B_XOR";
    else {
        snprintf(ctx->error, sizeof(ctx->error),
                 "ScriptValue type '%s' is not yet supported by the native RPN compiler",
                 value_type);
        return 0;
    }

    char left_path[GBS_SCRIPT_MAX_PATH], right_path[GBS_SCRIPT_MAX_PATH];
    if (!append_pointer(left_path, sizeof(left_path), pointer, "valueA") ||
        !append_pointer(right_path, sizeof(right_path), pointer, "valueB")) {
        snprintf(ctx->error, sizeof(ctx->error), "ScriptValue arithmetic path is too long");
        return 0;
    }
    if (!emit_script_value_rpn(ctx, document, left_path, depth + 1u) ||
        !emit_script_value_rpn(ctx, document, right_path, depth + 1u)) return 0;
    return buffer_append(&ctx->body, "            .R_OPERATOR %s\n", operator);
}

typedef struct {
    ScContext *ctx;
    const char *text;
    size_t position;
    int emit;
} ScExpressionParser;

static void expression_skip_space(ScExpressionParser *parser) {
    while (parser->text[parser->position] &&
           isspace((unsigned char)parser->text[parser->position]))
        parser->position++;
}

static int expression_emit(ScExpressionParser *parser, const char *operation) {
    return !parser->emit ||
           buffer_append(&parser->ctx->body, "            .R_OPERATOR %s\n", operation);
}

static int expression_parse_or(ScExpressionParser *parser);

static int expression_parse_primary(ScExpressionParser *parser) {
    expression_skip_space(parser);
    char ch = parser->text[parser->position];
    if (ch == '(') {
        parser->position++;
        if (!expression_parse_or(parser)) return 0;
        expression_skip_space(parser);
        if (parser->text[parser->position] != ')') {
            snprintf(parser->ctx->error, sizeof(parser->ctx->error),
                     "Expression is missing a closing parenthesis");
            return 0;
        }
        parser->position++;
        return 1;
    }
    if (ch == '
                                        const GbsScriptEvent *event,
                                        const char *value_pointer,
                                        const char *destination_symbol) {
    size_t initial_length = ctx->body.length;
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, value_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_REF_SET %s\n"
            "            .R_STOP\n", destination_symbol)) {
        /* Drop the incomplete RPN block so no malformed assembly is retained. */
        ctx->body.length = initial_length;
        if (ctx->body.data) ctx->body.data[initial_length] = '\0';
        return 0;
    }
    return 1;
}

static int compile_variable_set(ScContext *ctx, const GbsScriptEvent *event) {
    char destination_id[GBS_MODEL_TEXT_CAP] = "";
    char destination[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "variable", destination_id,
                              sizeof(destination_id)) ||
        !resolve_variable(ctx, destination_id, destination, sizeof(destination))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE has an invalid destination variable");
        return 0;
    }

    char value_pointer[GBS_SCRIPT_MAX_PATH], value_type[32] = "";
    if (!args_pointer(value_pointer, sizeof(value_pointer), event, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE value path is too long");
        return 0;
    }
    GbsJsonValueType json_type =
        gbs_json_document_value_type(event->document, value_pointer);
    if (json_type == GBS_JSON_NUMBER) {
        double value = 0;
        if (!gbs_json_document_read_number(event->document, value_pointer, &value) ||
            floor(value) != value || value < -32768 || value > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE requires an integer value from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %.0f\n", destination, value);
    }
    if (json_type != GBS_JSON_OBJECT) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "EVENT_SET_VALUE expects a GB Studio ScriptValue object");
        return 0;
    }

    char type_pointer[GBS_SCRIPT_MAX_PATH], raw_value_pointer[GBS_SCRIPT_MAX_PATH];
    char raw_value[GBS_MODEL_TEXT_CAP] = "";
    if (!append_pointer(type_pointer, sizeof(type_pointer), value_pointer, "type") ||
        !gbs_json_document_read_string(event->document, type_pointer,
                                       value_type, sizeof(value_type)) ||
        !append_pointer(raw_value_pointer, sizeof(raw_value_pointer),
                        value_pointer, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE ScriptValue is malformed");
        return 0;
    }

    if (strcmp(value_type, "number") == 0) {
        double value = 0;
        if (!gbs_json_document_read_number(event->document, raw_value_pointer, &value) ||
            floor(value) != value || value < -32768 || value > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE number must be an integer from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %.0f\n", destination, value);
    }
    if (strcmp(value_type, "true") == 0)
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, 1\n", destination);
    if (strcmp(value_type, "false") == 0)
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, 0\n", destination);

    /* Arithmetic ScriptValues are JSON objects, not string-valued leaves.
       Compile them through the recursive GBVM RPN emitter before attempting
       to read the leaf "value" field. */
    if (strcmp(value_type, "add") == 0 ||
        strcmp(value_type, "sub") == 0 ||
        strcmp(value_type, "mul") == 0 ||
        strcmp(value_type, "div") == 0 ||
        strcmp(value_type, "mod") == 0) {
        return emit_script_value_assignment(ctx, event, value_pointer, destination);
    }

    if (!gbs_json_document_read_string(event->document, raw_value_pointer,
                                       raw_value, sizeof(raw_value))) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE ScriptValue is missing its value");
        return 0;
    }
    if (strcmp(value_type, "variable") == 0) {
        char source[SC_TEXT_CAP];
        if (!resolve_variable(ctx, raw_value, source, sizeof(source))) return 0;
        return buffer_append(&ctx->body, "        VM_SET %s, %s\n", destination, source);
    }
    if (strcmp(value_type, "constant") == 0) {
        char constant[SC_TEXT_CAP];
        if (!resolve_constant(ctx, raw_value, constant, sizeof(constant))) return 0;
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %s\n", destination, constant);
    }

    snprintf(ctx->error, sizeof(ctx->error),
             "EVENT_SET_VALUE ScriptValue type '%s' needs the unported GB Studio expression compiler",
             value_type);
    return 0;
}

static int compile_variable_math(ScContext *ctx, const GbsScriptEvent *event) {
    char destination_id[GBS_MODEL_TEXT_CAP] = "", destination[SC_TEXT_CAP] = "";
    char operation[16] = "set", other[16] = "true";
    if (!read_argument_string(event,"vectorX",destination_id,sizeof(destination_id)) ||
        !resolve_variable(ctx,destination_id,destination,sizeof(destination))) {
        if(!ctx->error[0])snprintf(ctx->error,sizeof(ctx->error),"Variable math has an invalid destination");
        return 0;
    }
    (void)read_argument_string(event,"operation",operation,sizeof(operation));
    (void)read_argument_string(event,"other",other,sizeof(other));
    if (!strcmp(other, "rnd")) {
        char min_pointer[GBS_SCRIPT_MAX_PATH], max_pointer[GBS_SCRIPT_MAX_PATH];
        double minimum = 0, maximum = 0;
        if (!args_pointer(min_pointer, sizeof(min_pointer), event, "minValue") ||
            !args_pointer(max_pointer, sizeof(max_pointer), event, "maxValue") ||
            !gbs_json_document_read_number(event->document, min_pointer, &minimum) ||
            !gbs_json_document_read_number(event->document, max_pointer, &maximum) ||
            floor(minimum) != minimum || floor(maximum) != maximum ||
            minimum < -32768 || minimum > 32767 ||
            maximum < minimum || maximum > 32767 ||
            maximum - minimum > 32767) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Random assignment/operation needs valid integer min/max bounds with a range no larger than 32767");
            return 0;
        }
        unsigned range = (unsigned)(maximum - minimum + 1);
        if (strcmp(operation, "set") == 0)
            return buffer_append(&ctx->body, "        VM_RAND %s, %.0f, %u\n",
                                 destination, minimum, range);

        const char *random_op = NULL;
        if (!strcmp(operation, "add")) random_op = ".ADD";
        else if (!strcmp(operation, "sub")) random_op = ".SUB";
        else if (!strcmp(operation, "mul")) random_op = ".MUL";
        else if (!strcmp(operation, "div")) random_op = ".DIV";
        else if (!strcmp(operation, "mod")) random_op = ".MOD";
        if (!random_op) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Random variable math operation '%s' is not supported", operation);
            return 0;
        }
        int clamp = 0;
        char clamp_pointer[GBS_SCRIPT_MAX_PATH];
        if (args_pointer(clamp_pointer, sizeof(clamp_pointer), event, "clamp"))
            (void)gbs_json_document_read_boolean(event->document, clamp_pointer, &clamp);
        ctx->has_random_local = 1;
        if (!buffer_append(&ctx->body,
            "        VM_RAND .LOCAL_TMP0_RAND, %.0f, %u\n", minimum, range))
            return 0;
        if (clamp && !buffer_append(&ctx->body,
            "            .R_INT16 0\n            .R_INT16 255\n")) return 0;
        if (!buffer_append(&ctx->body,
            "            .R_REF %s\n"
            "            .R_REF .LOCAL_TMP0_RAND\n"
            "            .R_OPERATOR %s\n", destination, random_op)) return 0;
        if (clamp && !buffer_append(&ctx->body,
            "            .R_OPERATOR .MIN\n            .R_OPERATOR .MAX\n")) return 0;
        return buffer_append(&ctx->body,
            "            .R_REF_SET %s\n"
            "            .R_STOP\n"
            "        VM_RPN\n", destination);
    }
    if(!strcmp(operation,"set")){
        if(!strcmp(other,"var")){
            char id[GBS_MODEL_TEXT_CAP]="",value[SC_TEXT_CAP]="";
            if(!read_argument_string(event,"vectorY",id,sizeof(id))||
               !resolve_variable(ctx,id,value,sizeof(value)))return 0;
            return buffer_append(&ctx->body,"        VM_SET %s, %s\n",destination,value);
        }
        if(!strcmp(other,"true"))return buffer_append(&ctx->body,"        VM_SET_CONST %s, 1\n",destination);
        if(!strcmp(other,"false"))return buffer_append(&ctx->body,"        VM_SET_CONST %s, 0\n",destination);
        if(!strcmp(other,"val")){
            char pointer[GBS_SCRIPT_MAX_PATH];double value=0;
            if(!args_pointer(pointer,sizeof(pointer),event,"value")||
               !gbs_json_document_read_number(event->document,pointer,&value)||
               floor(value)!=value||value<-32768||value>32767){
                snprintf(ctx->error,sizeof(ctx->error),"Variable set value must be an integer from -32768 to 32767");return 0;
            }
            return buffer_append(&ctx->body,"        VM_SET_CONST %s, %.0f\n",destination,value);
        }
        snprintf(ctx->error,sizeof(ctx->error),"Variable set operand '%s' is not supported",other);return 0;
    }
    const char *op=NULL;
    if(!strcmp(operation,"add"))op=".ADD";
    else if(!strcmp(operation,"sub"))op=".SUB";
    else if(!strcmp(operation,"mul"))op=".MUL";
    else if(!strcmp(operation,"div"))op=".DIV";
    else if(!strcmp(operation,"mod"))op=".MOD";
    if(!op){snprintf(ctx->error,sizeof(ctx->error),"Variable math operation '%s' is not supported",operation);return 0;}

    char source[SC_TEXT_CAP]="";
    double constant=0;
    int operand_kind=0;
    if(!strcmp(other,"var")){
        char id[GBS_MODEL_TEXT_CAP]="";
        if(!read_argument_string(event,"vectorY",id,sizeof(id))||
           !resolve_variable(ctx,id,source,sizeof(source)))return 0;
        operand_kind=1;
    }else if(!strcmp(other,"true")){constant=1;operand_kind=2;}
    else if(!strcmp(other,"false")){constant=0;operand_kind=2;}
    else if(!strcmp(other,"val")){
        char pointer[GBS_SCRIPT_MAX_PATH];
        if(!args_pointer(pointer,sizeof(pointer),event,"value")||
           !gbs_json_document_read_number(event->document,pointer,&constant)||
           floor(constant)!=constant||constant<-32768||constant>32767){
            snprintf(ctx->error,sizeof(ctx->error),"Variable math operand must be an integer from -32768 to 32767");return 0;
        }
        /* GB Studio treats an integer zero operand as a no-op. */
        if(constant==0)return 1;
        operand_kind=2;
    }else{
        snprintf(ctx->error,sizeof(ctx->error),"Variable math operand '%s' is not supported",other);return 0;
    }

    int clamp=0;char pointer[GBS_SCRIPT_MAX_PATH];
    if(args_pointer(pointer,sizeof(pointer),event,"clamp"))
        (void)gbs_json_document_read_boolean(event->document,pointer,&clamp);
    if(clamp&&!buffer_append(&ctx->body,"            .R_INT16 0\n            .R_INT16 255\n"))return 0;
    if(!buffer_append(&ctx->body,"            .R_REF %s\n",destination))return 0;
    if(operand_kind==1){
        if(!buffer_append(&ctx->body,"            .R_REF %s\n",source))return 0;
    }else{
        if(!buffer_append(&ctx->body,"            .R_INT16 %.0f\n",constant))return 0;
    }
    if(!buffer_append(&ctx->body,"            .R_OPERATOR %s\n",op))return 0;
    if(clamp&&!buffer_append(&ctx->body,"            .R_OPERATOR .MIN\n            .R_OPERATOR .MAX\n"))return 0;
    return buffer_append(&ctx->body,
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",destination);
}

static int compile_variable_flags(ScContext *ctx, const GbsScriptEvent *event,
                                  int mode) {
    char id[GBS_MODEL_TEXT_CAP]="",variable[SC_TEXT_CAP]="";
    if(!read_argument_string(event,"variable",id,sizeof(id))||
       !resolve_variable(ctx,id,variable,sizeof(variable))){
        if(!ctx->error[0])snprintf(ctx->error,sizeof(ctx->error),"Flag event has an invalid variable");
        return 0;
    }
    unsigned mask=0;
    for(unsigned i=0;i<16;i++){
        char key[16],pointer[GBS_SCRIPT_MAX_PATH];int enabled=0;
        snprintf(key,sizeof(key),"flag%u",i+1u);
        if(!args_pointer(pointer,sizeof(pointer),event,key))return 0;
        (void)gbs_json_document_read_boolean(event->document,pointer,&enabled);
        if(enabled)mask|=1u<<i;
    }
    if (mode == 2)
        return buffer_append(&ctx->body,
            "        VM_SET_CONST %s, %u\n", variable, mask);
    if (mode == 1) return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT16 -1\n"
        "            .R_INT16 %u\n"
        "            .R_OPERATOR .B_XOR\n"
        "            .R_OPERATOR .B_AND\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",variable,mask,variable);
    return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT16 %u\n"
        "            .R_OPERATOR .B_OR\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",variable,mask,variable);
}

static int reserve_all_global_variables(ScContext *ctx) {
    for (size_t i = 0; i < ctx->variable_count; i++) {
        ScVariable *variable = &ctx->variables[i];
        /* Entity-local variables are stored in per-entity memory, not the
           global variable block cleared by EVENT_RESET_VARIABLES. */
        if (strstr(variable->id, "__L") != NULL || variable->used) continue;
        size_t allocation = variable->length ? variable->length : 1u;
        if (allocation > 256u || ctx->next_variable_offset > 256u - allocation) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Project global variables exceed GB Studio's 256-byte global variable area");
            return 0;
        }
        variable->used = 1;
        variable->offset = ctx->next_variable_offset;
        ctx->next_variable_offset += allocation;
    }
    return 1;
}

static int compile_variables_reset(ScContext *ctx) {
    if (!reserve_all_global_variables(ctx)) return 0;
    /* GB Studio clears the complete global variable block, including unused
       gaps and arrays, rather than issuing one assignment per variable. */
    return buffer_append(&ctx->body,
                         "        VM_MEMSET 0, 0, MAX_GLOBAL_VARS\n");
}

static int close_conditional_frame(ScContext *ctx) {
    if (!ctx->conditional_depth) return 1;
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth - 1u];
    if (frame->is_param) {
        if (frame->true_branch_started) {
            if (!buffer_append(&ctx->body,
                "        VM_STOP\n"
                "%s$:\n", frame->false_label)) return 0;
        } else {
            if (!buffer_append(&ctx->body,
                "%s$:\n"
                "        VM_STOP\n"
                "%s$:\n", frame->true_label, frame->false_label)) return 0;
        }
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->is_loop == 2) {
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n", frame->true_label, frame->end_label)) return 0;
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->is_loop) {
        if (!buffer_append(&ctx->body,
            "        VM_IDLE\n"
            "        VM_JUMP %s$\n", frame->true_label)) return 0;
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->true_branch_started) {
        if (!frame->false_branch_started) {
            if (!buffer_append(&ctx->body, "%s$:\n", frame->false_label)) return 0;
        }
        if (!buffer_append(&ctx->body, "%s$:\n", frame->end_label)) return 0;
    } else {
        /* With no true branch, false events are emitted first. The condition
           jumps over them to the empty true branch at the end. */
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n"
            "%s$:\n", frame->end_label, frame->true_label, frame->end_label)) return 0;
    }
    ctx->conditional_depth--;
    return 1;
}

static int prepare_conditional_child(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    while (ctx->conditional_depth &&
           ctx->conditional_stack[ctx->conditional_depth - 1u].parent_depth >= event->depth) {
        if (!close_conditional_frame(ctx)) return 0;
    }
    if (!ctx->conditional_depth) return 1;
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth - 1u];
    if (frame->is_loop || event->depth != frame->parent_depth + 1u) return 1;
    if (strcmp(event->branch, "true") == 0 && !frame->true_branch_started) {
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n", frame->false_label, frame->true_label)) return 0;
        frame->true_branch_started = 1;
    } else if (strcmp(event->branch, "false") == 0 && !frame->false_branch_started) {
        if (frame->true_branch_started) {
            if (!buffer_append(&ctx->body,
                "        VM_JUMP %s$\n"
                "%s$:\n", frame->end_label, frame->false_label)) return 0;
        }
        frame->false_branch_started = 1;
    }
    return 1;
}

static int compile_if_value(ScContext *ctx, const GbsScriptEvent *event) {
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    char operation[16] = "==", pointer[GBS_SCRIPT_MAX_PATH];
    double comparator = 0.0;
    if (!read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable)) ||
        !args_pointer(pointer, sizeof(pointer), event, "operator") ||
        !gbs_json_document_read_string(event->document, pointer, operation, sizeof(operation))) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable comparison event is malformed");
        return 0;
    }
    if (!args_pointer(pointer, sizeof(pointer), event, "comparator") ||
        !gbs_json_document_read_number(event->document, pointer, &comparator) ||
        floor(comparator) != comparator || comparator < -32768 || comparator > 32767) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable comparison value must be an integer from -32768 to 32767");
        return 0;
    }
    const char *op = NULL;
    if (!strcmp(operation, "==")) op = ".EQ";
    else if (!strcmp(operation, "!=")) op = ".NE";
    else if (!strcmp(operation, "<")) op = ".LT";
    else if (!strcmp(operation, ">")) op = ".GT";
    else if (!strcmp(operation, "<=")) op = ".LTE";
    else if (!strcmp(operation, ">=")) op = ".GTE";
    if (!op) {
        snprintf(ctx->error, sizeof(ctx->error), "Unsupported variable comparison operator '%s'", operation);
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF_CONST %s, %s, %.0f, %s$, 0\n",
                         op, variable, comparator, frame->true_label);
}

static int compile_if_input(ScContext *ctx, const GbsScriptEvent *event) {
    static const struct { const char *name; unsigned mask; } keys[] = {
        {"left", 0x02}, {"right", 0x01}, {"up", 0x04}, {"down", 0x08},
        {"a", 0x10}, {"b", 0x20}, {"select", 0x40}, {"start", 0x80}
    };
    char pointer[GBS_SCRIPT_MAX_PATH];
    size_t count = 0;
    unsigned mask = 0;
    if (!args_pointer(pointer, sizeof(pointer), event, "input") ||
        !gbs_json_document_array_length(event->document, pointer, &count) ||
        count > 8u) {
        snprintf(ctx->error, sizeof(ctx->error), "Input condition has an invalid button list");
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        char item_pointer[GBS_SCRIPT_MAX_PATH], name[16] = "";
        if (!append_index(item_pointer, sizeof(item_pointer), pointer, i) ||
            !gbs_json_document_read_string(event->document, item_pointer, name, sizeof(name))) {
            snprintf(ctx->error, sizeof(ctx->error), "Input condition contains an invalid button name");
            return 0;
        }
        int found = 0;
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            if (strcmp(name, keys[k].name) == 0) {
                mask |= keys[k].mask;
                found = 1;
                break;
            }
        }
        if (!found) {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported input button '%s'", name);
            return 0;
        }
    }
    if (!mask) mask = 255u;
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    ctx->has_random_local = 1;
    return buffer_append(&ctx->body,
        "        VM_GET_INT8 .LOCAL_TMP0_RAND, ^/(_joypads + 1)/\n"
        "        VM_RPN\n"
        "            .R_REF .LOCAL_TMP0_RAND\n"
        "            .R_INT8 %u\n"
        "            .R_OPERATOR .B_AND\n"
        "            .R_STOP\n"
        "        VM_IF_CONST .NE, .ARG0, 0, %s$, 1\n",
        mask, frame->true_label);
}

static int compile_if_expression(ScContext *ctx, const GbsScriptEvent *event) {
    char expression[GBS_SCRIPT_MAX_PATH] = "";
    (void)read_argument_string(event, "expression", expression, sizeof(expression));
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !compile_expression_rpn(ctx, expression, 1) ||
        !buffer_append(&ctx->body,
            "            .R_STOP\n"
            "        VM_IF_CONST .NE, .ARG0, 0, %s$, 1\n",
            frame->true_label)) return 0;
    return 1;
}

static int compile_if_variable_compare(ScContext *ctx, const GbsScriptEvent *event) {
    char left_id[GBS_MODEL_TEXT_CAP] = "", right_id[GBS_MODEL_TEXT_CAP] = "";
    char left[SC_TEXT_CAP] = "", right[SC_TEXT_CAP] = "";
    char operation[16] = "==", pointer[GBS_SCRIPT_MAX_PATH];
    if (!read_argument_string(event, "vectorX", left_id, sizeof(left_id)) ||
        !read_argument_string(event, "vectorY", right_id, sizeof(right_id)) ||
        !resolve_variable(ctx, left_id, left, sizeof(left)) ||
        !resolve_variable(ctx, right_id, right, sizeof(right)) ||
        !args_pointer(pointer, sizeof(pointer), event, "operator") ||
        !gbs_json_document_read_string(event->document, pointer, operation, sizeof(operation))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Variable-to-variable comparison is malformed");
        return 0;
    }
    const char *op = NULL;
    if (!strcmp(operation, "==")) op = ".EQ";
    else if (!strcmp(operation, "!=")) op = ".NE";
    else if (!strcmp(operation, "<")) op = ".LT";
    else if (!strcmp(operation, ">")) op = ".GT";
    else if (!strcmp(operation, "<=")) op = ".LTE";
    else if (!strcmp(operation, ">=")) op = ".GTE";
    if (!op) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Unsupported variable comparison operator '%s'", operation);
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF %s, %s, %s, %s$, 0\n",
                         op, left, right, frame->true_label);
}

static int compile_event_loop_while(ScContext *ctx,
                                    const GbsScriptEvent *event) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    if (!args_pointer(pointer, sizeof(pointer), event, "condition")) {
        snprintf(ctx->error, sizeof(ctx->error), "While-loop condition path is too long");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_loop = 2;
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "WHILE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "WHILE_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "While-loop label is too long");
        return 0;
    }
    ctx->has_random_local = 1;
    return buffer_append(&ctx->body, "%s$:\n        VM_RPN\n", frame->true_label) &&
           emit_script_value_rpn(ctx, event->document, pointer, 0u) &&
           buffer_append(&ctx->body,
               "            .R_STOP\n"
               "        VM_IF_CONST .EQ, .ARG0, 0, %s$, 1\n",
               frame->end_label);
}

static int compile_event_loop(ScContext *ctx,
                                  const GbsScriptEvent *event) {
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_loop = 1;
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label),
                 "LOOP_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "%s$:\n", frame->true_label);
}


static int read_argument_number_default(const GbsScriptEvent *event,
                                        const char *key, double fallback,
                                        double *value) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    *value = fallback;
    if (!args_pointer(pointer, sizeof(pointer), event, key)) return 0;
    GbsJsonValueType type = gbs_json_document_value_type(event->document, pointer);
    if (type == GBS_JSON_INVALID || type == GBS_JSON_NULL) return 1;
    return read_script_number(event->document, pointer, fallback, value);
}

static int read_argument_integer_default(const GbsScriptEvent *event,
                                         const char *key, int fallback,
                                         int *value) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    *value = fallback;
    if (!args_pointer(pointer, sizeof(pointer), event, key)) return 0;
    if (gbs_json_document_value_type(event->document, pointer) == GBS_JSON_INVALID)
        return 1;
    return gbs_json_document_read_integer(event->document, pointer, value);
}

static int read_argument_boolean_default(const GbsScriptEvent *event,
                                         const char *key, int fallback,
                                         int *value) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    *value = fallback;
    if (!args_pointer(pointer, sizeof(pointer), event, key)) return 0;
    GbsJsonValueType type = gbs_json_document_value_type(event->document, pointer);
    if (type == GBS_JSON_INVALID) return 1;
    if (type == GBS_JSON_BOOLEAN)
        return gbs_json_document_read_boolean(event->document, pointer, value);
    if (type == GBS_JSON_STRING) {
        char text[16] = "";
        if (!gbs_json_document_read_string(event->document, pointer, text, sizeof(text)))
            return 0;
        *value = strcmp(text, "true") == 0 || strcmp(text, "1") == 0;
        return 1;
    }
    return 0;
}

static int append_asm_text_payload(ScContext *ctx, const char *text,
                                   const char *prefix) {
    if (!buffer_append(&ctx->body, "        VM_LOAD_TEXT 0\n            .asciz \"%s",
                       prefix ? prefix : "")) return 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char ch = *p;
        if (ch == '\n' || ch == '\r') {
            if (ch == '\r' && p[1] == '\n') p++;
            if (!buffer_append(&ctx->body, "\\012")) return 0;
        } else if (ch == '\\' || ch == '"' || ch < 32 || ch > 126) {
            if (!buffer_append(&ctx->body, "\\%03o", (unsigned)ch)) return 0;
        } else {
            char one[2] = {(char)ch, '\0'};
            if (!buffer_append(&ctx->body, "%s", one)) return 0;
        }
    }
    return buffer_append(&ctx->body, "\"\n        VM_DISPLAY_TEXT\n");
}

static int append_asm_text(ScContext *ctx, const char *text) {
    return append_asm_text_payload(ctx, text, "");
}

static unsigned count_dialogue_lines(const char *text) {
    unsigned lines = 1;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '\n') lines++;
    }
    return lines;
}



static int add_script_dependency(ScContext *ctx, const char *symbol) {
    for (size_t i = 0; i < ctx->script_dependency_count; i++) {
        if (strcmp(ctx->script_dependencies[i].symbol, symbol) == 0) return 1;
    }
    if (ctx->script_dependency_count >=
        sizeof(ctx->script_dependencies) / sizeof(ctx->script_dependencies[0])) {
        snprintf(ctx->error, sizeof(ctx->error), "A script references more than 64 custom events");
        return 0;
    }
    snprintf(ctx->script_dependencies[ctx->script_dependency_count++].symbol,
             sizeof(ctx->script_dependencies[0].symbol), "%s", symbol);
    return 1;
}

static int compile_call_custom_event(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "customEventId", id, sizeof(id))) {
        snprintf(ctx->error, sizeof(ctx->error), "Custom event call is missing its resource ID");
        return 0;
    }
    const GbsResource *resource = NULL;
    for (size_t i = 0; i < ctx->project->resource_count; i++) {
        const GbsResource *candidate = &ctx->project->resources[i];
        if (strcmp(candidate->type, "script") == 0 &&
            strcmp(candidate->id, id) == 0) {
            resource = candidate;
            break;
        }
    }
    if (!resource) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Custom event %s is not present in the project resource index", id);
        return 0;
    }
    GbsJsonDocument document;
    if (!gbs_json_document_open(&document, resource->path)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not read custom event resource");
        return 0;
    }
    size_t variable_args = 0, actor_args = 0;
    int ok = gbs_json_document_read_string(&document, "/symbol",
                                            symbol, sizeof(symbol)) &&
             gbs_json_document_object_length(&document, "/variables",
                                               &variable_args) &&
             gbs_json_document_object_length(&document, "/actors", &actor_args);
    gbs_json_document_close(&document);
    if (!ok || !safe_symbol(symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Custom event resource has invalid symbol or argument metadata");
        return 0;
    }
    if (variable_args || actor_args) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Custom event %s has actor or variable parameters; this compiler pass only accepts zero-argument custom events",
                 resource->name);
        return 0;
    }
    if (!add_script_dependency(ctx, symbol)) return 0;
    return buffer_append(&ctx->body,
                         "        VM_CALL_FAR ___bank_%s, _%s\n",
                         symbol, symbol);
}


static int compile_input_await(ScContext *ctx, const GbsScriptEvent *event) {
    static const struct { const char *name; unsigned mask; } keys[] = {
        {"left", 0x02}, {"right", 0x01}, {"up", 0x04}, {"down", 0x08},
        {"a", 0x10}, {"b", 0x20}, {"select", 0x40}, {"start", 0x80}
    };
    char pointer[GBS_SCRIPT_MAX_PATH];
    size_t count = 0;
    unsigned mask = 0;
    if (!args_pointer(pointer, sizeof(pointer), event, "input") ||
        !gbs_json_document_array_length(event->document, pointer, &count) ||
        count > 8u) {
        snprintf(ctx->error, sizeof(ctx->error), "Input wait has an invalid button list");
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        char item_pointer[GBS_SCRIPT_MAX_PATH], name[16] = "";
        if (!append_index(item_pointer, sizeof(item_pointer), pointer, i) ||
            !gbs_json_document_array_read_string(event->document, pointer, i,
                                                  name, sizeof(name))) {
            snprintf(ctx->error, sizeof(ctx->error), "Input wait contains an invalid button name");
            return 0;
        }
        int found = 0;
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            if (strcmp(name, keys[k].name) == 0) {
                mask |= keys[k].mask;
                found = 1;
                break;
            }
        }
        if (!found) {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported input button '%s'", name);
            return 0;
        }
    }
    if (!mask) mask = 255u;
    return buffer_append(&ctx->body, "        VM_INPUT_WAIT %u\n", mask);
}

static int compile_camera_shake(ScContext *ctx, const GbsScriptEvent *event) {
    char units[16] = "time", direction[24] = "horizontal";
    char pointer[GBS_SCRIPT_MAX_PATH];
    double duration = 0.5;
    if (!read_argument_string(event, "units", units, sizeof(units)))
        snprintf(units, sizeof(units), "time");
    const char *duration_key = strcmp(units, "frames") == 0 ? "frames" : "time";
    if (strcmp(units, "frames") != 0 && strcmp(units, "time") != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera shake has an unsupported duration unit");
        return 0;
    }
    if (!args_pointer(pointer, sizeof(pointer), event, duration_key) ||
        !read_script_number(event->document, pointer,
                            strcmp(units, "frames") == 0 ? 30.0 : 0.5,
                            &duration)) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera shake duration is malformed");
        return 0;
    }
    (void)read_argument_string(event, "shakeDirection", direction, sizeof(direction));
    double frame_value = strcmp(units, "frames") == 0 ? duration : ceil(duration * 60.0);
    if (frame_value < 0 || frame_value > 3600 || floor(frame_value) != frame_value) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera shake duration is outside 0-3600 frames");
        return 0;
    }
    if (frame_value == 0) return 1;
    const char *axis = NULL;
    if (strcmp(direction, "horizontal") == 0) axis = ".CAMERA_SHAKE_X";
    else if (strcmp(direction, "vertical") == 0) axis = ".CAMERA_SHAKE_Y";
    else if (strcmp(direction, "diagonal") == 0)
        axis = "^/(.CAMERA_SHAKE_X | .CAMERA_SHAKE_Y)/";
    else {
        snprintf(ctx->error, sizeof(ctx->error), "Camera shake direction is unsupported");
        return 0;
    }
    if (!args_pointer(pointer, sizeof(pointer), event, "magnitude")) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera shake magnitude is missing");
        return 0;
    }
    ctx->has_camera_local = 1;
    ctx->has_camera_dependency = 1;
    if (!buffer_append(&ctx->body,
        "        VM_SET_CONST .LOCAL_TMP0_CAMERA_SHAKE_ARGS, %.0f\n"
        "        VM_SET_CONST ^/(.LOCAL_TMP0_CAMERA_SHAKE_ARGS + 1)/, %s\n"
        "        VM_RPN\n", frame_value, axis) ||
        !emit_script_value_rpn(ctx, event->document, pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_REF_SET ^/(.LOCAL_TMP0_CAMERA_SHAKE_ARGS + 2)/\n"
            "            .R_STOP\n"
            "        VM_INVOKE b_camera_shake_frames, _camera_shake_frames, 0, .LOCAL_TMP0_CAMERA_SHAKE_ARGS\n"))
        return 0;
    return 1;
}


static int compile_camera_move(ScContext *ctx, const GbsScriptEvent *event) {
    char x_pointer[GBS_SCRIPT_MAX_PATH], y_pointer[GBS_SCRIPT_MAX_PATH];
    char units[16] = "tiles";
    double speed = 1.0;
    if (!args_pointer(x_pointer, sizeof(x_pointer), event, "x") ||
        !args_pointer(y_pointer, sizeof(y_pointer), event, "y")) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera movement coordinates are missing");
        return 0;
    }
    (void)read_argument_string(event, "units", units, sizeof(units));
    if (strcmp(units, "tiles") != 0 && strcmp(units, "pixels") != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera movement units must be tiles or pixels");
        return 0;
    }
    char speed_pointer[GBS_SCRIPT_MAX_PATH];
    if (args_pointer(speed_pointer, sizeof(speed_pointer), event, "speed") &&
        gbs_json_document_value_type(event->document, speed_pointer) == GBS_JSON_NULL)
        speed = 0.0;
    else if (!read_argument_number_default(event, "speed", 1.0, &speed)) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera movement speed is malformed");
        return 0;
    }
    if (!isfinite(speed) || speed < 0.0 || speed > 255.0) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera movement speed must be from 0 to 255");
        return 0;
    }
    ctx->has_camera_move_local = 1;
    int shift = strcmp(units, "pixels") == 0 ? 5 : 8;
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, x_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 %d\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_INT16 2560\n"
            "            .R_OPERATOR .ADD\n"
            "            .R_REF_SET .LOCAL_TMP0_CAMERA_MOVE_ARGS\n",
            shift) ||
        !emit_script_value_rpn(ctx, event->document, y_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 %d\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_INT16 2304\n"
            "            .R_OPERATOR .ADD\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_CAMERA_MOVE_ARGS + 1)/\n"
            "            .R_STOP\n", shift)) return 0;
    if (speed <= 0.0)
        return buffer_append(&ctx->body,
                             "        VM_CAMERA_SET_POS .LOCAL_TMP0_CAMERA_MOVE_ARGS\n");
    return buffer_append(&ctx->body,
        "        VM_CAMERA_MOVE_TO .LOCAL_TMP0_CAMERA_MOVE_ARGS, %.0f, .CAMERA_UNLOCK\n",
        floor(speed * 32.0 + 0.5));
}

static int compile_camera_set_lock(ScContext *ctx,
                                   const GbsScriptEvent *event) {
    static const char *const axis_names[] = {"x", "y"};
    static const unsigned axis_values[] = {1u, 2u};
    static const char *const prevent_names[] = {"left", "right", "up", "down"};
    static const unsigned prevent_values[] = {1u, 2u, 4u, 8u};
    unsigned axis = 0, unused = 0, prevent = 0;
    if (!read_argument_string_array(event, "axis", axis_names, 2,
                                    &axis, axis_values, ctx->error, sizeof(ctx->error)) ||
        !read_argument_string_array(event, "preventScroll", prevent_names, 4,
                                    &prevent, prevent_values, ctx->error, sizeof(ctx->error)))
        return 0;
    if (!axis) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera lock must specify at least one axis");
        return 0;
    }
    ctx->has_actor_local = 1;
    if (!buffer_append(&ctx->body,
        "        VM_SET_CONST .LOCAL_TMP0_ACTOR, 0\n"
        "        VM_ACTOR_GET_POS .LOCAL_TMP0_ACTOR\n"
        "        VM_RPN\n"
        "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 1)/\n"
        "            .R_INT16 256\n"
        "            .R_OPERATOR .ADD\n"
        "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 2)/\n"
        "            .R_INT16 256\n"
        "            .R_OPERATOR .ADD\n"
        "            .R_STOP\n")) return 0;
    if (!buffer_append(&ctx->body, "        VM_CAMERA_SET_POS .ARG1\n")) return 0;
    if (!buffer_append(&ctx->body, "        VM_CAMERA_MOVE_TO .ARG1, 0, ")) return 0;
    int wrote = 0;
#define CAM_FLAG(bit, label) do { \
    if ((bit)) { \
        if (wrote && !buffer_append(&ctx->body, " | ")) return 0; \
        if (!buffer_append(&ctx->body, "%s", (label))) return 0; \
        wrote = 1; \
    } \
} while (0)
    CAM_FLAG(axis & 1u, ".CAMERA_LOCK_X");
    CAM_FLAG(axis & 2u, ".CAMERA_LOCK_Y");
    CAM_FLAG(prevent & 1u, ".CAMERA_LOCK_X_MIN");
    CAM_FLAG(prevent & 2u, ".CAMERA_LOCK_X_MAX");
    CAM_FLAG(prevent & 4u, ".CAMERA_LOCK_Y_MIN");
    CAM_FLAG(prevent & 8u, ".CAMERA_LOCK_Y_MAX");
#undef CAM_FLAG
    if (!wrote && !buffer_append(&ctx->body, "0")) return 0;
    (void)unused;
    return buffer_append(&ctx->body, "\n        VM_POP 2\n");
}

static int compile_camera_property(ScContext *ctx,
                                   const GbsScriptEvent *event) {
    char property[64] = "", pointer[GBS_SCRIPT_MAX_PATH];
    if (!read_argument_string(event, "property", property, sizeof(property)) ||
        !args_pointer(pointer, sizeof(pointer), event, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "Camera property event is malformed");
        return 0;
    }
    const char *symbol = NULL;
    int clamp_deadzone = 0;
    if (strcmp(property, "camera_deadzone_x") == 0 ||
        strcmp(property, "camera_deadzone_y") == 0) {
        symbol = property;
        clamp_deadzone = 1;
    } else if (strcmp(property, "camera_offset_x") == 0 ||
               strcmp(property, "camera_offset_y") == 0) {
        symbol = property;
    } else {
        snprintf(ctx->error, sizeof(ctx->error), "Unsupported camera property '%s'", property);
        return 0;
    }
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, pointer, 0u)) return 0;
    if (clamp_deadzone &&
        !buffer_append(&ctx->body,
            "            .R_INT16 0\n"
            "            .R_OPERATOR .MAX\n"
            "            .R_INT16 40\n"
            "            .R_OPERATOR .MIN\n")) return 0;
    return buffer_append(&ctx->body,
        "            .R_REF_SET ^/(_%s)/\n"
        "            .R_STOP\n", symbol);
}


static int compile_scene_switch(ScContext *ctx, const GbsScriptEvent *event) {
    char scene_id[GBS_MODEL_TEXT_CAP] = "", direction[16] = "down";
    char x_pointer[GBS_SCRIPT_MAX_PATH], y_pointer[GBS_SCRIPT_MAX_PATH];
    int fade_speed = 2;
    if (!read_argument_string(event, "sceneId", scene_id, sizeof(scene_id)) ||
        !args_pointer(x_pointer, sizeof(x_pointer), event, "x") ||
        !args_pointer(y_pointer, sizeof(y_pointer), event, "y") ||
        !read_argument_integer_default(event, "fadeSpeed", 2, &fade_speed) ||
        fade_speed < 0 || fade_speed > 6) {
        snprintf(ctx->error, sizeof(ctx->error), "Scene switch arguments are malformed");
        return 0;
    }
    (void)read_argument_string(event, "direction", direction, sizeof(direction));
    const GbsResource *scene = NULL;
    for (size_t i = 0; i < ctx->project->resource_count; i++) {
        const GbsResource *candidate = &ctx->project->resources[i];
        if (strcmp(candidate->type, "scene") == 0 &&
            strcmp(candidate->id, scene_id) == 0) {
            scene = candidate;
            break;
        }
    }
    if (!scene) {
        snprintf(ctx->error, sizeof(ctx->error), "Scene %s does not exist in the project", scene_id);
        return 0;
    }
    char symbol[SC_TEXT_CAP] = "";
    if (!gbs_json_read_string(scene->path, "symbol", symbol, sizeof(symbol)) ||
        !safe_symbol(symbol) || !add_asset_dependency(ctx, symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Destination scene has an invalid GBVM symbol");
        return 0;
    }
    if (fade_speed > 0) {
        static const unsigned fade_speeds[] = {0x00, 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F};
        ctx->has_fade_dependency = 1;
        if (!buffer_append(&ctx->body,
            "        VM_SET_CONST_INT8 _fade_frames_per_step, 0x%02X\n"
            "        VM_FADE_OUT 1\n", fade_speeds[fade_speed])) return 0;
    }
    ctx->has_actor_local = 1;
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, x_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 8\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 1)/\n") ||
        !emit_script_value_rpn(ctx, event->document, y_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 8\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 2)/\n"
            "            .R_STOP\n"
            "        VM_SET_CONST .LOCAL_TMP0_ACTOR, 0\n"
            "        VM_ACTOR_SET_POS .LOCAL_TMP0_ACTOR\n")) return 0;
    const char *dir = NULL;
    if (strcmp(direction, "down") == 0) dir = ".DIR_DOWN";
    else if (strcmp(direction, "left") == 0) dir = ".DIR_LEFT";
    else if (strcmp(direction, "right") == 0) dir = ".DIR_RIGHT";
    else if (strcmp(direction, "up") == 0) dir = ".DIR_UP";
    else {
        snprintf(ctx->error, sizeof(ctx->error), "Scene switch direction is invalid");
        return 0;
    }
    ctx->has_camera_settings_dependency = 1;
    return buffer_append(&ctx->body,
        "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, %s\n"
        "        VM_SET_CONST_INT8 _camera_settings, .CAMERA_LOCK\n"
        "        VM_RAISE EXCEPTION_CHANGE_SCENE, 3\n"
        "        IMPORT_FAR_PTR_DATA _%s\n", dir, symbol);
}

static int compile_scene_state_event(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    int fade_speed = 2;
    if (strcmp(event->command, "EVENT_SCENE_PUSH_STATE") == 0)
        return buffer_append(&ctx->body, "        VM_SCENE_PUSH\n");
    if (strcmp(event->command, "EVENT_SCENE_RESET_STATE") == 0)
        return buffer_append(&ctx->body, "        VM_SCENE_STACK_RESET\n");
    if (strcmp(event->command, "EVENT_SCENE_UPDATE_PAUSE") == 0 ||
        strcmp(event->command, "EVENT_SCENE_UPDATE_RESUME") == 0) {
        ctx->has_scene_update_dependency = 1;
        return buffer_append(&ctx->body, "        VM_SET_CONST_INT8 _pause_state_update, %d\n",
            strcmp(event->command, "EVENT_SCENE_UPDATE_PAUSE") == 0 ? 1 : 0);
    }
    if (!read_argument_integer_default(event, "fadeSpeed", 2, &fade_speed) ||
        fade_speed < 0 || fade_speed > 6) {
        snprintf(ctx->error, sizeof(ctx->error), "Scene state fade speed is invalid");
        return 0;
    }
    if (fade_speed > 0) {
        static const unsigned fade_speeds[] = {0x00, 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F};
        ctx->has_fade_dependency = 1;
        if (!buffer_append(&ctx->body,
            "        VM_SET_CONST_INT8 _fade_frames_per_step, 0x%02X\n"
            "        VM_FADE_OUT 1\n", fade_speeds[fade_speed])) return 0;
    }
    ctx->has_camera_settings_dependency = 1;
    if (!buffer_append(&ctx->body,
        "        VM_SET_CONST_INT8 _camera_settings, .CAMERA_LOCK\n")) return 0;
    if (strcmp(event->command, "EVENT_SCENE_POP_STATE") == 0)
        return buffer_append(&ctx->body, "        VM_SCENE_POP\n        VM_STOP\n");
    if (strcmp(event->command, "EVENT_SCENE_POP_ALL_STATE") == 0)
        return buffer_append(&ctx->body, "        VM_SCENE_POP_ALL\n        VM_STOP\n");
    return 0;
}

static int compile_music_play(ScContext *ctx, const GbsScriptEvent *event) {
    char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
    int loop = 0;
    if (!read_argument_string(event, "musicId", id, sizeof(id)) ||
        !read_argument_boolean_default(event, "loop", 0, &loop)) {
        snprintf(ctx->error, sizeof(ctx->error), "Music play arguments are malformed");
        return 0;
    }
    const GbsResource *music = NULL;
    for (size_t i = 0; i < ctx->project->resource_count; i++) {
        const GbsResource *candidate = &ctx->project->resources[i];
        if (strcmp(candidate->type, "music") == 0 &&
            strcmp(candidate->id, id) == 0) {
            music = candidate;
            break;
        }
    }
    if (!music || !gbs_json_read_string(music->path, "symbol", symbol, sizeof(symbol)) ||
        !safe_symbol(symbol) || !add_asset_dependency(ctx, symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Music resource is missing or lacks a valid data symbol");
        return 0;
    }
    return buffer_append(&ctx->body,
        "        VM_MUSIC_PLAY ___bank_%s, _%s, %s\n",
        symbol, symbol, loop ? ".MUSIC_LOOP" : ".MUSIC_NO_LOOP");
}

static int compile_overlay_event(ScContext *ctx, const GbsScriptEvent *event) {
    int x = 0, y = 0, speed = -3;
    if (strcmp(event->command, "EVENT_OVERLAY_HIDE") == 0)
        return buffer_append(&ctx->body, "        VM_OVERLAY_HIDE\n");
    if (!read_argument_integer_default(event, "x", 0, &x) ||
        !read_argument_integer_default(event, "y", 0, &y)) {
        snprintf(ctx->error, sizeof(ctx->error), "Overlay coordinates are invalid");
        return 0;
    }
    if (x < 0 || x > 20 || y < 0 || y > 18) {
        snprintf(ctx->error, sizeof(ctx->error), "Overlay coordinates must be within the 20 by 18 tile screen");
        return 0;
    }
    if (strcmp(event->command, "EVENT_OVERLAY_SHOW") == 0) {
        char color[16] = "black";
        (void)read_argument_string(event, "color", color, sizeof(color));
        if (strcmp(color, "black") != 0 && strcmp(color, "white") != 0) {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported overlay fill color '%s'", color);
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_OVERLAY_SHOW %d, %d, %d, 0\n",
                             x, y, strcmp(color, "white") == 0 ? 1 : 0);
    }
    if (strcmp(event->command, "EVENT_OVERLAY_MOVE_TO") == 0) {
        if (!read_argument_integer_default(event, "speed", -3, &speed) ||
            speed < -3 || speed > 7) {
            snprintf(ctx->error, sizeof(ctx->error), "Overlay movement speed is invalid");
            return 0;
        }
        if (speed == -3) {
            if (!buffer_append(&ctx->body,
                "        VM_OVERLAY_MOVE_TO %d, %d, .OVERLAY_SPEED_INSTANT\n", x, y)) return 0;
        } else {
            if (!buffer_append(&ctx->body,
                "        VM_OVERLAY_MOVE_TO %d, %d, %d\n", x, y, speed)) return 0;
        }
        return buffer_append(&ctx->body, "        VM_OVERLAY_WAIT .UI_NONMODAL, .UI_WAIT_WINDOW\n");
    }
    return 0;
}

static int compile_text_animation_speed(ScContext *ctx,
                                        const GbsScriptEvent *event) {
    int speed_in = 0, speed_out = 0, text_speed = 1, allow_fast_forward = 1;
    if (!read_argument_integer_default(event, "speedIn", 0, &speed_in) ||
        !read_argument_integer_default(event, "speedOut", 0, &speed_out) ||
        !read_argument_integer_default(event, "speed", 1, &text_speed) ||
        !read_argument_boolean_default(event, "allowFastForward", 1,
                                        &allow_fast_forward) ||
        speed_in < -3 || speed_in > 7 || speed_out < -3 || speed_out > 7 ||
        text_speed < 0 || text_speed > 7) {
        snprintf(ctx->error, sizeof(ctx->error), "Text animation speed settings are invalid");
        return 0;
    }
    ctx->has_text_dependency = 1;
    if (!buffer_append(&ctx->body,
        "        VM_SET_CONST_INT8 _text_ff_joypad, %d\n"
        "        VM_SET_CONST_INT8 _text_draw_speed, %d\n",
        allow_fast_forward ? 1 : 0, text_speed)) return 0;
    if (speed_out == -3) {
        if (!buffer_append(&ctx->body, "        VM_SET_CONST_INT8 _text_out_speed, .OVERLAY_SPEED_INSTANT\n")) return 0;
    } else if (!buffer_append(&ctx->body, "        VM_SET_CONST_INT8 _text_out_speed, %d\n", speed_out)) return 0;
    if (speed_in == -3) {
        if (!buffer_append(&ctx->body, "        VM_SET_CONST_INT8 _text_in_speed, .OVERLAY_SPEED_INSTANT\n")) return 0;
    } else if (!buffer_append(&ctx->body, "        VM_SET_CONST_INT8 _text_in_speed, %d\n", speed_in)) return 0;
    return 1;
}


static int compile_text_draw(ScContext *ctx, const GbsScriptEvent *event) {
    char text[1024] = "", location[16] = "background";
    char pointer[GBS_SCRIPT_MAX_PATH], prefix[64];
    double x_value = 1.0, y_value = 1.0;
    if (!read_argument_string(event, "text", text, sizeof(text)) ||
        !args_pointer(pointer, sizeof(pointer), event, "x") ||
        !read_script_number(event->document, pointer, 1.0, &x_value) ||
        !args_pointer(pointer, sizeof(pointer), event, "y") ||
        !read_script_number(event->document, pointer, 1.0, &y_value)) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Text draw currently requires literal text and numeric coordinates");
        return 0;
    }
    (void)read_argument_string(event, "location", location, sizeof(location));
    if ((strcmp(location, "background") != 0 && strcmp(location, "overlay") != 0) ||
        floor(x_value) != x_value || floor(y_value) != y_value ||
        x_value < -32768 || x_value > 65535 ||
        y_value < -32768 || y_value > 65535) {
        snprintf(ctx->error, sizeof(ctx->error), "Text draw coordinates or layer are invalid");
        return 0;
    }
    unsigned x = ((unsigned)((long)x_value + 1L)) & 31u;
    unsigned y = ((unsigned)((long)y_value + 1L)) & 31u;
    int n = snprintf(prefix, sizeof(prefix), "\\003\\%03o\\%03o\\001\\001", x, y);
    if (n < 0 || (size_t)n >= sizeof(prefix)) {
        snprintf(ctx->error, sizeof(ctx->error), "Text draw position encoding failed");
        return 0;
    }
    if (!buffer_append(&ctx->body, "        VM_SWITCH_TEXT_LAYER %s\n",
                       strcmp(location, "background") == 0
                           ? ".TEXT_LAYER_BKG" : ".TEXT_LAYER_WIN") ||
        !append_asm_text_payload(ctx, text, prefix) ||
        !buffer_append(&ctx->body,
                       "        VM_OVERLAY_WAIT .UI_NONMODAL, .UI_WAIT_TEXT\n")) return 0;
    if (strcmp(location, "background") == 0)
        return buffer_append(&ctx->body,
                             "        VM_SWITCH_TEXT_LAYER .TEXT_LAYER_WIN\n");
    return 1;
}

static int compile_text_dialogue(ScContext *ctx, const GbsScriptEvent *event) {
    char text_pointer[GBS_SCRIPT_MAX_PATH];
    char position[16] = "bottom", close_when[16] = "key", close_button[16] = "a";
    int min_height = 4, max_height = 7, text_x = 1, text_y = 1, text_height = 5;
    int show_frame = 1, clear_previous = 1, close_delay = 0;
    int speed_in = -1, speed_out = -1;
    if (!args_pointer(text_pointer, sizeof(text_pointer), event, "text") ||
        !read_argument_integer_default(event, "minHeight", 4, &min_height) ||
        !read_argument_integer_default(event, "maxHeight", 7, &max_height) ||
        !read_argument_integer_default(event, "textX", 1, &text_x) ||
        !read_argument_integer_default(event, "textY", 1, &text_y) ||
        !read_argument_integer_default(event, "textHeight", 5, &text_height) ||
        !read_argument_integer_default(event, "speedIn", -1, &speed_in) ||
        !read_argument_integer_default(event, "speedOut", -1, &speed_out) ||
        !read_argument_integer_default(event, "closeDelayFrames", 30, &close_delay) ||
        !read_argument_boolean_default(event, "showFrame", 1, &show_frame) ||
        !read_argument_boolean_default(event, "clearPrevious", 1, &clear_previous)) {
        snprintf(ctx->error, sizeof(ctx->error), "Dialogue settings contain invalid values");
        return 0;
    }
    (void)read_argument_string(event, "position", position, sizeof(position));
    (void)read_argument_string(event, "closeWhen", close_when, sizeof(close_when));
    (void)read_argument_string(event, "closeButton", close_button, sizeof(close_button));
    if (min_height < 1 || min_height > 18 || max_height < min_height ||
        max_height > 18 || text_height < 1 || text_height > 18 ||
        text_x < -20 || text_x > 20 || text_y < -18 || text_y > 18 ||
        close_delay < 0 || close_delay > 3600 ||
        speed_in < -3 || speed_in > 7 || speed_out < -3 || speed_out > 7 ||
        (strcmp(position, "top") != 0 && strcmp(position, "bottom") != 0) ||
        (strcmp(close_when, "key") != 0 && strcmp(close_when, "text") != 0 &&
         strcmp(close_when, "notModal") != 0) ||
        (strcmp(close_button, "a") != 0 && strcmp(close_button, "b") != 0 &&
         strcmp(close_button, "any") != 0)) {
        snprintf(ctx->error, sizeof(ctx->error), "Dialogue layout or close behavior is outside GB Studio's supported range");
        return 0;
    }

    size_t text_count = 1;
    GbsJsonValueType text_type =
        gbs_json_document_value_type(event->document, text_pointer);
    if (text_type == GBS_JSON_ARRAY) {
        if (!gbs_json_document_array_length(event->document, text_pointer, &text_count) ||
            text_count == 0 || text_count > 64u) {
            snprintf(ctx->error, sizeof(ctx->error), "Dialogue text sequence is empty or exceeds 64 pages");
            return 0;
        }
    } else if (text_type != GBS_JSON_STRING) {
        snprintf(ctx->error, sizeof(ctx->error), "Dialogue text must be a string or array of strings");
        return 0;
    }

    char *pages = (char *)calloc(text_count, 1024u);
    if (!pages) {
        snprintf(ctx->error, sizeof(ctx->error), "Not enough memory to stage dialogue text");
        return 0;
    }
    unsigned max_lines = 1;
    int valid = 1;
    for (size_t i = 0; i < text_count; i++) {
        char *page = pages + i * 1024u;
        if (text_type == GBS_JSON_ARRAY)
            valid = gbs_json_document_array_read_string(event->document, text_pointer,
                                                         i, page, 1024u);
        else
            valid = gbs_json_document_read_string(event->document, text_pointer,
                                                   page, 1024u);
        if (!valid) break;
        unsigned lines = count_dialogue_lines(page);
        if (lines > max_lines) max_lines = lines;
    }
    if (!valid) {
        free(pages);
        snprintf(ctx->error, sizeof(ctx->error), "Dialogue text contains an invalid or oversized page");
        return 0;
    }

    unsigned content_lines = max_lines < (unsigned)text_height ? max_lines : (unsigned)text_height;
    int height_value = (int)content_lines + text_y + (show_frame ? 1 : 0);
    if (height_value < min_height) height_value = min_height;
    if (height_value > max_height) height_value = max_height;
    unsigned raw_height = (unsigned)height_value;
    int box_y = strcmp(position, "top") == 0 ? 0 : 18 - (int)raw_height;
    int x = text_x;
    int width = (show_frame ? 19 : 20) - text_x;
    int modal = strcmp(close_when, "notModal") != 0;
    char text_prefix[64] = "";
    if (text_x != 1 || text_y != 1) {
        int prefix_length = snprintf(text_prefix, sizeof(text_prefix),
            "\\003\\%03o\\%03o", (unsigned)(text_x + 1) & 31u,
            (unsigned)(text_y + 1) & 31u);
        if (prefix_length < 0 || (size_t)prefix_length >= sizeof(text_prefix)) {
            free(pages);
            snprintf(ctx->error, sizeof(ctx->error), "Dialogue cursor position encoding failed");
            return 0;
        }
    }
    if (strcmp(position, "top") == 0) {
        ctx->has_overlay_dependency = 1;
        if (!buffer_append(&ctx->body,
            "        VM_PUSH_CONST 0\n"
            "        VM_GET_UINT8 .ARG0, _overlay_cut_scanline\n"
            "        VM_SET_CONST_UINT8 _overlay_cut_scanline, %u\n",
            raw_height * 8u - 1u)) {
            free(pages);
            return 0;
        }
    }

    int ok = 1;
    for (size_t i = 0; ok && i < text_count; i++) {
        const char *page = pages + i * 1024u;
        if (clear_previous)
            ok = buffer_append(&ctx->body,
                "        VM_OVERLAY_CLEAR 0, 0, 20, %u, .UI_COLOR_WHITE, %s\n",
                raw_height, show_frame ? ".UI_DRAW_FRAME" : "0");
        if (ok && i == 0) {
            ok = buffer_append(&ctx->body,
                "        VM_OVERLAY_MOVE_TO 0, 18, .OVERLAY_SPEED_INSTANT\n");
            if (ok && speed_in == -3)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_MOVE_TO 0, %d, .OVERLAY_SPEED_INSTANT\n", box_y);
            else if (ok && speed_in == -1)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_MOVE_TO 0, %d, .OVERLAY_IN_SPEED\n", box_y);
            else if (ok)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_MOVE_TO 0, %d, %d\n", box_y, speed_in);
            if (ok)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_SET_SCROLL %d, %d, %d, %d, .UI_COLOR_WHITE\n",
                    x, text_y, width, text_height);
        }
        if (ok)
            ok = buffer_append(&ctx->body, "        VM_SWITCH_TEXT_LAYER .TEXT_LAYER_WIN\n") &&
                 append_asm_text_payload(ctx, page, text_prefix);
        if (ok && modal)
            ok = buffer_append(&ctx->body,
                "        VM_OVERLAY_WAIT .UI_MODAL, ^/(.UI_WAIT_WINDOW | .UI_WAIT_TEXT%s)/\n",
                strcmp(close_when, "key") == 0 ?
                    (strcmp(close_button, "a") == 0 ? " | .UI_WAIT_BTN_A" :
                     strcmp(close_button, "b") == 0 ? " | .UI_WAIT_BTN_B" :
                     " | .UI_WAIT_BTN_ANY") : "");
        if (ok && strcmp(close_when, "text") == 0 && close_delay > 0) {
            if (close_delay < 5) {
                for (int frame = 0; ok && frame < close_delay; frame++)
                    ok = buffer_append(&ctx->body, "        VM_IDLE\n");
            } else {
                ctx->has_wait_local = 1;
                ctx->has_wait_call = 1;
                ok = buffer_append(&ctx->body,
                    "        VM_SET_CONST .LOCAL_TMP0_WAIT_ARGS, %d\n"
                    "        VM_INVOKE b_wait_frames, _wait_frames, 0, .LOCAL_TMP0_WAIT_ARGS\n",
                    close_delay);
            }
        }
        if (ok && i + 1u == text_count && modal) {
            if (speed_out == -3)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_MOVE_TO 0, 18, .OVERLAY_SPEED_INSTANT\n");
            else if (speed_out == -1)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_MOVE_TO 0, 18, .OVERLAY_OUT_SPEED\n");
            else
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_MOVE_TO 0, 18, %d\n", speed_out);
            if (ok)
                ok = buffer_append(&ctx->body,
                    "        VM_OVERLAY_WAIT .UI_MODAL, ^/(.UI_WAIT_WINDOW | .UI_WAIT_TEXT)/\n");
            if (ok && strcmp(position, "top") == 0)
                ok = buffer_append(&ctx->body,
                    "        VM_IDLE\n"
                    "        VM_SET_CONST_UINT8 _overlay_cut_scanline, .ARG0\n"
                    "        VM_POP 1\n");
        }
    }
    free(pages);
    return ok;
}

static int compile_if_variable(ScContext *ctx, const GbsScriptEvent *event,
                               int invert) {
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Conditional event has an invalid variable");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label),
                 "IF_TRUE_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label),
                 "IF_FALSE_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label),
                 "IF_END_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF_CONST %s, %s, 0, %s$, 0\n",
                         invert ? ".EQ" : ".NE", variable, frame->true_label);
}

static int finish_conditionals(ScContext *ctx) {
    while (ctx->conditional_depth) {
        if (!close_conditional_frame(ctx)) return 0;
    }
    return 1;
}


static int resolve_script_actor(ScContext *ctx, const GbsScriptEvent *event,
                                const char *actor_id, int *actor_index) {
    if (!actor_id || !actor_id[0] || strcmp(actor_id, "$player$") == 0) {
        *actor_index = 0;
        return 1;
    }
    if (strcmp(actor_id, "$self$") == 0) {
        *actor_index = strcmp(ctx->current_source.owner_type, "actor") == 0
            ? (int)ctx->current_source.entity_index + 1 : 0;
        if (*actor_index < 0 || *actor_index > 255) {
            snprintf(ctx->error, sizeof(ctx->error), "Current actor index is outside the GBVM range");
            return 0;
        }
        return 1;
    }
    char pointer[GBS_SCRIPT_MAX_PATH], child[GBS_SCRIPT_MAX_PATH];
    size_t count = 0;
    if (!gbs_json_document_array_length(event->document, "/actors", &count)) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor reference cannot be resolved outside a scene actor list");
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        if (!append_index(pointer, sizeof(pointer), "/actors", i) ||
            !append_pointer(child, sizeof(child), pointer, "id")) return 0;
        if (gbs_json_document_read_string(event->document, child, id, sizeof(id)) &&
            strcmp(id, actor_id) == 0) {
            if (i >= 255u) {
                snprintf(ctx->error, sizeof(ctx->error), "Actor index exceeds GB Studio's runtime limit");
                return 0;
            }
            *actor_index = (int)i + 1;
            return 1;
        }
    }
    snprintf(ctx->error, sizeof(ctx->error), "Actor ID %s does not exist in the containing scene", actor_id);
    return 0;
}

static int prepare_actor_reference(ScContext *ctx, const GbsScriptEvent *event,
                                   int *actor_index) {
    char actor_id[GBS_MODEL_TEXT_CAP] = "";
    if (!read_argument_string(event, "actorId", actor_id, sizeof(actor_id)) ||
        !resolve_script_actor(ctx, event, actor_id, actor_index)) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Actor event has an invalid actor reference");
        return 0;
    }
    ctx->has_actor_local = 1;
    return buffer_append(&ctx->body,
                         "        VM_SET_CONST .LOCAL_TMP0_ACTOR, %d\n",
                         *actor_index);
}

static int compile_actor_set_position(ScContext *ctx,
                                      const GbsScriptEvent *event,
                                      int relative) {
    int actor_index = 0;
    char units[16] = "tiles", x_pointer[GBS_SCRIPT_MAX_PATH];
    char y_pointer[GBS_SCRIPT_MAX_PATH];
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !args_pointer(x_pointer, sizeof(x_pointer), event, "x") ||
        !args_pointer(y_pointer, sizeof(y_pointer), event, "y")) return 0;
    (void)read_argument_string(event, "units", units, sizeof(units));
    int shift = strcmp(units, "pixels") == 0 ? 5 : 8;
    if (strcmp(units, "pixels") != 0 && strcmp(units, "tiles") != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor position units must be tiles or pixels");
        return 0;
    }
    if (relative &&
        !buffer_append(&ctx->body, "        VM_ACTOR_GET_POS .LOCAL_TMP0_ACTOR\n"))
        return 0;
    if (!buffer_append(&ctx->body, "        VM_RPN\n")) return 0;
    if (relative && !buffer_append(&ctx->body, "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 1)/\n"))
        return 0;
    if (!emit_script_value_rpn(ctx, event->document, x_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 %d\n"
            "            .R_OPERATOR .SHL\n", shift)) return 0;
    if (!buffer_append(&ctx->body, "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 1)/\n"))
        return 0;
    if (relative && !buffer_append(&ctx->body, "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 2)/\n"))
        return 0;
    if (!emit_script_value_rpn(ctx, event->document, y_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 %d\n"
            "            .R_OPERATOR .SHL\n", shift)) return 0;
    if (relative && !buffer_append(&ctx->body, "            .R_OPERATOR .ADD\n")) return 0;
    if (!buffer_append(&ctx->body,
        "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 2)/\n"
        "            .R_STOP\n"
        "        VM_ACTOR_SET_POS .LOCAL_TMP0_ACTOR\n")) return 0;
    return 1;
}

static int compile_actor_set_direction(ScContext *ctx,
                                       const GbsScriptEvent *event) {
    int actor_index = 0;
    char value_pointer[GBS_SCRIPT_MAX_PATH], type_pointer[GBS_SCRIPT_MAX_PATH];
    char type[24] = "", direction[16] = "down";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !args_pointer(value_pointer, sizeof(value_pointer), event, "direction") ||
        !append_pointer(type_pointer, sizeof(type_pointer), value_pointer, "type") ||
        !gbs_json_document_read_string(event->document, type_pointer, type, sizeof(type))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Actor direction event is malformed");
        return 0;
    }
    if (strcmp(type, "direction") == 0) {
        char value_pointer2[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value_pointer2, sizeof(value_pointer2), value_pointer, "value") ||
            !gbs_json_document_read_string(event->document, value_pointer2, direction, sizeof(direction))) return 0;
        const char *op = !strcmp(direction, "left") ? ".DIR_LEFT" :
                         !strcmp(direction, "right") ? ".DIR_RIGHT" :
                         !strcmp(direction, "up") ? ".DIR_UP" :
                         !strcmp(direction, "down") ? ".DIR_DOWN" : NULL;
        if (!op) {
            snprintf(ctx->error, sizeof(ctx->error), "Unknown actor direction '%s'", direction);
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, %s\n", op);
    }
    if (strcmp(type, "number") == 0) {
        double value = 0;
        char value_pointer2[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value_pointer2, sizeof(value_pointer2), value_pointer, "value") ||
            !gbs_json_document_read_number(event->document, value_pointer2, &value) ||
            floor(value) != value || value < 0 || value > 3) {
            snprintf(ctx->error, sizeof(ctx->error), "Actor direction numeric value must be 0-3");
            return 0;
        }
        static const char *const dirs[] = {".DIR_DOWN", ".DIR_LEFT", ".DIR_RIGHT", ".DIR_UP"};
        return buffer_append(&ctx->body, "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, %s\n",
                             dirs[(int)value]);
    }
    static const char *const labels[] = {
        "ACTOR_DIR_LEFT", "ACTOR_DIR_RIGHT", "ACTOR_DIR_UP", "ACTOR_DIR_END"
    };
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, value_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 1)/\n"
            "            .R_STOP\n"
            "        VM_IF_CONST .EQ, ^/(.LOCAL_TMP0_ACTOR + 1)/, .DIR_LEFT, %s_%lu$, 0\n"
            "        VM_IF_CONST .EQ, ^/(.LOCAL_TMP0_ACTOR + 1)/, .DIR_RIGHT, %s_%lu$, 0\n"
            "        VM_IF_CONST .EQ, ^/(.LOCAL_TMP0_ACTOR + 1)/, .DIR_UP, %s_%lu$, 0\n"
            "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, .DIR_DOWN\n"
            "        VM_JUMP %s_%lu$\n"
            "%s_%lu$:\n"
            "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, .DIR_LEFT\n"
            "        VM_JUMP %s_%lu$\n"
            "%s_%lu$:\n"
            "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, .DIR_RIGHT\n"
            "        VM_JUMP %s_%lu$\n"
            "%s_%lu$:\n"
            "        VM_ACTOR_SET_DIR .LOCAL_TMP0_ACTOR, .DIR_UP\n"
            "%s_%lu$:\n",
            labels[0], (unsigned long)event->ordinal,
            labels[1], (unsigned long)event->ordinal,
            labels[2], (unsigned long)event->ordinal,
            labels[3], (unsigned long)event->ordinal,
            labels[0], (unsigned long)event->ordinal,
            labels[3], (unsigned long)event->ordinal,
            labels[1], (unsigned long)event->ordinal,
            labels[3], (unsigned long)event->ordinal,
            labels[2], (unsigned long)event->ordinal,
            labels[3], (unsigned long)event->ordinal)) return 0;
    return 1;
}

static int compile_actor_set_frame(ScContext *ctx,
                                   const GbsScriptEvent *event) {
    int actor_index = 0;
    char frame_pointer[GBS_SCRIPT_MAX_PATH];
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !args_pointer(frame_pointer, sizeof(frame_pointer), event, "frame") ||
        !buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, frame_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 1)/\n"
            "            .R_STOP\n"
            "        VM_ACTOR_SET_ANIM_FRAME .LOCAL_TMP0_ACTOR\n")) return 0;
    return 1;
}

static int compile_actor_activate(ScContext *ctx,
                                  const GbsScriptEvent *event, int activate) {
    int actor_index = 0;
    if (!prepare_actor_reference(ctx, event, &actor_index)) return 0;
    return buffer_append(&ctx->body, "        %s .LOCAL_TMP0_ACTOR\n",
                         activate ? "VM_ACTOR_ACTIVATE" : "VM_ACTOR_DEACTIVATE");
}

static int add_asset_dependency(ScContext *ctx, const char *symbol) {
    for (size_t i = 0; i < ctx->asset_dependency_count; i++) {
        if (strcmp(ctx->asset_dependencies[i].symbol, symbol) == 0) return 1;
    }
    if (ctx->asset_dependency_count >=
        sizeof(ctx->asset_dependencies) / sizeof(ctx->asset_dependencies[0])) {
        snprintf(ctx->error, sizeof(ctx->error), "A script references more than 64 asset symbols");
        return 0;
    }
    snprintf(ctx->asset_dependencies[ctx->asset_dependency_count++].symbol,
             sizeof(ctx->asset_dependencies[0].symbol), "%s", symbol);
    return 1;
}

static int compile_actor_set_sprite(ScContext *ctx,
                                    const GbsScriptEvent *event) {
    int actor_index = 0;
    char sprite_id[GBS_MODEL_TEXT_CAP] = "";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_string(event, "spriteSheetId", sprite_id, sizeof(sprite_id))) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor sprite change is missing its sprite sheet ID");
        return 0;
    }
    const GbsResource *sprite = NULL;
    for (size_t i = 0; i < ctx->project->resource_count; i++) {
        if (strcmp(ctx->project->resources[i].type, "sprite") == 0 &&
            strcmp(ctx->project->resources[i].id, sprite_id) == 0) {
            sprite = &ctx->project->resources[i];
            break;
        }
    }
    if (!sprite) {
        snprintf(ctx->error, sizeof(ctx->error), "Sprite sheet %s does not exist in the project", sprite_id);
        return 0;
    }
    GbsJsonDocument document;
    char symbol[SC_TEXT_CAP] = "";
    int valid = gbs_json_document_open(&document, sprite->path) &&
                gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol));
    if (valid) gbs_json_document_close(&document);
    if (!valid || !safe_symbol(symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Sprite sheet resource has an invalid GBVM symbol");
        return 0;
    }
    if (!add_asset_dependency(ctx, symbol)) return 0;
    return buffer_append(&ctx->body,
        "        VM_ACTOR_SET_SPRITESHEET .LOCAL_TMP0_ACTOR, ___bank_%s, _%s\n",
        symbol, symbol);
}



static int read_argument_string_array(const GbsScriptEvent *event,
                                      const char *key,
                                      const char *const *allowed,
                                      size_t allowed_count,
                                      unsigned *mask,
                                      const unsigned *bits,
                                      char *error, size_t error_capacity) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    size_t count = 0;
    *mask = 0;
    *bits = 0;
    if (!args_pointer(pointer, sizeof(pointer), event, key) ||
        !gbs_json_document_array_length(event->document, pointer, &count) ||
        count > 16u) {
        snprintf(error, error_capacity, "Event array argument '%s' is malformed", key);
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        char value[32] = "";
        if (!gbs_json_document_array_read_string(event->document, pointer, i,
                                                  value, sizeof(value))) {
            snprintf(error, error_capacity, "Event array argument '%s' contains a non-string value", key);
            return 0;
        }
        size_t j = 0;
        while (j < allowed_count && strcmp(value, allowed[j]) != 0) j++;
        if (j == allowed_count) {
            snprintf(error, error_capacity, "Event array argument '%s' contains unsupported value '%s'", key, value);
            return 0;
        }
        *mask |= bits[j];
    }
    return 1;
}


static int compile_actor_get_frame(ScContext *ctx,
                                   const GbsScriptEvent *event) {
    int actor_index = 0;
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Actor frame destination variable is invalid");
        return 0;
    }
    return buffer_append(&ctx->body,
        "        VM_ACTOR_GET_ANIM_FRAME .LOCAL_TMP0_ACTOR\n"
        "        VM_RPN\n"
        "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 1)/\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n", variable);
}

static int compile_actor_set_bounds(ScContext *ctx,
                                    const GbsScriptEvent *event) {
    char x_pointer[GBS_SCRIPT_MAX_PATH], y_pointer[GBS_SCRIPT_MAX_PATH];
    char width_pointer[GBS_SCRIPT_MAX_PATH], height_pointer[GBS_SCRIPT_MAX_PATH];
    char actor_id[GBS_MODEL_TEXT_CAP] = "";
    int actor_index = 0;
    if (!read_argument_string(event, "actorId", actor_id, sizeof(actor_id)) ||
        !resolve_script_actor(ctx, event, actor_id, &actor_index) ||
        !args_pointer(x_pointer, sizeof(x_pointer), event, "x") ||
        !args_pointer(y_pointer, sizeof(y_pointer), event, "y") ||
        !args_pointer(width_pointer, sizeof(width_pointer), event, "width") ||
        !args_pointer(height_pointer, sizeof(height_pointer), event, "height")) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Actor collision-box parameters are malformed");
        return 0;
    }
    ctx->has_actor_bounds_local = 1;
    if (!buffer_append(&ctx->body,
        "        VM_SET_CONST .LOCAL_TMP0_ACTOR_BOUNDS, %d\n"
        "        VM_RPN\n", actor_index) ||
        !emit_script_value_rpn(ctx, event->document, x_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 5\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR_BOUNDS + 1)/\n") ||
        !emit_script_value_rpn(ctx, event->document, x_pointer, 0u) ||
        !emit_script_value_rpn(ctx, event->document, width_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 5\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_OPERATOR .ADD\n"
            "            .R_INT8 1\n"
            "            .R_OPERATOR .SUB\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR_BOUNDS + 2)/\n") ||
        !emit_script_value_rpn(ctx, event->document, y_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 5\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR_BOUNDS + 3)/\n") ||
        !emit_script_value_rpn(ctx, event->document, y_pointer, 0u) ||
        !emit_script_value_rpn(ctx, event->document, height_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 5\n"
            "            .R_OPERATOR .SHL\n"
            "            .R_OPERATOR .ADD\n"
            "            .R_INT8 1\n"
            "            .R_OPERATOR .SUB\n"
            "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR_BOUNDS + 4)/\n"
            "            .R_STOP\n"
            "        VM_ACTOR_SET_BOUNDS .LOCAL_TMP0_ACTOR_BOUNDS\n")) return 0;
    return 1;
}

static int compile_actor_emote(ScContext *ctx,
                               const GbsScriptEvent *event) {
    int actor_index = 0;
    char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_string(event, "emoteId", id, sizeof(id))) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor emote event is malformed");
        return 0;
    }
    const GbsResource *resource = NULL;
    for (size_t i = 0; i < ctx->project->resource_count; i++) {
        const GbsResource *candidate = &ctx->project->resources[i];
        if ((strcmp(candidate->type, "emote") == 0 ||
             strcmp(candidate->type, "emotes") == 0) &&
            strcmp(candidate->id, id) == 0) {
            resource = candidate;
            break;
        }
    }
    if (!resource) {
        snprintf(ctx->error, sizeof(ctx->error), "Emote %s does not exist in this project", id);
        return 0;
    }
    if (!gbs_json_read_string(resource->path, "symbol", symbol, sizeof(symbol)) ||
        !safe_symbol(symbol) || !add_asset_dependency(ctx, symbol)) {
        snprintf(ctx->error, sizeof(ctx->error), "Emote resource has an invalid GBVM symbol");
        return 0;
    }
    return buffer_append(&ctx->body,
        "        VM_ACTOR_EMOTE .LOCAL_TMP0_ACTOR, ___bank_%s, _%s\n",
        symbol, symbol);
}

static int compile_actor_get_position(ScContext *ctx,
                                      const GbsScriptEvent *event) {
    int actor_index = 0;
    char x_id[GBS_MODEL_TEXT_CAP] = "", y_id[GBS_MODEL_TEXT_CAP] = "";
    char x_var[SC_TEXT_CAP] = "", y_var[SC_TEXT_CAP] = "";
    char units[16] = "tiles";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_string(event, "vectorX", x_id, sizeof(x_id)) ||
        !read_argument_string(event, "vectorY", y_id, sizeof(y_id)) ||
        !resolve_variable(ctx, x_id, x_var, sizeof(x_var)) ||
        !resolve_variable(ctx, y_id, y_var, sizeof(y_var))) {
        if (!ctx->error[0]) snprintf(ctx->error, sizeof(ctx->error),
                                     "Actor position output variables are invalid");
        return 0;
    }
    (void)read_argument_string(event, "units", units, sizeof(units));
    int shift = strcmp(units, "pixels") == 0 ? 5 : 8;
    if (strcmp(units, "pixels") != 0 && strcmp(units, "tiles") != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor position output units must be tiles or pixels");
        return 0;
    }
    return buffer_append(&ctx->body,
        "        VM_ACTOR_GET_POS .LOCAL_TMP0_ACTOR\n"
        "        VM_RPN\n"
        "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 1)/\n"
        "            .R_INT8 %d\n"
        "            .R_OPERATOR .SHR\n"
        "            .R_REF_SET %s\n"
        "            .R_REF ^/(.LOCAL_TMP0_ACTOR + 2)/\n"
        "            .R_INT8 %d\n"
        "            .R_OPERATOR .SHR\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n",
        shift, x_var, shift, y_var);
}

static int compile_actor_get_direction(ScContext *ctx,
                                       const GbsScriptEvent *event) {
    int actor_index = 0;
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_string(event, "direction", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable))) {
        if (!ctx->error[0]) snprintf(ctx->error, sizeof(ctx->error),
                                     "Actor direction output variable is invalid");
        return 0;
    }
    return buffer_append(&ctx->body,
                         "        VM_ACTOR_GET_DIR .LOCAL_TMP0_ACTOR, %s\n",
                         variable);
}

static int compile_actor_move_cancel(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    int actor_index = 0;
    if (!prepare_actor_reference(ctx, event, &actor_index)) return 0;
    return buffer_append(&ctx->body, "        VM_ACTOR_MOVE_CANCEL .LOCAL_TMP0_ACTOR\n");
}

static int compile_actor_set_speed(ScContext *ctx,
                                   const GbsScriptEvent *event, int animation) {
    int actor_index = 0;
    double speed = animation ? 15.0 : 1.0;
    char pointer[GBS_SCRIPT_MAX_PATH];
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !args_pointer(pointer, sizeof(pointer), event, "speed") ||
        !read_script_number(event->document, pointer, speed, &speed) ||
        !isfinite(speed) || floor(speed) != speed ||
        speed < 0 || speed > (animation ? 255 : 255)) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor speed must be an integer from 0 to 255");
        return 0;
    }
    if (animation)
        return buffer_append(&ctx->body,
            "        VM_ACTOR_SET_ANIM_TICK .LOCAL_TMP0_ACTOR, %.0f\n", speed);
    return buffer_append(&ctx->body,
        "        VM_ACTOR_SET_MOVE_SPEED .LOCAL_TMP0_ACTOR, %.0f\n", speed * 32.0);
}

static int compile_actor_collision_switch(ScContext *ctx,
                                          const GbsScriptEvent *event,
                                          int enabled) {
    int actor_index = 0;
    if (!prepare_actor_reference(ctx, event, &actor_index)) return 0;
    return buffer_append(&ctx->body,
                         "        VM_ACTOR_SET_COLL_ENABLED .LOCAL_TMP0_ACTOR, %d\n",
                         enabled ? 1 : 0);
}

static int compile_actor_set_state(ScContext *ctx,
                                   const GbsScriptEvent *event) {
    int actor_index = 0, loop = 1;
    char state[GBS_MODEL_TEXT_CAP] = "";
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_string(event, "spriteStateId", state, sizeof(state)) ||
        !read_argument_boolean_default(event, "loopAnim", 1, &loop)) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor animation state arguments are malformed");
        return 0;
    }
    const char *state_symbol = NULL;
    for (size_t i = 0; i < ctx->state_count; i++) {
        if (strcmp(ctx->states[i].id, state) == 0) {
            state_symbol = ctx->states[i].symbol;
            break;
        }
    }
    if (!state_symbol) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Animation state '%s' does not exist in any project sprite", state);
        return 0;
    }
    if (!buffer_append(&ctx->body,
        "        VM_ACTOR_SET_ANIM_SET .LOCAL_TMP0_ACTOR, %s\n"
        "        VM_ACTOR_SET_FLAGS .LOCAL_TMP0_ACTOR, %s, .ACTOR_FLAG_ANIM_NOLOOP\n",
        state_symbol, loop ? "0" : ".ACTOR_FLAG_ANIM_NOLOOP")) return 0;
    return 1;
}

static int compile_actor_move(ScContext *ctx, const GbsScriptEvent *event,
                              int relative) {
    int actor_index = 0;
    char px[GBS_SCRIPT_MAX_PATH], py[GBS_SCRIPT_MAX_PATH];
    char units[16] = "tiles", move_type[24] = "horizontal";
    static const char *const collision_names[] = {"walls", "actors"};
    static const unsigned collision_values[] = {1u, 2u};
    static const char *const lock_names[] = {"x", "y"};
    static const unsigned lock_values[] = {1u, 2u};
    unsigned collision_mask = 0, unused_bits = 0, lock_mask = 0;
    char attr[128] = "";
    int shift = 8;
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !args_pointer(px, sizeof(px), event, "x") ||
        !args_pointer(py, sizeof(py), event, "y")) return 0;
    (void)read_argument_string(event, "units", units, sizeof(units));
    (void)read_argument_string(event, "moveType", move_type, sizeof(move_type));
    shift = strcmp(units, "pixels") == 0 ? 5 : 8;
    if (strcmp(units, "pixels") != 0 && strcmp(units, "tiles") != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor movement units must be tiles or pixels");
        return 0;
    }
    if (strcmp(move_type, "horizontal") != 0 &&
        strcmp(move_type, "vertical") != 0 &&
        strcmp(move_type, "diagonal") != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor movement type is invalid");
        return 0;
    }
    char collision_pointer[GBS_SCRIPT_MAX_PATH];
    GbsJsonValueType collision_type = args_pointer(collision_pointer, sizeof(collision_pointer), event, "collideWith")
        ? gbs_json_document_value_type(event->document, collision_pointer) : GBS_JSON_INVALID;
    if (collision_type == GBS_JSON_INVALID || collision_type == GBS_JSON_NULL) {
        collision_mask = 1u; /* GB Studio default: collide with walls. */
    } else if (collision_type == GBS_JSON_ARRAY) {
        if (!read_argument_string_array(event, "collideWith",
                                        collision_names, 2,
                                        &collision_mask, collision_values,
                                        ctx->error, sizeof(ctx->error))) return 0;
    } else {
        int old_collision = 0;
        if (!gbs_json_document_read_boolean(event->document, collision_pointer, &old_collision)) {
            snprintf(ctx->error, sizeof(ctx->error), "Actor collision setting is malformed");
            return 0;
        }
        collision_mask = old_collision ? 4u : 0u;
    }
    char lock_pointer[GBS_SCRIPT_MAX_PATH];
    GbsJsonValueType lock_type = args_pointer(lock_pointer, sizeof(lock_pointer), event, "lockDirection")
        ? gbs_json_document_value_type(event->document, lock_pointer) : GBS_JSON_INVALID;
    if (lock_type == GBS_JSON_INVALID || lock_type == GBS_JSON_NULL) {
        lock_mask = 0;
    } else if (lock_type == GBS_JSON_ARRAY) {
        if (!read_argument_string_array(event, "lockDirection",
                                        lock_names, 2,
                                        &lock_mask, lock_values,
                                        ctx->error, sizeof(ctx->error))) return 0;
    } else {
        snprintf(ctx->error, sizeof(ctx->error), "Actor lockDirection must be an array");
        return 0;
    }
    if (collision_mask & 1u)
        strncat(attr, ".ACTOR_ATTR_CHECK_COLL_WALLS", sizeof(attr) - strlen(attr) - 1u);
    if (collision_mask & 2u) {
        if (attr[0]) strncat(attr, " | ", sizeof(attr) - strlen(attr) - 1u);
        strncat(attr, ".ACTOR_ATTR_CHECK_COLL_ACTORS", sizeof(attr) - strlen(attr) - 1u);
    }
    if (collision_mask & 4u)
        strncat(attr, ".ACTOR_ATTR_CHECK_COLL", sizeof(attr) - strlen(attr) - 1u);
    if (strcmp(move_type, "horizontal") == 0) {
        if (attr[0]) strncat(attr, " | ", sizeof(attr) - strlen(attr) - 1u);
        strncat(attr, ".ACTOR_ATTR_H_FIRST", sizeof(attr) - strlen(attr) - 1u);
    } else if (strcmp(move_type, "diagonal") == 0) {
        if (attr[0]) strncat(attr, " | ", sizeof(attr) - strlen(attr) - 1u);
        strncat(attr, ".ACTOR_ATTR_DIAGONAL", sizeof(attr) - strlen(attr) - 1u);
    }
    if (relative) {
        if (attr[0]) strncat(attr, " | ", sizeof(attr) - strlen(attr) - 1u);
        strncat(attr, strcmp(units, "pixels") == 0
            ? ".ACTOR_ATTR_RELATIVE_SNAP_PX"
            : ".ACTOR_ATTR_RELATIVE_SNAP_TILE",
            sizeof(attr) - strlen(attr) - 1u);
    }
    if (!attr[0]) snprintf(attr, sizeof(attr), "0");

    if (!buffer_append(&ctx->body, "        VM_RPN\n")) return 0;
    if (!emit_script_value_rpn(ctx, event->document, px, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 %d\n"
            "            .R_OPERATOR .SHL\n", shift)) return 0;
    if (relative && !buffer_append(&ctx->body, "            .R_OPERATOR .ADD\n")) return 0;
    if (!buffer_append(&ctx->body, "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 1)/\n"))
        return 0;

    if (!emit_script_value_rpn(ctx, event->document, py, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_INT8 %d\n"
            "            .R_OPERATOR .SHL\n", shift)) return 0;
    if (relative && !buffer_append(&ctx->body, "            .R_OPERATOR .ADD\n")) return 0;
    if (!buffer_append(&ctx->body,
        "            .R_REF_SET ^/(.LOCAL_TMP0_ACTOR + 2)/\n"
        "            .R_STOP\n"
        "        VM_ACTOR_MOVE_TO_INIT .LOCAL_TMP0_ACTOR, %s\n", attr)) return 0;

    int lock_x = (lock_mask & 1u) != 0;
    int lock_y = (lock_mask & 2u) != 0;
    if (strcmp(move_type, "diagonal") == 0) {
        if (!lock_y) {
            if (!buffer_append(&ctx->body,
                "        VM_ACTOR_MOVE_TO_SET_DIR_Y .LOCAL_TMP0_ACTOR\n")) return 0;
        } else if (!lock_x) {
            if (!buffer_append(&ctx->body,
                "        VM_ACTOR_MOVE_TO_SET_DIR_X .LOCAL_TMP0_ACTOR\n")) return 0;
        } else if (!buffer_append(&ctx->body,
            "        VM_ACTOR_SET_ANIM_MOVING .LOCAL_TMP0_ACTOR\n")) return 0;
        return buffer_append(&ctx->body,
            "        VM_ACTOR_MOVE_TO_XY .LOCAL_TMP0_ACTOR, %s\n", attr);
    }

    int x_first = strcmp(move_type, "horizontal") == 0;
    for (int step = 0; step < 2; step++) {
        int axis_x = x_first ? (step == 0) : (step == 1);
        int locked = axis_x ? lock_x : lock_y;
        if (locked) {
            if (!buffer_append(&ctx->body,
                "        VM_ACTOR_SET_ANIM_MOVING .LOCAL_TMP0_ACTOR\n")) return 0;
        } else if (!buffer_append(&ctx->body,
            axis_x
                ? "        VM_ACTOR_MOVE_TO_SET_DIR_X .LOCAL_TMP0_ACTOR\n"
                : "        VM_ACTOR_MOVE_TO_SET_DIR_Y .LOCAL_TMP0_ACTOR\n")) return 0;
        if (!buffer_append(&ctx->body,
            axis_x
                ? "        VM_ACTOR_MOVE_TO_X .LOCAL_TMP0_ACTOR, %s\n"
                : "        VM_ACTOR_MOVE_TO_Y .LOCAL_TMP0_ACTOR, %s\n", attr)) return 0;
    }
    (void)actor_index;
    (void)unused_bits;
    return 1;
}

static int compile_actor_visibility(ScContext *ctx,
                                    const GbsScriptEvent *event, int hidden) {
    int actor_index = 0;
    if (!prepare_actor_reference(ctx, event, &actor_index)) return 0;
    return buffer_append(&ctx->body, "        VM_ACTOR_SET_HIDDEN .LOCAL_TMP0_ACTOR, %d\n",
                         hidden ? 1 : 0);
}

static int compile_actor_update_state(ScContext *ctx,
                                      const GbsScriptEvent *event, int start) {
    int actor_index = 0;
    if (!prepare_actor_reference(ctx, event, &actor_index)) return 0;
    return buffer_append(&ctx->body, "        %s .LOCAL_TMP0_ACTOR\n",
                         start ? "VM_ACTOR_BEGIN_UPDATE" : "VM_ACTOR_TERMINATE_UPDATE");
}

static int compile_actor_anim_tick(ScContext *ctx,
                                   const GbsScriptEvent *event) {
    int actor_index = 0, tick = 0;
    if (!prepare_actor_reference(ctx, event, &actor_index) ||
        !read_argument_integer_default(event, "tick", 0, &tick) ||
        tick < 0 || tick > 255) {
        snprintf(ctx->error, sizeof(ctx->error), "Actor animation tick is invalid");
        return 0;
    }
    return buffer_append(&ctx->body,
                         "        VM_ACTOR_SET_ANIM_TICK .LOCAL_TMP0_ACTOR, %d\n",
                         tick);
}

static int compile_internal_if_param(ScContext *ctx,
                                      const GbsScriptEvent *event) {
    int parameter = 0, value = 0;
    if (!read_argument_integer_default(event, "parameter", 0, &parameter) ||
        !read_argument_integer_default(event, "value", 0, &value) ||
        parameter < 0 || parameter > 255 || value < 0 || value > 65535) {
        snprintf(ctx->error, sizeof(ctx->error), "Internal parameter branch has invalid parameter or value");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Parameter branch nesting exceeds GB Studio's script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_param = 1;
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "PARAM_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "PARAM_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Parameter branch label is too long");
        return 0;
    }
    ctx->has_param_local = 1;
    return buffer_append(&ctx->body,
        "        VM_GET_TLOCAL .LOCAL_TMP0_PARAM, %d\n"
        "        VM_IF_CONST .EQ, .LOCAL_TMP0_PARAM, %d, %s$, 0\n",
        parameter, value, frame->true_label);
}

static int compile_event(ScContext *ctx, const GbsScriptEvent *event) {
    if (event->commented || strcmp(event->command, "EVENT_END") == 0 ||
        strcmp(event->command, "EVENT_COMMENT") == 0) return 1;

    if (strcmp(event->command, "INTERNAL_IF_PARAM") == 0)
        return compile_internal_if_param(ctx, event);
    if (strcmp(event->command, "EVENT_LOOP") == 0)
        return compile_event_loop(ctx, event);
    if (strcmp(event->command, "EVENT_LOOP_WHILE") == 0)
        return compile_event_loop_while(ctx, event);
    if (strcmp(event->command, "EVENT_IF_TRUE") == 0)
        return compile_if_variable(ctx, event, 0);
    if (strcmp(event->command, "EVENT_IF_FALSE") == 0)
        return compile_if_variable(ctx, event, 1);
    if (strcmp(event->command, "EVENT_IF_VALUE") == 0)
        return compile_if_value(ctx, event);
    if (strcmp(event->command, "EVENT_IF_VALUE_COMPARE") == 0)
        return compile_if_variable_compare(ctx, event);
    if (strcmp(event->command, "EVENT_IF_INPUT") == 0)
        return compile_if_input(ctx, event);
    if (strcmp(event->command, "EVENT_IF_EXPRESSION") == 0)
        return compile_if_expression(ctx, event);
    if (strcmp(event->command, "EVENT_TEXT") == 0)
        return compile_text_dialogue(ctx, event);
    if (strcmp(event->command, "EVENT_TEXT_DRAW") == 0)
        return compile_text_draw(ctx, event);
    if (strcmp(event->command, "EVENT_OVERLAY_SHOW") == 0 ||
        strcmp(event->command, "EVENT_OVERLAY_HIDE") == 0 ||
        strcmp(event->command, "EVENT_OVERLAY_MOVE_TO") == 0)
        return compile_overlay_event(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_SET_POSITION") == 0)
        return compile_actor_set_position(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_SET_POSITION_RELATIVE") == 0)
        return compile_actor_set_position(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_SET_DIRECTION") == 0)
        return compile_actor_set_direction(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_SET_FRAME") == 0)
        return compile_actor_set_frame(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_ACTIVATE") == 0)
        return compile_actor_activate(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_DEACTIVATE") == 0)
        return compile_actor_activate(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_SET_SPRITE") == 0)
        return compile_actor_set_sprite(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_GET_POSITION") == 0)
        return compile_actor_get_position(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_GET_FRAME") == 0 ||
        strcmp(event->command, "EVENT_ACTOR_SET_FRAME_TO_VALUE") == 0)
        return compile_actor_get_frame(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_SET_COLLISION_BOX") == 0)
        return compile_actor_set_bounds(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_EMOTE") == 0)
        return compile_actor_emote(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_GET_DIRECTION") == 0)
        return compile_actor_get_direction(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_MOVE_CANCEL") == 0)
        return compile_actor_move_cancel(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_SET_MOVEMENT_SPEED") == 0)
        return compile_actor_set_speed(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_SET_ANIMATION_SPEED") == 0)
        return compile_actor_set_speed(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_COLLISIONS_ENABLE") == 0)
        return compile_actor_collision_switch(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_COLLISIONS_DISABLE") == 0)
        return compile_actor_collision_switch(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_SET_STATE") == 0)
        return compile_actor_set_state(ctx, event);
    if (strcmp(event->command, "EVENT_ACTOR_MOVE_TO") == 0)
        return compile_actor_move(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_MOVE_RELATIVE") == 0)
        return compile_actor_move(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_HIDE") == 0)
        return compile_actor_visibility(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_SHOW") == 0)
        return compile_actor_visibility(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_START_UPDATE") == 0)
        return compile_actor_update_state(ctx, event, 1);
    if (strcmp(event->command, "EVENT_ACTOR_STOP_UPDATE") == 0)
        return compile_actor_update_state(ctx, event, 0);
    if (strcmp(event->command, "EVENT_ACTOR_SET_ANIM_TICK") == 0)
        return compile_actor_anim_tick(ctx, event);
    if (strcmp(event->command, "EVENT_TEXT_SET_ANIMATION_SPEED") == 0)
        return compile_text_animation_speed(ctx, event);
    if (strcmp(event->command, "EVENT_AWAIT_INPUT") == 0)
        return compile_input_await(ctx, event);
    if (strcmp(event->command, "EVENT_CAMERA_SHAKE") == 0)
        return compile_camera_shake(ctx, event);
    if (strcmp(event->command, "EVENT_CAMERA_MOVE_TO") == 0 ||
        strcmp(event->command, "EVENT_CAMERA_SET_POSITION") == 0)
        return compile_camera_move(ctx, event);
    if (strcmp(event->command, "EVENT_CAMERA_SET_LOCK") == 0)
        return compile_camera_set_lock(ctx, event);
    if (strcmp(event->command, "EVENT_CAMERA_PROPERTY_SET") == 0)
        return compile_camera_property(ctx, event);
    if (strcmp(event->command, "EVENT_SWITCH_SCENE") == 0)
        return compile_scene_switch(ctx, event);
    if (strcmp(event->command, "EVENT_SCENE_PUSH_STATE") == 0 ||
        strcmp(event->command, "EVENT_SCENE_POP_STATE") == 0 ||
        strcmp(event->command, "EVENT_SCENE_POP_ALL_STATE") == 0 ||
        strcmp(event->command, "EVENT_SCENE_RESET_STATE") == 0 ||
        strcmp(event->command, "EVENT_SCENE_UPDATE_PAUSE") == 0 ||
        strcmp(event->command, "EVENT_SCENE_UPDATE_RESUME") == 0)
        return compile_scene_state_event(ctx, event);
    if (strcmp(event->command, "EVENT_MUSIC_PLAY") == 0)
        return compile_music_play(ctx, event);
    if (strcmp(event->command, "EVENT_CALL_CUSTOM_EVENT") == 0)
        return compile_call_custom_event(ctx, event);

    if (strcmp(event->command, "INTERNAL_SET_SPRITE_MODE") == 0) {
        char pointer[GBS_SCRIPT_MAX_PATH], mode[16] = "";
        if (!args_pointer(pointer, sizeof(pointer), event, "mode") ||
            !gbs_json_document_read_string(event->document, pointer, mode, sizeof(mode))) {
            snprintf(ctx->error, sizeof(ctx->error), "Internal sprite mode event is malformed");
            return 0;
        }
        if (strcmp(mode, "8x8") == 0) {
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_8X8\n")) return 0;
        } else if (strcmp(mode, "8x16") == 0) {
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_8X16\n")) return 0;
        } else {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported sprite mode in scene init");
            return 0;
        }
        return 1;
    }

    if (strcmp(event->command, "EVENT_WAIT") == 0) {
        char units_pointer[GBS_SCRIPT_MAX_PATH], value_pointer[GBS_SCRIPT_MAX_PATH];
        char units[16] = "time";
        double value = 0.5;
        if (!args_pointer(units_pointer, sizeof(units_pointer), event, "units")) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_WAIT units path is too long");
            return 0;
        }
        (void)gbs_json_document_read_string(event->document, units_pointer, units, sizeof(units));
        const char *key = strcmp(units, "frames") == 0 ? "frames" : "time";
        if (strcmp(units, "frames") != 0 && strcmp(units, "time") != 0) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_WAIT has an unknown time unit");
            return 0;
        }
        if (!args_pointer(value_pointer, sizeof(value_pointer), event, key) ||
            !read_script_number(event->document, value_pointer,
                                strcmp(units, "frames") == 0 ? 1.0 : 0.5, &value) ||
            value < 0.0 || value > (strcmp(units, "frames") == 0 ? 3600.0 : 60.0)) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "EVENT_WAIT currently supports literal numeric durations only");
            return 0;
        }
        long frames = strcmp(units, "time") == 0
            ? (long)ceil(value * 60.0) : (long)floor(value + 0.5);
        if (frames < 5) {
            for (long i = 0; i < frames; i++) {
                if (!buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
            }
        } else {
            ctx->has_wait_local = 1;
            ctx->has_wait_call = 1;
            if (!buffer_append(&ctx->body,
                "        VM_SET_CONST .LOCAL_TMP0_WAIT_ARGS, %ld\n"
                "        VM_INVOKE b_wait_frames, _wait_frames, 0, .LOCAL_TMP0_WAIT_ARGS\n",
                frames)) return 0;
        }
        return 1;
    }

    if (strcmp(event->command, "EVENT_FADE_IN") == 0 ||
        strcmp(event->command, "EVENT_FADE_OUT") == 0) {
        static const unsigned fade_speeds[] = {0x00, 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F};
        int speed = 2;
        if (!read_fade_speed(event, &speed)) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not read fade speed");
            return 0;
        }
        if (speed < 0 || speed > 6) speed = 2;
        ctx->has_fade_dependency = 1;
        if (strcmp(event->command, "EVENT_FADE_IN") == 0 &&
            !buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
        if (!buffer_append(&ctx->body,
            "        VM_SET_CONST_INT8 _fade_frames_per_step, 0x%02X\n"
            "        %s 1\n",
            fade_speeds[speed],
            strcmp(event->command, "EVENT_FADE_IN") == 0 ? "VM_FADE_IN" : "VM_FADE_OUT"))
            return 0;
        return 1;
    }

    if (strcmp(event->command, "EVENT_MUSIC_STOP") == 0) {
        return buffer_append(&ctx->body, "        VM_MUSIC_STOP\n");
    }

    /* These control-flow commands do not require event arguments or scene
       metadata, so they can be emitted directly and exactly as GB Studio does. */
    if (strcmp(event->command, "EVENT_IDLE") == 0)
        return buffer_append(&ctx->body, "        VM_IDLE\n");

    if (strcmp(event->command, "EVENT_SCRIPT_LOCK") == 0)
        return buffer_append(&ctx->body, "        VM_LOCK\n");

    if (strcmp(event->command, "EVENT_SCRIPT_UNLOCK") == 0)
        return buffer_append(&ctx->body, "        VM_UNLOCK\n");

    if (strcmp(event->command, "EVENT_STOP") == 0)
        return buffer_append(&ctx->body, "        VM_STOP\n");

    if (strcmp(event->command, "EVENT_RNG_SEED") == 0)
        return buffer_append(&ctx->body, "        VM_RANDOMIZE\n");

    if (strcmp(event->command, "EVENT_SOUND_PLAY_EFFECT") == 0)
        return compile_sound_play_effect(ctx, event);

    if (strcmp(event->command, "EVENT_INC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_DEC_VALUE") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char symbol[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "variable", id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Variable increment/decrement has an invalid variable id");
            return 0;
        }
        return emit_variable_increment(ctx, symbol,
               strcmp(event->command, "EVENT_DEC_VALUE") == 0);
    }

    if (strcmp(event->command, "EVENT_RESET_VARIABLES") == 0)
        return compile_variables_reset(ctx);

    if (strcmp(event->command, "EVENT_VARIABLE_MATH") == 0)
        return compile_variable_math(ctx, event);
    if (strcmp(event->command, "EVENT_ADD_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 0);
    if (strcmp(event->command, "EVENT_CLEAR_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 1);
    if (strcmp(event->command, "EVENT_SET_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 2);

    if (strcmp(event->command, "EVENT_SET_VALUE") == 0)
        return compile_variable_set(ctx, event);

    if (strcmp(event->command, "EVENT_SET_TRUE") == 0 ||
        strcmp(event->command, "EVENT_SET_FALSE") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char symbol[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "variable", id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Boolean variable event has an invalid variable id");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %d\n",
                             symbol, strcmp(event->command, "EVENT_SET_TRUE") == 0 ? 1 : 0);
    }

    snprintf(ctx->error, sizeof(ctx->error),
             "Unsupported event %s: its GB Studio event handler has not been ported",
             event->command);
    return 0;
}


static int compile_empty_scene_initializers(const GbsProject *project,
                                            ScContext *ctx) {
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not read scene resource for empty initialization script");
            return 0;
        }
        char symbol[SC_TEXT_CAP] = "";
        if (!gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) ||
            !safe_symbol(symbol)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Scene has a missing or invalid GBVM symbol");
            return 0;
        }
        char filename[SC_TEXT_CAP + 8], path[SC_PATH_CAP];
        snprintf(filename, sizeof(filename), "%s_init.s", symbol);
        char source_dir[SC_PATH_CAP];
        if (!path_join(source_dir, sizeof(source_dir), ctx->build_root, "src/data") ||
            !path_join(path, sizeof(path), source_dir, filename)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Empty scene initializer output path is too long");
            return 0;
        }
        FILE *existing = fopen(path, "rb");
        if (existing) {
            fclose(existing);
            gbs_json_document_close(&document);
            continue;
        }

        char mode[16] = "";
        if (!gbs_json_document_read_string(&document, "/spriteMode", mode, sizeof(mode)))
            snprintf(mode, sizeof(mode), "%s", ctx->default_sprite_mode[0]
                     ? ctx->default_sprite_mode : "8x16");
        if (strcmp(mode, "8x8") != 0 && strcmp(mode, "8x16") != 0) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Scene has an unsupported sprite mode");
            return 0;
        }

        ctx->current_open = 1;
        ctx->current_lock = 1;
        ctx->has_wait_local = 0;
        ctx->has_random_local = 0;
        ctx->has_camera_local = 0;
        ctx->has_camera_move_local = 0;
        ctx->has_camera_dependency = 0;
        ctx->has_wait_call = 0;
        ctx->has_fade_dependency = 0;
        ctx->current_scene_manual_fade = 0;
        ctx->current_scene_auto_fade = 1;
        ctx->current_scene_auto_fade_speed = 1;
        snprintf(ctx->current_symbol, sizeof(ctx->current_symbol), "%s_init", symbol);
        snprintf(ctx->current_key, sizeof(ctx->current_key), "%s|scene_init", resource->path);
        if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_%s\n", mode)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Could not write empty scene sprite-mode instruction");
            return 0;
        }

        GbsJsonValueType fade_type =
            gbs_json_document_value_type(&document, "/autoFadeSpeed");
        if (fade_type == GBS_JSON_NULL) {
            ctx->current_scene_auto_fade = 0;
        } else if (fade_type == GBS_JSON_NUMBER) {
            double speed = 1.0;
            if (!gbs_json_document_read_number(&document, "/autoFadeSpeed", &speed) ||
                floor(speed) != speed || speed < 0 || speed > 6) {
                gbs_json_document_close(&document);
                snprintf(ctx->error, sizeof(ctx->error), "Scene automatic fade speed is invalid");
                return 0;
            }
            ctx->current_scene_auto_fade_speed = (int)speed;
        }
        gbs_json_document_close(&document);
        if (!output_script(ctx)) return 0;
    }
    return 1;
}



static int discover_script_value_variables(ScContext *ctx,
                                           const GbsJsonDocument *document,
                                           const char *pointer,
                                           unsigned depth) {
    if (depth > 24u) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "ScriptValue reference scan exceeds the native nesting limit");
        return 0;
    }
    if (gbs_json_document_value_type(document, pointer) != GBS_JSON_OBJECT)
        return 1;

    char type_path[GBS_SCRIPT_MAX_PATH], value_path[GBS_SCRIPT_MAX_PATH];
    char type[32] = "";
    if (!append_pointer(type_path, sizeof(type_path), pointer, "type") ||
        !gbs_json_document_read_string(document, type_path, type, sizeof(type)))
        return 1;

    if (strcmp(type, "variable") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
        char index_path[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)) ||
            !append_pointer(index_path, sizeof(index_path), pointer, "index"))
            return 1;
        GbsJsonValueType index_type =
            gbs_json_document_value_type(document, index_path);
        ScVariable *array_variable = NULL;
        for (size_t i = 0; i < ctx->variable_count; i++) {
            if (strcmp(ctx->variables[i].id, id) == 0) {
                array_variable = &ctx->variables[i];
                break;
            }
        }
        if (array_variable && array_variable->is_array) {
            if (index_type == GBS_JSON_INVALID) {
                snprintf(ctx->error, sizeof(ctx->error),
                         "Array ScriptValue reference is missing its index");
                return 0;
            }
            return reserve_array_variable(ctx, id, &array_variable) &&
                   discover_script_value_variables(ctx, document,
                                                   index_path, depth + 1u);
        }
        if (index_type != GBS_JSON_INVALID) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Scalar ScriptValue reference cannot have an array index");
            return 0;
        }
        return resolve_variable(ctx, id, symbol, sizeof(symbol));
    }
    if (strcmp(type, "indirect") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)))
            return 1;
        return resolve_variable(ctx, id, symbol, sizeof(symbol));
    }

    if (strcmp(type, "expression") == 0) {
        char expression[GBS_SCRIPT_MAX_PATH] = "";
        char expression_path[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(expression_path, sizeof(expression_path), pointer, "value") ||
            !gbs_json_document_read_string(document, expression_path, expression, sizeof(expression)))
            return 1;
        return compile_expression_rpn(ctx, expression, 0);
    }
    if (strcmp(type, "not") == 0 || strcmp(type, "rnd") == 0 ||
        strcmp(type, "isqrt") == 0 || strcmp(type, "abs") == 0 ||
        strcmp(type, "neg") == 0 || strcmp(type, "bNOT") == 0) {
        char value[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value, sizeof(value), pointer, "value")) return 1;
        return discover_script_value_variables(ctx, document, value, depth + 1u);
    }
    if (strcmp(type, "add") == 0 || strcmp(type, "sub") == 0 ||
        strcmp(type, "mul") == 0 || strcmp(type, "div") == 0 ||
        strcmp(type, "mod") == 0 || strcmp(type, "eq") == 0 ||
        strcmp(type, "ne") == 0 || strcmp(type, "lt") == 0 ||
        strcmp(type, "gt") == 0 || strcmp(type, "lte") == 0 ||
        strcmp(type, "gte") == 0 || strcmp(type, "min") == 0 ||
        strcmp(type, "max") == 0 || strcmp(type, "and") == 0 ||
        strcmp(type, "or") == 0 || strcmp(type, "atan2") == 0 ||
        strcmp(type, "shl") == 0 || strcmp(type, "shr") == 0 ||
        strcmp(type, "bAND") == 0 || strcmp(type, "bOR") == 0 ||
        strcmp(type, "bXOR") == 0) {
        char left[GBS_SCRIPT_MAX_PATH], right[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(left, sizeof(left), pointer, "valueA") ||
            !append_pointer(right, sizeof(right), pointer, "valueB")) return 1;
        if (!discover_script_value_variables(ctx, document, left, depth + 1u) ||
            !discover_script_value_variables(ctx, document, right, depth + 1u)) return 0;
    }
    return 1;
}

static int variable_discovery_bridge(const GbsScriptSource *source,
                                     const GbsScriptEvent *event,
                                     void *context) {
    ScContext *ctx = (ScContext *)context;
    if (event->commented)
        return 1;

    char id[GBS_MODEL_TEXT_CAP] = "";
    char symbol[SC_TEXT_CAP] = "";
    if (strcmp(event->command, "EVENT_RESET_VARIABLES") == 0)
        return reserve_all_global_variables(ctx);

    if (strcmp(event->command, "EVENT_IF_EXPRESSION") == 0) {
        char expression[GBS_SCRIPT_MAX_PATH] = "";
        if (!read_argument_string(event, "expression", expression, sizeof(expression)))
            return 1;
        return compile_expression_rpn(ctx, expression, 0);
    }

    if (strcmp(event->command, "EVENT_CAMERA_SHAKE") == 0) {
        char magnitude_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(magnitude_pointer, sizeof(magnitude_pointer), event, "magnitude"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                magnitude_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_LOOP_WHILE") == 0) {
        char condition_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(condition_pointer, sizeof(condition_pointer), event, "condition"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                condition_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_SET_VALUE") == 0) {
        if (!read_argument_string(event, "variable", id, sizeof(id)))
            return 1;
        if (!resolve_variable(ctx, id, symbol, sizeof(symbol))) return 0;

        char value_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(value_pointer, sizeof(value_pointer), event, "value"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                value_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_IF_VALUE_COMPARE") == 0) {
        char left_id[GBS_MODEL_TEXT_CAP] = "", right_id[GBS_MODEL_TEXT_CAP] = "";
        char left[SC_TEXT_CAP] = "", right[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "vectorX", left_id, sizeof(left_id)) ||
            !read_argument_string(event, "vectorY", right_id, sizeof(right_id))) return 1;
        return resolve_variable(ctx, left_id, left, sizeof(left)) &&
               resolve_variable(ctx, right_id, right, sizeof(right));
    }

    if (strcmp(event->command, "EVENT_INC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_DEC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_SET_TRUE") == 0 ||
        strcmp(event->command, "EVENT_SET_FALSE") == 0 ||
        strcmp(event->command, "EVENT_IF_TRUE") == 0 ||
        strcmp(event->command, "EVENT_IF_FALSE") == 0 ||
        strcmp(event->command, "EVENT_IF_VALUE") == 0 ||
        strcmp(event->command, "EVENT_ADD_FLAGS") == 0 ||
        strcmp(event->command, "EVENT_CLEAR_FLAGS") == 0 ||
        strcmp(event->command, "EVENT_SET_FLAGS") == 0) {
        if (read_argument_string(event, "variable", id, sizeof(id)))
            return resolve_variable(ctx, id, symbol, sizeof(symbol));
        return 1;
    }

    (void)source;
    return 1;
}

static int script_event_bridge(const GbsScriptSource *source,
                               const GbsScriptEvent *event,
                               void *context) {
    ScContext *ctx = (ScContext *)context;
    char source_key[SC_PATH_CAP], segment_key[SC_PATH_CAP];
    ScGroupedScript group;
    if (!classify_grouped_script(source, event, &group)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not classify grouped GB Studio script source");
        return 0;
    }
    int is_scene_init = strcmp(source->owner_type, "scene") == 0 &&
                        strcmp(source->script_key, "script") == 0;
    int is_actor_start = strcmp(source->owner_type, "actor") == 0 &&
                         strcmp(source->script_key, "startScript") == 0;
    int key_length;
    if (group.enabled) {
        key_length = snprintf(source_key, sizeof(source_key), "%s", group.output_key);
    } else if (is_scene_init || is_actor_start) {
        key_length = snprintf(source_key, sizeof(source_key), "%s|scene_init", source->resource_path);
    } else {
        key_length = snprintf(source_key, sizeof(source_key), "%s|%s|%s|%s",
                              source->resource_path, source->pointer,
                              source->owner_type, source->script_key);
    }
    int segment_length = snprintf(segment_key, sizeof(segment_key), "%s|%s|%s|%s",
                                  source->resource_path, source->pointer,
                                  source->owner_type, source->script_key);
    if (key_length < 0 || (size_t)key_length >= sizeof(source_key) ||
        segment_length < 0 || (size_t)segment_length >= sizeof(segment_key)) {
        snprintf(ctx->error, sizeof(ctx->error), "Script source key is too long");
        return 0;
    }

    int new_script = !ctx->current_open ||
                     strcmp(ctx->current_key, source_key) != 0;
    int new_segment = !new_script &&
                      strcmp(ctx->current_segment_key, segment_key) != 0;
    if (new_script) {
        if (!finish_conditionals(ctx) || !finish_source_parameter(ctx)) return 0;
        if (!output_script(ctx)) return 0;
        char symbol[SC_TEXT_CAP] = "";
        int lock_script = 0, skip_script = 0;
        if (!make_script_symbol(source, event, symbol, sizeof(symbol),
                                &lock_script, &skip_script,
                                ctx->error, sizeof(ctx->error))) return 0;
        if (skip_script) return 1;
        snprintf(ctx->current_key, sizeof(ctx->current_key), "%s", source_key);
        snprintf(ctx->current_segment_key, sizeof(ctx->current_segment_key), "%s", segment_key);
        snprintf(ctx->current_symbol, sizeof(ctx->current_symbol), "%s", symbol);
        ctx->current_open = 1;
        ctx->current_lock = lock_script;
        ctx->current_return_far = strcmp(source->owner_type, "customEvent") == 0;
        ctx->current_loop = strcmp(source->owner_type, "actor") == 0 &&
                            strcmp(source->script_key, "updateScript") == 0;
        ctx->current_source = *source;
        ctx->script_dependency_count = 0;
        ctx->next_sfx_index = 0;
        ctx->sound_dependency_count = 0;
        ctx->has_wait_local = 0;
        ctx->has_random_local = 0;
        ctx->has_array_local = 0;
        ctx->has_actor_local = 0;
        ctx->has_actor_bounds_local = 0;
        ctx->asset_dependency_count = 0;
        ctx->has_param_local = 0;
        ctx->has_camera_local = 0;
        ctx->has_camera_dependency = 0;
        ctx->has_wait_call = 0;
        ctx->has_fade_dependency = 0;
        ctx->has_text_dependency = 0;
        ctx->has_overlay_dependency = 0;
        ctx->has_camera_settings_dependency = 0;
        ctx->has_scene_update_dependency = 0;
        ctx->current_scene_auto_fade = 0;
        ctx->current_scene_auto_fade_speed = 1;
        ctx->current_scene_manual_fade = 0;

        if (is_scene_init || is_actor_start) {
            char mode[16] = "";
            if (!gbs_json_document_read_string(event->document, "/spriteMode",
                                               mode, sizeof(mode)))
                snprintf(mode, sizeof(mode), "%s", ctx->default_sprite_mode[0]
                         ? ctx->default_sprite_mode : "8x16");
            if (strcmp(mode, "8x8") != 0 && strcmp(mode, "8x16") != 0) {
                snprintf(ctx->error, sizeof(ctx->error), "Scene has an unsupported sprite mode");
                return 0;
            }
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_%s\n", mode)) {
                snprintf(ctx->error, sizeof(ctx->error), "Could not prepend scene sprite mode");
                return 0;
            }

            GbsJsonValueType fade_type =
                gbs_json_document_value_type(event->document, "/autoFadeSpeed");
            if (fade_type == GBS_JSON_NULL) {
                ctx->current_scene_auto_fade = 0;
            } else if (fade_type == GBS_JSON_NUMBER) {
                double fade = 1.0;
                if (!gbs_json_document_read_number(event->document, "/autoFadeSpeed", &fade) ||
                    floor(fade) != fade || fade < 0 || fade > 6) {
                    snprintf(ctx->error, sizeof(ctx->error), "Scene automatic fade speed is invalid");
                    return 0;
                }
                ctx->current_scene_auto_fade = 1;
                ctx->current_scene_auto_fade_speed = (int)fade;
            } else {
                ctx->current_scene_auto_fade = 1;
                ctx->current_scene_auto_fade_speed = 1;
            }
        }
        if (group.enabled &&
            !begin_source_parameter(ctx, event->ordinal, group.parameter, group.value))
            return 0;
    } else if (new_segment) {
        if (!finish_conditionals(ctx) || !finish_source_parameter(ctx)) return 0;
        snprintf(ctx->current_segment_key, sizeof(ctx->current_segment_key), "%s", segment_key);
        ctx->current_source = *source;
        if (group.enabled &&
            !begin_source_parameter(ctx, event->ordinal, group.parameter, group.value))
            return 0;
    }

    /* Entity metadata follows each visited script segment, even when several
       arrays are combined into one shared GBVM interaction routine. */
    ctx->current_source = *source;

    if (!prepare_conditional_child(ctx, event)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not close GB Studio conditional branch");
        return 0;
    }

    if (!event->commented && strcmp(event->command, "EVENT_FADE_IN") == 0 &&
        (is_scene_init || ctx->current_scene_auto_fade))
        ctx->current_scene_manual_fade = 1;

    ctx->current_event = event;
    if (!compile_event(ctx, event)) {
        char detail[sizeof(ctx->error)];
        snprintf(detail, sizeof(detail), "%s",
                 ctx->error[0] ? ctx->error : "Unknown GBVM event compilation error");
        snprintf(ctx->error, sizeof(ctx->error),
                 "%s: %s '%s' (owner '%s', resource %s, field %s, event #%lu)",
                 detail, source->owner_type, source->owner_name,
                 source->owner_id, source->script_key, event->command,
                 (unsigned long)event->ordinal);
        return 0;
    }
    return 1;
}

int gbs_compile_project_scripts(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        set_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->scripts_total = report->scripts_compiled = report->scripts_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        set_error(error, error_capacity, "Not enough memory for project script compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        set_error(error, error_capacity, "Could not open the complete GB Studio project resource index");
        return 0;
    }

    ScContext context;
    memset(&context, 0, sizeof(context));
    context.project = project;
    snprintf(context.default_sprite_mode, sizeof(context.default_sprite_mode), "8x16");
    char settings_path[SC_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) < (int)sizeof(settings_path)) {
        (void)gbs_json_read_string(settings_path, "spriteMode",
                                   context.default_sprite_mode,
                                   sizeof(context.default_sprite_mode));
    }
    int root_len = snprintf(context.build_root, sizeof(context.build_root), "%s", build_root);
    if (root_len < 0 || (size_t)root_len >= sizeof(context.build_root)) {
        free(project);
        set_error(error, error_capacity, "Generated build root is too long");
        return 0;
    }

    if (!load_project_variables(project, &context) ||
        !load_project_states(project, &context)) {
        set_error(error, error_capacity, context.error);
        free(context.variables);
        free(context.constants);
        free(context.states);
        free(project);
        return 0;
    }

    GbsProjectScriptWalkStats variable_stats;
    if (!gbs_project_script_walk_asset_order(
            project, variable_discovery_bridge, &context, &variable_stats) ||
        variable_stats.truncated || variable_stats.invalid_event_count ||
        variable_stats.malformed_field_count) {
        set_error(error, error_capacity,
                  context.error[0] ? context.error :
                  "Could not resolve the project's global variable references in desktop order");
        free(context.variables);
        free(context.constants);
        free(context.states);
        free(project);
        return 0;
    }

    GbsProjectScriptWalkStats stats;
    int walk_ok = gbs_project_script_walk(project, script_event_bridge, &context, &stats);
    if (walk_ok && (!finish_conditionals(&context) ||
                    !finish_source_parameter(&context))) {
        snprintf(context.error, sizeof(context.error), "Could not finish nested GB Studio conditional branches");
        walk_ok = 0;
    }
    int output_ok = walk_ok && output_script(&context);
    int scene_init_ok = output_ok && compile_empty_scene_initializers(project, &context);
    int globals_ok = scene_init_ok && write_global_tables(&context);
    report->scripts_total = stats.script_count;
    report->scripts_compiled = context.compiled_count;
    if (!walk_ok || !output_ok || !scene_init_ok || !globals_ok || stats.truncated || stats.invalid_event_count ||
        stats.malformed_field_count || stats.unresolved_custom_event_count) {
        report->scripts_failed = 1;
        set_error(error, error_capacity,
                  context.error[0] ? context.error :
                  "Project scripts are malformed, truncated, or contain unresolved custom events");
        free(context.body.data);
        free(context.emitted_symbols);
        free(context.variables);
        free(context.constants);
        free(context.states);
        free(project);
        return 0;
    }

    free(context.body.data);
    free(context.emitted_symbols);
    free(context.variables);
    free(context.constants);
    free(context.states);
    free(project);
    set_error(error, error_capacity, "");
    return 1;
}
 || isalpha((unsigned char)ch) || ch == '_') {
        if (ch == '
                                        const GbsScriptEvent *event,
                                        const char *value_pointer,
                                        const char *destination_symbol) {
    size_t initial_length = ctx->body.length;
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, value_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_REF_SET %s\n"
            "            .R_STOP\n", destination_symbol)) {
        /* Drop the incomplete RPN block so no malformed assembly is retained. */
        ctx->body.length = initial_length;
        if (ctx->body.data) ctx->body.data[initial_length] = '\0';
        return 0;
    }
    return 1;
}

static int compile_variable_set(ScContext *ctx, const GbsScriptEvent *event) {
    char destination_id[GBS_MODEL_TEXT_CAP] = "";
    char destination[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "variable", destination_id,
                              sizeof(destination_id)) ||
        !resolve_variable(ctx, destination_id, destination, sizeof(destination))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE has an invalid destination variable");
        return 0;
    }

    char value_pointer[GBS_SCRIPT_MAX_PATH], value_type[32] = "";
    if (!args_pointer(value_pointer, sizeof(value_pointer), event, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE value path is too long");
        return 0;
    }
    GbsJsonValueType json_type =
        gbs_json_document_value_type(event->document, value_pointer);
    if (json_type == GBS_JSON_NUMBER) {
        double value = 0;
        if (!gbs_json_document_read_number(event->document, value_pointer, &value) ||
            floor(value) != value || value < -32768 || value > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE requires an integer value from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %.0f\n", destination, value);
    }
    if (json_type != GBS_JSON_OBJECT) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "EVENT_SET_VALUE expects a GB Studio ScriptValue object");
        return 0;
    }

    char type_pointer[GBS_SCRIPT_MAX_PATH], raw_value_pointer[GBS_SCRIPT_MAX_PATH];
    char raw_value[GBS_MODEL_TEXT_CAP] = "";
    if (!append_pointer(type_pointer, sizeof(type_pointer), value_pointer, "type") ||
        !gbs_json_document_read_string(event->document, type_pointer,
                                       value_type, sizeof(value_type)) ||
        !append_pointer(raw_value_pointer, sizeof(raw_value_pointer),
                        value_pointer, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE ScriptValue is malformed");
        return 0;
    }

    if (strcmp(value_type, "number") == 0) {
        double value = 0;
        if (!gbs_json_document_read_number(event->document, raw_value_pointer, &value) ||
            floor(value) != value || value < -32768 || value > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE number must be an integer from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %.0f\n", destination, value);
    }
    if (strcmp(value_type, "true") == 0)
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, 1\n", destination);
    if (strcmp(value_type, "false") == 0)
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, 0\n", destination);

    /* Arithmetic ScriptValues are JSON objects, not string-valued leaves.
       Compile them through the recursive GBVM RPN emitter before attempting
       to read the leaf "value" field. */
    if (strcmp(value_type, "add") == 0 ||
        strcmp(value_type, "sub") == 0 ||
        strcmp(value_type, "mul") == 0 ||
        strcmp(value_type, "div") == 0 ||
        strcmp(value_type, "mod") == 0) {
        return emit_script_value_assignment(ctx, event, value_pointer, destination);
    }

    if (!gbs_json_document_read_string(event->document, raw_value_pointer,
                                       raw_value, sizeof(raw_value))) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE ScriptValue is missing its value");
        return 0;
    }
    if (strcmp(value_type, "variable") == 0) {
        char source[SC_TEXT_CAP];
        if (!resolve_variable(ctx, raw_value, source, sizeof(source))) return 0;
        return buffer_append(&ctx->body, "        VM_SET %s, %s\n", destination, source);
    }
    if (strcmp(value_type, "constant") == 0) {
        char constant[SC_TEXT_CAP];
        if (!resolve_constant(ctx, raw_value, constant, sizeof(constant))) return 0;
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %s\n", destination, constant);
    }

    snprintf(ctx->error, sizeof(ctx->error),
             "EVENT_SET_VALUE ScriptValue type '%s' needs the unported GB Studio expression compiler",
             value_type);
    return 0;
}

static int compile_variable_math(ScContext *ctx, const GbsScriptEvent *event) {
    char destination_id[GBS_MODEL_TEXT_CAP] = "", destination[SC_TEXT_CAP] = "";
    char operation[16] = "set", other[16] = "true";
    if (!read_argument_string(event,"vectorX",destination_id,sizeof(destination_id)) ||
        !resolve_variable(ctx,destination_id,destination,sizeof(destination))) {
        if(!ctx->error[0])snprintf(ctx->error,sizeof(ctx->error),"Variable math has an invalid destination");
        return 0;
    }
    (void)read_argument_string(event,"operation",operation,sizeof(operation));
    (void)read_argument_string(event,"other",other,sizeof(other));
    if (!strcmp(other, "rnd")) {
        char min_pointer[GBS_SCRIPT_MAX_PATH], max_pointer[GBS_SCRIPT_MAX_PATH];
        double minimum = 0, maximum = 0;
        if (!args_pointer(min_pointer, sizeof(min_pointer), event, "minValue") ||
            !args_pointer(max_pointer, sizeof(max_pointer), event, "maxValue") ||
            !gbs_json_document_read_number(event->document, min_pointer, &minimum) ||
            !gbs_json_document_read_number(event->document, max_pointer, &maximum) ||
            floor(minimum) != minimum || floor(maximum) != maximum ||
            minimum < -32768 || minimum > 32767 ||
            maximum < minimum || maximum > 32767 ||
            maximum - minimum > 32767) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Random assignment/operation needs valid integer min/max bounds with a range no larger than 32767");
            return 0;
        }
        unsigned range = (unsigned)(maximum - minimum + 1);
        if (strcmp(operation, "set") == 0)
            return buffer_append(&ctx->body, "        VM_RAND %s, %.0f, %u\n",
                                 destination, minimum, range);

        const char *random_op = NULL;
        if (!strcmp(operation, "add")) random_op = ".ADD";
        else if (!strcmp(operation, "sub")) random_op = ".SUB";
        else if (!strcmp(operation, "mul")) random_op = ".MUL";
        else if (!strcmp(operation, "div")) random_op = ".DIV";
        else if (!strcmp(operation, "mod")) random_op = ".MOD";
        if (!random_op) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Random variable math operation '%s' is not supported", operation);
            return 0;
        }
        int clamp = 0;
        char clamp_pointer[GBS_SCRIPT_MAX_PATH];
        if (args_pointer(clamp_pointer, sizeof(clamp_pointer), event, "clamp"))
            (void)gbs_json_document_read_boolean(event->document, clamp_pointer, &clamp);
        ctx->has_random_local = 1;
        if (!buffer_append(&ctx->body,
            "        VM_RAND .LOCAL_TMP0_RAND, %.0f, %u\n", minimum, range))
            return 0;
        if (clamp && !buffer_append(&ctx->body,
            "            .R_INT16 0\n            .R_INT16 255\n")) return 0;
        if (!buffer_append(&ctx->body,
            "            .R_REF %s\n"
            "            .R_REF .LOCAL_TMP0_RAND\n"
            "            .R_OPERATOR %s\n", destination, random_op)) return 0;
        if (clamp && !buffer_append(&ctx->body,
            "            .R_OPERATOR .MIN\n            .R_OPERATOR .MAX\n")) return 0;
        return buffer_append(&ctx->body,
            "            .R_REF_SET %s\n"
            "            .R_STOP\n"
            "        VM_RPN\n", destination);
    }
    if(!strcmp(operation,"set")){
        if(!strcmp(other,"var")){
            char id[GBS_MODEL_TEXT_CAP]="",value[SC_TEXT_CAP]="";
            if(!read_argument_string(event,"vectorY",id,sizeof(id))||
               !resolve_variable(ctx,id,value,sizeof(value)))return 0;
            return buffer_append(&ctx->body,"        VM_SET %s, %s\n",destination,value);
        }
        if(!strcmp(other,"true"))return buffer_append(&ctx->body,"        VM_SET_CONST %s, 1\n",destination);
        if(!strcmp(other,"false"))return buffer_append(&ctx->body,"        VM_SET_CONST %s, 0\n",destination);
        if(!strcmp(other,"val")){
            char pointer[GBS_SCRIPT_MAX_PATH];double value=0;
            if(!args_pointer(pointer,sizeof(pointer),event,"value")||
               !gbs_json_document_read_number(event->document,pointer,&value)||
               floor(value)!=value||value<-32768||value>32767){
                snprintf(ctx->error,sizeof(ctx->error),"Variable set value must be an integer from -32768 to 32767");return 0;
            }
            return buffer_append(&ctx->body,"        VM_SET_CONST %s, %.0f\n",destination,value);
        }
        snprintf(ctx->error,sizeof(ctx->error),"Variable set operand '%s' is not supported",other);return 0;
    }
    const char *op=NULL;
    if(!strcmp(operation,"add"))op=".ADD";
    else if(!strcmp(operation,"sub"))op=".SUB";
    else if(!strcmp(operation,"mul"))op=".MUL";
    else if(!strcmp(operation,"div"))op=".DIV";
    else if(!strcmp(operation,"mod"))op=".MOD";
    if(!op){snprintf(ctx->error,sizeof(ctx->error),"Variable math operation '%s' is not supported",operation);return 0;}

    char source[SC_TEXT_CAP]="";
    double constant=0;
    int operand_kind=0;
    if(!strcmp(other,"var")){
        char id[GBS_MODEL_TEXT_CAP]="";
        if(!read_argument_string(event,"vectorY",id,sizeof(id))||
           !resolve_variable(ctx,id,source,sizeof(source)))return 0;
        operand_kind=1;
    }else if(!strcmp(other,"true")){constant=1;operand_kind=2;}
    else if(!strcmp(other,"false")){constant=0;operand_kind=2;}
    else if(!strcmp(other,"val")){
        char pointer[GBS_SCRIPT_MAX_PATH];
        if(!args_pointer(pointer,sizeof(pointer),event,"value")||
           !gbs_json_document_read_number(event->document,pointer,&constant)||
           floor(constant)!=constant||constant<-32768||constant>32767){
            snprintf(ctx->error,sizeof(ctx->error),"Variable math operand must be an integer from -32768 to 32767");return 0;
        }
        /* GB Studio treats an integer zero operand as a no-op. */
        if(constant==0)return 1;
        operand_kind=2;
    }else{
        snprintf(ctx->error,sizeof(ctx->error),"Variable math operand '%s' is not supported",other);return 0;
    }

    int clamp=0;char pointer[GBS_SCRIPT_MAX_PATH];
    if(args_pointer(pointer,sizeof(pointer),event,"clamp"))
        (void)gbs_json_document_read_boolean(event->document,pointer,&clamp);
    if(clamp&&!buffer_append(&ctx->body,"            .R_INT16 0\n            .R_INT16 255\n"))return 0;
    if(!buffer_append(&ctx->body,"            .R_REF %s\n",destination))return 0;
    if(operand_kind==1){
        if(!buffer_append(&ctx->body,"            .R_REF %s\n",source))return 0;
    }else{
        if(!buffer_append(&ctx->body,"            .R_INT16 %.0f\n",constant))return 0;
    }
    if(!buffer_append(&ctx->body,"            .R_OPERATOR %s\n",op))return 0;
    if(clamp&&!buffer_append(&ctx->body,"            .R_OPERATOR .MIN\n            .R_OPERATOR .MAX\n"))return 0;
    return buffer_append(&ctx->body,
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",destination);
}

static int compile_variable_flags(ScContext *ctx, const GbsScriptEvent *event,
                                  int mode) {
    char id[GBS_MODEL_TEXT_CAP]="",variable[SC_TEXT_CAP]="";
    if(!read_argument_string(event,"variable",id,sizeof(id))||
       !resolve_variable(ctx,id,variable,sizeof(variable))){
        if(!ctx->error[0])snprintf(ctx->error,sizeof(ctx->error),"Flag event has an invalid variable");
        return 0;
    }
    unsigned mask=0;
    for(unsigned i=0;i<16;i++){
        char key[16],pointer[GBS_SCRIPT_MAX_PATH];int enabled=0;
        snprintf(key,sizeof(key),"flag%u",i+1u);
        if(!args_pointer(pointer,sizeof(pointer),event,key))return 0;
        (void)gbs_json_document_read_boolean(event->document,pointer,&enabled);
        if(enabled)mask|=1u<<i;
    }
    if (mode == 2)
        return buffer_append(&ctx->body,
            "        VM_SET_CONST %s, %u\n", variable, mask);
    if (mode == 1) return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT16 -1\n"
        "            .R_INT16 %u\n"
        "            .R_OPERATOR .B_XOR\n"
        "            .R_OPERATOR .B_AND\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",variable,mask,variable);
    return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT16 %u\n"
        "            .R_OPERATOR .B_OR\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",variable,mask,variable);
}

static int reserve_all_global_variables(ScContext *ctx) {
    for (size_t i = 0; i < ctx->variable_count; i++) {
        ScVariable *variable = &ctx->variables[i];
        /* Entity-local variables are stored in per-entity memory, not the
           global variable block cleared by EVENT_RESET_VARIABLES. */
        if (strstr(variable->id, "__L") != NULL || variable->used) continue;
        size_t allocation = variable->length ? variable->length : 1u;
        if (allocation > 256u || ctx->next_variable_offset > 256u - allocation) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Project global variables exceed GB Studio's 256-byte global variable area");
            return 0;
        }
        variable->used = 1;
        variable->offset = ctx->next_variable_offset;
        ctx->next_variable_offset += allocation;
    }
    return 1;
}

static int compile_variables_reset(ScContext *ctx) {
    if (!reserve_all_global_variables(ctx)) return 0;
    /* GB Studio clears the complete global variable block, including unused
       gaps and arrays, rather than issuing one assignment per variable. */
    return buffer_append(&ctx->body,
                         "        VM_MEMSET 0, 0, MAX_GLOBAL_VARS\n");
}

static int close_conditional_frame(ScContext *ctx) {
    if (!ctx->conditional_depth) return 1;
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth - 1u];
    if (frame->is_loop == 2) {
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n", frame->true_label, frame->end_label)) return 0;
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->is_loop) {
        if (!buffer_append(&ctx->body,
            "        VM_IDLE\n"
            "        VM_JUMP %s$\n", frame->true_label)) return 0;
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->true_branch_started) {
        if (!frame->false_branch_started) {
            if (!buffer_append(&ctx->body, "%s$:\n", frame->false_label)) return 0;
        }
        if (!buffer_append(&ctx->body, "%s$:\n", frame->end_label)) return 0;
    } else {
        /* With no true branch, false events are emitted first. The condition
           jumps over them to the empty true branch at the end. */
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n"
            "%s$:\n", frame->end_label, frame->true_label, frame->end_label)) return 0;
    }
    ctx->conditional_depth--;
    return 1;
}

static int prepare_conditional_child(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    while (ctx->conditional_depth &&
           ctx->conditional_stack[ctx->conditional_depth - 1u].parent_depth >= event->depth) {
        if (!close_conditional_frame(ctx)) return 0;
    }
    if (!ctx->conditional_depth) return 1;
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth - 1u];
    if (frame->is_loop || event->depth != frame->parent_depth + 1u) return 1;
    if (strcmp(event->branch, "true") == 0 && !frame->true_branch_started) {
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n", frame->false_label, frame->true_label)) return 0;
        frame->true_branch_started = 1;
    } else if (strcmp(event->branch, "false") == 0 && !frame->false_branch_started) {
        if (frame->true_branch_started) {
            if (!buffer_append(&ctx->body,
                "        VM_JUMP %s$\n"
                "%s$:\n", frame->end_label, frame->false_label)) return 0;
        }
        frame->false_branch_started = 1;
    }
    return 1;
}

static int compile_if_value(ScContext *ctx, const GbsScriptEvent *event) {
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    char operation[16] = "==", pointer[GBS_SCRIPT_MAX_PATH];
    double comparator = 0.0;
    if (!read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable)) ||
        !args_pointer(pointer, sizeof(pointer), event, "operator") ||
        !gbs_json_document_read_string(event->document, pointer, operation, sizeof(operation))) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable comparison event is malformed");
        return 0;
    }
    if (!args_pointer(pointer, sizeof(pointer), event, "comparator") ||
        !gbs_json_document_read_number(event->document, pointer, &comparator) ||
        floor(comparator) != comparator || comparator < -32768 || comparator > 32767) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable comparison value must be an integer from -32768 to 32767");
        return 0;
    }
    const char *op = NULL;
    if (!strcmp(operation, "==")) op = ".EQ";
    else if (!strcmp(operation, "!=")) op = ".NE";
    else if (!strcmp(operation, "<")) op = ".LT";
    else if (!strcmp(operation, ">")) op = ".GT";
    else if (!strcmp(operation, "<=")) op = ".LTE";
    else if (!strcmp(operation, ">=")) op = ".GTE";
    if (!op) {
        snprintf(ctx->error, sizeof(ctx->error), "Unsupported variable comparison operator '%s'", operation);
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF_CONST %s, %s, %.0f, %s$, 0\n",
                         op, variable, comparator, frame->true_label);
}

static int compile_if_input(ScContext *ctx, const GbsScriptEvent *event) {
    static const struct { const char *name; unsigned mask; } keys[] = {
        {"left", 0x02}, {"right", 0x01}, {"up", 0x04}, {"down", 0x08},
        {"a", 0x10}, {"b", 0x20}, {"select", 0x40}, {"start", 0x80}
    };
    char pointer[GBS_SCRIPT_MAX_PATH];
    size_t count = 0;
    unsigned mask = 0;
    if (!args_pointer(pointer, sizeof(pointer), event, "input") ||
        !gbs_json_document_array_length(event->document, pointer, &count) ||
        count > 8u) {
        snprintf(ctx->error, sizeof(ctx->error), "Input condition has an invalid button list");
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        char item_pointer[GBS_SCRIPT_MAX_PATH], name[16] = "";
        if (!append_index(item_pointer, sizeof(item_pointer), pointer, i) ||
            !gbs_json_document_read_string(event->document, item_pointer, name, sizeof(name))) {
            snprintf(ctx->error, sizeof(ctx->error), "Input condition contains an invalid button name");
            return 0;
        }
        int found = 0;
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            if (strcmp(name, keys[k].name) == 0) {
                mask |= keys[k].mask;
                found = 1;
                break;
            }
        }
        if (!found) {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported input button '%s'", name);
            return 0;
        }
    }
    if (!mask) mask = 255u;
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    ctx->has_random_local = 1;
    return buffer_append(&ctx->body,
        "        VM_GET_INT8 .LOCAL_TMP0_RAND, ^/(_joypads + 1)/\n"
        "        VM_RPN\n"
        "            .R_REF .LOCAL_TMP0_RAND\n"
        "            .R_INT8 %u\n"
        "            .R_OPERATOR .B_AND\n"
        "            .R_STOP\n"
        "        VM_IF_CONST .NE, .ARG0, 0, %s$, 1\n",
        mask, frame->true_label);
}

static int compile_if_variable_compare(ScContext *ctx, const GbsScriptEvent *event) {
    char left_id[GBS_MODEL_TEXT_CAP] = "", right_id[GBS_MODEL_TEXT_CAP] = "";
    char left[SC_TEXT_CAP] = "", right[SC_TEXT_CAP] = "";
    char operation[16] = "==", pointer[GBS_SCRIPT_MAX_PATH];
    if (!read_argument_string(event, "vectorX", left_id, sizeof(left_id)) ||
        !read_argument_string(event, "vectorY", right_id, sizeof(right_id)) ||
        !resolve_variable(ctx, left_id, left, sizeof(left)) ||
        !resolve_variable(ctx, right_id, right, sizeof(right)) ||
        !args_pointer(pointer, sizeof(pointer), event, "operator") ||
        !gbs_json_document_read_string(event->document, pointer, operation, sizeof(operation))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Variable-to-variable comparison is malformed");
        return 0;
    }
    const char *op = NULL;
    if (!strcmp(operation, "==")) op = ".EQ";
    else if (!strcmp(operation, "!=")) op = ".NE";
    else if (!strcmp(operation, "<")) op = ".LT";
    else if (!strcmp(operation, ">")) op = ".GT";
    else if (!strcmp(operation, "<=")) op = ".LTE";
    else if (!strcmp(operation, ">=")) op = ".GTE";
    if (!op) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Unsupported variable comparison operator '%s'", operation);
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF %s, %s, %s, %s$, 0\n",
                         op, left, right, frame->true_label);
}

static int compile_event_loop_while(ScContext *ctx,
                                    const GbsScriptEvent *event) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    if (!args_pointer(pointer, sizeof(pointer), event, "condition")) {
        snprintf(ctx->error, sizeof(ctx->error), "While-loop condition path is too long");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_loop = 2;
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "WHILE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "WHILE_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "While-loop label is too long");
        return 0;
    }
    ctx->has_random_local = 1;
    return buffer_append(&ctx->body, "%s$:\n        VM_RPN\n", frame->true_label) &&
           emit_script_value_rpn(ctx, event->document, pointer, 0u) &&
           buffer_append(&ctx->body,
               "            .R_STOP\n"
               "        VM_IF_CONST .EQ, .ARG0, 0, %s$, 1\n",
               frame->end_label);
}

static int compile_event_loop(ScContext *ctx,
                                  const GbsScriptEvent *event) {
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_loop = 1;
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label),
                 "LOOP_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "%s$:\n", frame->true_label);
}

static int compile_if_variable(ScContext *ctx, const GbsScriptEvent *event,
                               int invert) {
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Conditional event has an invalid variable");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label),
                 "IF_TRUE_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label),
                 "IF_FALSE_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label),
                 "IF_END_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF_CONST %s, %s, 0, %s$, 0\n",
                         invert ? ".EQ" : ".NE", variable, frame->true_label);
}

static int finish_conditionals(ScContext *ctx) {
    while (ctx->conditional_depth) {
        if (!close_conditional_frame(ctx)) return 0;
    }
    return 1;
}

static int compile_event(ScContext *ctx, const GbsScriptEvent *event) {
    if (event->commented || strcmp(event->command, "EVENT_END") == 0 ||
        strcmp(event->command, "EVENT_COMMENT") == 0) return 1;

    if (strcmp(event->command, "EVENT_LOOP") == 0)
        return compile_event_loop(ctx, event);
    if (strcmp(event->command, "EVENT_LOOP_WHILE") == 0)
        return compile_event_loop_while(ctx, event);
    if (strcmp(event->command, "EVENT_IF_TRUE") == 0)
        return compile_if_variable(ctx, event, 0);
    if (strcmp(event->command, "EVENT_IF_FALSE") == 0)
        return compile_if_variable(ctx, event, 1);
    if (strcmp(event->command, "EVENT_IF_VALUE") == 0)
        return compile_if_value(ctx, event);
    if (strcmp(event->command, "EVENT_IF_VALUE_COMPARE") == 0)
        return compile_if_variable_compare(ctx, event);
    if (strcmp(event->command, "EVENT_IF_INPUT") == 0)
        return compile_if_input(ctx, event);

    if (strcmp(event->command, "INTERNAL_SET_SPRITE_MODE") == 0) {
        char pointer[GBS_SCRIPT_MAX_PATH], mode[16] = "";
        if (!args_pointer(pointer, sizeof(pointer), event, "mode") ||
            !gbs_json_document_read_string(event->document, pointer, mode, sizeof(mode))) {
            snprintf(ctx->error, sizeof(ctx->error), "Internal sprite mode event is malformed");
            return 0;
        }
        if (strcmp(mode, "8x8") == 0) {
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_8X8\n")) return 0;
        } else if (strcmp(mode, "8x16") == 0) {
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_8X16\n")) return 0;
        } else {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported sprite mode in scene init");
            return 0;
        }
        return 1;
    }

    if (strcmp(event->command, "EVENT_WAIT") == 0) {
        char units_pointer[GBS_SCRIPT_MAX_PATH], value_pointer[GBS_SCRIPT_MAX_PATH];
        char units[16] = "time";
        double value = 0.5;
        if (!args_pointer(units_pointer, sizeof(units_pointer), event, "units")) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_WAIT units path is too long");
            return 0;
        }
        (void)gbs_json_document_read_string(event->document, units_pointer, units, sizeof(units));
        const char *key = strcmp(units, "frames") == 0 ? "frames" : "time";
        if (strcmp(units, "frames") != 0 && strcmp(units, "time") != 0) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_WAIT has an unknown time unit");
            return 0;
        }
        if (!args_pointer(value_pointer, sizeof(value_pointer), event, key) ||
            !read_script_number(event->document, value_pointer,
                                strcmp(units, "frames") == 0 ? 1.0 : 0.5, &value) ||
            value < 0.0 || value > (strcmp(units, "frames") == 0 ? 3600.0 : 60.0)) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "EVENT_WAIT currently supports literal numeric durations only");
            return 0;
        }
        long frames = strcmp(units, "time") == 0
            ? (long)ceil(value * 60.0) : (long)floor(value + 0.5);
        if (frames < 5) {
            for (long i = 0; i < frames; i++) {
                if (!buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
            }
        } else {
            ctx->has_wait_local = 1;
            ctx->has_wait_call = 1;
            if (!buffer_append(&ctx->body,
                "        VM_SET_CONST .LOCAL_TMP0_WAIT_ARGS, %ld\n"
                "        VM_INVOKE b_wait_frames, _wait_frames, 0, .LOCAL_TMP0_WAIT_ARGS\n",
                frames)) return 0;
        }
        return 1;
    }

    if (strcmp(event->command, "EVENT_FADE_IN") == 0 ||
        strcmp(event->command, "EVENT_FADE_OUT") == 0) {
        static const unsigned fade_speeds[] = {0x00, 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F};
        int speed = 2;
        if (!read_fade_speed(event, &speed)) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not read fade speed");
            return 0;
        }
        if (speed < 0 || speed > 6) speed = 2;
        ctx->has_fade_dependency = 1;
        if (strcmp(event->command, "EVENT_FADE_IN") == 0 &&
            !buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
        if (!buffer_append(&ctx->body,
            "        VM_SET_CONST_INT8 _fade_frames_per_step, 0x%02X\n"
            "        %s 1\n",
            fade_speeds[speed],
            strcmp(event->command, "EVENT_FADE_IN") == 0 ? "VM_FADE_IN" : "VM_FADE_OUT"))
            return 0;
        return 1;
    }

    if (strcmp(event->command, "EVENT_MUSIC_STOP") == 0) {
        return buffer_append(&ctx->body, "        VM_MUSIC_STOP\n");
    }

    /* These control-flow commands do not require event arguments or scene
       metadata, so they can be emitted directly and exactly as GB Studio does. */
    if (strcmp(event->command, "EVENT_IDLE") == 0)
        return buffer_append(&ctx->body, "        VM_IDLE\n");

    if (strcmp(event->command, "EVENT_SCRIPT_LOCK") == 0)
        return buffer_append(&ctx->body, "        VM_LOCK\n");

    if (strcmp(event->command, "EVENT_SCRIPT_UNLOCK") == 0)
        return buffer_append(&ctx->body, "        VM_UNLOCK\n");

    if (strcmp(event->command, "EVENT_STOP") == 0)
        return buffer_append(&ctx->body, "        VM_STOP\n");

    if (strcmp(event->command, "EVENT_RNG_SEED") == 0)
        return buffer_append(&ctx->body, "        VM_RANDOMIZE\n");

    if (strcmp(event->command, "EVENT_SOUND_PLAY_EFFECT") == 0)
        return compile_sound_play_effect(ctx, event);

    if (strcmp(event->command, "EVENT_INC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_DEC_VALUE") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char symbol[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "variable", id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Variable increment/decrement has an invalid variable id");
            return 0;
        }
        return emit_variable_increment(ctx, symbol,
               strcmp(event->command, "EVENT_DEC_VALUE") == 0);
    }

    if (strcmp(event->command, "EVENT_RESET_VARIABLES") == 0)
        return compile_variables_reset(ctx);

    if (strcmp(event->command, "EVENT_VARIABLE_MATH") == 0)
        return compile_variable_math(ctx, event);
    if (strcmp(event->command, "EVENT_ADD_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 0);
    if (strcmp(event->command, "EVENT_CLEAR_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 1);
    if (strcmp(event->command, "EVENT_SET_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 2);

    if (strcmp(event->command, "EVENT_SET_VALUE") == 0)
        return compile_variable_set(ctx, event);

    if (strcmp(event->command, "EVENT_SET_TRUE") == 0 ||
        strcmp(event->command, "EVENT_SET_FALSE") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char symbol[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "variable", id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Boolean variable event has an invalid variable id");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %d\n",
                             symbol, strcmp(event->command, "EVENT_SET_TRUE") == 0 ? 1 : 0);
    }

    snprintf(ctx->error, sizeof(ctx->error),
             "Unsupported event %s: its GB Studio event handler has not been ported",
             event->command);
    return 0;
}


static int compile_empty_scene_initializers(const GbsProject *project,
                                            ScContext *ctx) {
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not read scene resource for empty initialization script");
            return 0;
        }
        char symbol[SC_TEXT_CAP] = "";
        if (!gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) ||
            !safe_symbol(symbol)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Scene has a missing or invalid GBVM symbol");
            return 0;
        }
        char filename[SC_TEXT_CAP + 8], path[SC_PATH_CAP];
        snprintf(filename, sizeof(filename), "%s_init.s", symbol);
        char source_dir[SC_PATH_CAP];
        if (!path_join(source_dir, sizeof(source_dir), ctx->build_root, "src/data") ||
            !path_join(path, sizeof(path), source_dir, filename)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Empty scene initializer output path is too long");
            return 0;
        }
        FILE *existing = fopen(path, "rb");
        if (existing) {
            fclose(existing);
            gbs_json_document_close(&document);
            continue;
        }

        char mode[16] = "";
        if (!gbs_json_document_read_string(&document, "/spriteMode", mode, sizeof(mode)))
            snprintf(mode, sizeof(mode), "%s", ctx->default_sprite_mode[0]
                     ? ctx->default_sprite_mode : "8x16");
        if (strcmp(mode, "8x8") != 0 && strcmp(mode, "8x16") != 0) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Scene has an unsupported sprite mode");
            return 0;
        }

        ctx->current_open = 1;
        ctx->current_lock = 1;
        ctx->has_wait_local = 0;
        ctx->has_random_local = 0;
        ctx->has_wait_call = 0;
        ctx->has_fade_dependency = 0;
        ctx->current_scene_manual_fade = 0;
        ctx->current_scene_auto_fade = 1;
        ctx->current_scene_auto_fade_speed = 1;
        snprintf(ctx->current_symbol, sizeof(ctx->current_symbol), "%s_init", symbol);
        snprintf(ctx->current_key, sizeof(ctx->current_key), "%s|scene_init", resource->path);
        if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_%s\n", mode)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Could not write empty scene sprite-mode instruction");
            return 0;
        }

        GbsJsonValueType fade_type =
            gbs_json_document_value_type(&document, "/autoFadeSpeed");
        if (fade_type == GBS_JSON_NULL) {
            ctx->current_scene_auto_fade = 0;
        } else if (fade_type == GBS_JSON_NUMBER) {
            double speed = 1.0;
            if (!gbs_json_document_read_number(&document, "/autoFadeSpeed", &speed) ||
                floor(speed) != speed || speed < 0 || speed > 6) {
                gbs_json_document_close(&document);
                snprintf(ctx->error, sizeof(ctx->error), "Scene automatic fade speed is invalid");
                return 0;
            }
            ctx->current_scene_auto_fade_speed = (int)speed;
        }
        gbs_json_document_close(&document);
        if (!output_script(ctx)) return 0;
    }
    return 1;
}



static int discover_script_value_variables(ScContext *ctx,
                                           const GbsJsonDocument *document,
                                           const char *pointer,
                                           unsigned depth) {
    if (depth > 24u) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "ScriptValue reference scan exceeds the native nesting limit");
        return 0;
    }
    if (gbs_json_document_value_type(document, pointer) != GBS_JSON_OBJECT)
        return 1;

    char type_path[GBS_SCRIPT_MAX_PATH], value_path[GBS_SCRIPT_MAX_PATH];
    char type[32] = "";
    if (!append_pointer(type_path, sizeof(type_path), pointer, "type") ||
        !gbs_json_document_read_string(document, type_path, type, sizeof(type)))
        return 1;

    if (strcmp(type, "variable") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)))
            return 1;
        return resolve_variable(ctx, id, symbol, sizeof(symbol));
    }

    if (strcmp(type, "not") == 0 || strcmp(type, "rnd") == 0 ||
        strcmp(type, "isqrt") == 0 || strcmp(type, "abs") == 0 ||
        strcmp(type, "neg") == 0 || strcmp(type, "bNOT") == 0) {
        char value[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value, sizeof(value), pointer, "value")) return 1;
        return discover_script_value_variables(ctx, document, value, depth + 1u);
    }
    if (strcmp(type, "add") == 0 || strcmp(type, "sub") == 0 ||
        strcmp(type, "mul") == 0 || strcmp(type, "div") == 0 ||
        strcmp(type, "mod") == 0 || strcmp(type, "eq") == 0 ||
        strcmp(type, "ne") == 0 || strcmp(type, "lt") == 0 ||
        strcmp(type, "gt") == 0 || strcmp(type, "lte") == 0 ||
        strcmp(type, "gte") == 0 || strcmp(type, "min") == 0 ||
        strcmp(type, "max") == 0 || strcmp(type, "and") == 0 ||
        strcmp(type, "or") == 0 || strcmp(type, "atan2") == 0 ||
        strcmp(type, "shl") == 0 || strcmp(type, "shr") == 0 ||
        strcmp(type, "bAND") == 0 || strcmp(type, "bOR") == 0 ||
        strcmp(type, "bXOR") == 0) {
        char left[GBS_SCRIPT_MAX_PATH], right[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(left, sizeof(left), pointer, "valueA") ||
            !append_pointer(right, sizeof(right), pointer, "valueB")) return 1;
        if (!discover_script_value_variables(ctx, document, left, depth + 1u) ||
            !discover_script_value_variables(ctx, document, right, depth + 1u)) return 0;
    }
    return 1;
}

static int variable_discovery_bridge(const GbsScriptSource *source,
                                     const GbsScriptEvent *event,
                                     void *context) {
    ScContext *ctx = (ScContext *)context;
    if (event->commented || strcmp(source->owner_type, "customEvent") == 0)
        return 1;

    char id[GBS_MODEL_TEXT_CAP] = "";
    char symbol[SC_TEXT_CAP] = "";
    if (strcmp(event->command, "EVENT_RESET_VARIABLES") == 0)
        return reserve_all_global_variables(ctx);

    if (strcmp(event->command, "EVENT_LOOP_WHILE") == 0) {
        char condition_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(condition_pointer, sizeof(condition_pointer), event, "condition"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                condition_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_SET_VALUE") == 0) {
        if (!read_argument_string(event, "variable", id, sizeof(id)))
            return 1;
        if (!resolve_variable(ctx, id, symbol, sizeof(symbol))) return 0;

        char value_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(value_pointer, sizeof(value_pointer), event, "value"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                value_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_IF_VALUE_COMPARE") == 0) {
        char left_id[GBS_MODEL_TEXT_CAP] = "", right_id[GBS_MODEL_TEXT_CAP] = "";
        char left[SC_TEXT_CAP] = "", right[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "vectorX", left_id, sizeof(left_id)) ||
            !read_argument_string(event, "vectorY", right_id, sizeof(right_id))) return 1;
        return resolve_variable(ctx, left_id, left, sizeof(left)) &&
               resolve_variable(ctx, right_id, right, sizeof(right));
    }

    if (strcmp(event->command, "EVENT_INC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_DEC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_SET_TRUE") == 0 ||
        strcmp(event->command, "EVENT_SET_FALSE") == 0 ||
        strcmp(event->command, "EVENT_IF_TRUE") == 0 ||
        strcmp(event->command, "EVENT_IF_FALSE") == 0 ||
        strcmp(event->command, "EVENT_IF_VALUE") == 0 ||
        strcmp(event->command, "EVENT_ADD_FLAGS") == 0 ||
        strcmp(event->command, "EVENT_CLEAR_FLAGS") == 0 ||
        strcmp(event->command, "EVENT_SET_FLAGS") == 0) {
        if (read_argument_string(event, "variable", id, sizeof(id)))
            return resolve_variable(ctx, id, symbol, sizeof(symbol));
        return 1;
    }

    (void)source;
    return 1;
}

static int script_event_bridge(const GbsScriptSource *source,
                               const GbsScriptEvent *event,
                               void *context) {
    ScContext *ctx = (ScContext *)context;
    char source_key[SC_PATH_CAP];
    int is_scene_init = strcmp(source->owner_type, "scene") == 0 &&
                        strcmp(source->script_key, "script") == 0;
    int is_actor_start = strcmp(source->owner_type, "actor") == 0 &&
                         strcmp(source->script_key, "startScript") == 0;
    int key_length = is_scene_init || is_actor_start
        ? snprintf(source_key, sizeof(source_key), "%s|scene_init", source->resource_path)
        : snprintf(source_key, sizeof(source_key), "%s|%s|%s|%s",
                   source->resource_path, source->pointer,
                   source->owner_type, source->script_key);
    if (key_length < 0 || (size_t)key_length >= sizeof(source_key)) {
        snprintf(ctx->error, sizeof(ctx->error), "Script source key is too long");
        return 0;
    }

    if (!ctx->current_open || strcmp(ctx->current_key, source_key) != 0) {
        if (!finish_conditionals(ctx)) return 0;
        if (!output_script(ctx)) return 0;
        char symbol[SC_TEXT_CAP] = "";
        int lock_script = 0, skip_script = 0;
        if (!make_script_symbol(source, event, symbol, sizeof(symbol),
                                &lock_script, &skip_script,
                                ctx->error, sizeof(ctx->error))) return 0;
        if (skip_script) return 1;
        snprintf(ctx->current_key, sizeof(ctx->current_key), "%s", source_key);
        snprintf(ctx->current_symbol, sizeof(ctx->current_symbol), "%s", symbol);
        ctx->current_open = 1;
        ctx->current_lock = lock_script;
        ctx->next_sfx_index = 0;
        ctx->sound_dependency_count = 0;
        ctx->has_wait_local = 0;
        ctx->has_random_local = 0;
        ctx->has_wait_call = 0;
        ctx->has_fade_dependency = 0;
        ctx->current_scene_auto_fade = 0;
        ctx->current_scene_auto_fade_speed = 1;
        ctx->current_scene_manual_fade = 0;

        if (is_scene_init || is_actor_start) {
            char mode[16] = "";
            if (!gbs_json_document_read_string(event->document, "/spriteMode",
                                               mode, sizeof(mode)))
                snprintf(mode, sizeof(mode), "%s", ctx->default_sprite_mode[0]
                         ? ctx->default_sprite_mode : "8x16");
            if (strcmp(mode, "8x8") != 0 && strcmp(mode, "8x16") != 0) {
                snprintf(ctx->error, sizeof(ctx->error), "Scene has an unsupported sprite mode");
                return 0;
            }
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_%s\n", mode)) {
                snprintf(ctx->error, sizeof(ctx->error), "Could not prepend scene sprite mode");
                return 0;
            }

            GbsJsonValueType fade_type =
                gbs_json_document_value_type(event->document, "/autoFadeSpeed");
            if (fade_type == GBS_JSON_NULL) {
                ctx->current_scene_auto_fade = 0;
            } else if (fade_type == GBS_JSON_NUMBER) {
                double fade = 1.0;
                if (!gbs_json_document_read_number(event->document, "/autoFadeSpeed", &fade) ||
                    floor(fade) != fade || fade < 0 || fade > 6) {
                    snprintf(ctx->error, sizeof(ctx->error), "Scene automatic fade speed is invalid");
                    return 0;
                }
                ctx->current_scene_auto_fade = 1;
                ctx->current_scene_auto_fade_speed = (int)fade;
            } else {
                /* GB Studio's default is 1 when older resources omit this field. */
                ctx->current_scene_auto_fade = 1;
                ctx->current_scene_auto_fade_speed = 1;
            }
        }
    }

    if (!prepare_conditional_child(ctx, event)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not close GB Studio conditional branch");
        return 0;
    }

    if (!event->commented && strcmp(event->command, "EVENT_FADE_IN") == 0 &&
        (is_scene_init || ctx->current_scene_auto_fade))
        ctx->current_scene_manual_fade = 1;

    if (!compile_event(ctx, event)) {
        char detail[sizeof(ctx->error)];
        snprintf(detail, sizeof(detail), "%s",
                 ctx->error[0] ? ctx->error : "Unknown GBVM event compilation error");
        snprintf(ctx->error, sizeof(ctx->error),
                 "%s: %s '%s' (owner '%s', resource %s, field %s, event #%lu)",
                 detail, source->owner_type, source->owner_name,
                 source->owner_id, source->script_key, event->command,
                 (unsigned long)event->ordinal);
        return 0;
    }
    return 1;
}

int gbs_compile_project_scripts(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        set_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->scripts_total = report->scripts_compiled = report->scripts_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        set_error(error, error_capacity, "Not enough memory for project script compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        set_error(error, error_capacity, "Could not open the complete GB Studio project resource index");
        return 0;
    }

    ScContext context;
    memset(&context, 0, sizeof(context));
    context.project = project;
    snprintf(context.default_sprite_mode, sizeof(context.default_sprite_mode), "8x16");
    char settings_path[SC_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) < (int)sizeof(settings_path)) {
        (void)gbs_json_read_string(settings_path, "spriteMode",
                                   context.default_sprite_mode,
                                   sizeof(context.default_sprite_mode));
    }
    int root_len = snprintf(context.build_root, sizeof(context.build_root), "%s", build_root);
    if (root_len < 0 || (size_t)root_len >= sizeof(context.build_root)) {
        free(project);
        set_error(error, error_capacity, "Generated build root is too long");
        return 0;
    }

    if (!load_project_variables(project, &context)) {
        set_error(error, error_capacity, context.error);
        free(context.variables);
        free(context.constants);
        free(project);
        return 0;
    }

    GbsProjectScriptWalkStats variable_stats;
    if (!gbs_project_script_walk_asset_order(
            project, variable_discovery_bridge, &context, &variable_stats) ||
        variable_stats.truncated || variable_stats.invalid_event_count ||
        variable_stats.malformed_field_count) {
        set_error(error, error_capacity,
                  context.error[0] ? context.error :
                  "Could not resolve the project's global variable references in desktop order");
        free(context.variables);
        free(context.constants);
        free(project);
        return 0;
    }

    GbsProjectScriptWalkStats stats;
    int walk_ok = gbs_project_script_walk(project, script_event_bridge, &context, &stats);
    if (walk_ok && !finish_conditionals(&context)) {
        snprintf(context.error, sizeof(context.error), "Could not finish nested GB Studio conditional branches");
        walk_ok = 0;
    }
    int output_ok = walk_ok && output_script(&context);
    int scene_init_ok = output_ok && compile_empty_scene_initializers(project, &context);
    int globals_ok = scene_init_ok && write_global_tables(&context);
    report->scripts_total = stats.script_count;
    report->scripts_compiled = context.compiled_count;
    if (!walk_ok || !output_ok || !scene_init_ok || !globals_ok || stats.truncated || stats.invalid_event_count ||
        stats.malformed_field_count || stats.unresolved_custom_event_count) {
        report->scripts_failed = 1;
        set_error(error, error_capacity,
                  context.error[0] ? context.error :
                  "Project scripts are malformed, truncated, or contain unresolved custom events");
        free(context.body.data);
        free(context.emitted_symbols);
        free(context.variables);
        free(context.constants);
        free(project);
        return 0;
    }

    free(context.body.data);
    free(context.emitted_symbols);
    free(context.variables);
    free(context.constants);
    free(project);
    set_error(error, error_capacity, "");
    return 1;
}
) parser->position++;
        size_t start = parser->position;
        while (isalnum((unsigned char)parser->text[parser->position]) ||
               parser->text[parser->position] == '_') parser->position++;
        size_t length = parser->position - start;
        if (!length || length >= SC_TEXT_CAP) {
            snprintf(parser->ctx->error, sizeof(parser->ctx->error),
                     "Expression contains an invalid variable name");
            return 0;
        }
        char name[SC_TEXT_CAP], symbol[SC_TEXT_CAP], normalized[SC_TEXT_CAP];
        memcpy(name, parser->text + start, length);
        name[length] = '\0';
        if (strcmp(name, "true") == 0 || strcmp(name, "false") == 0) {
            return !parser->emit ||
                buffer_append(&parser->ctx->body, "            .R_INT8 %d\n",
                              strcmp(name, "true") == 0 ? 1 : 0);
        }
        to_asm_symbol(name, normalized, sizeof(normalized));
        size_t index = parser->ctx->variable_count;
        for (size_t i = 0; i < parser->ctx->variable_count; i++) {
            if (strcmp(parser->ctx->variables[i].symbol, normalized) == 0) {
                index = i;
                break;
            }
        }
        if (index == parser->ctx->variable_count ||
            !resolve_variable(parser->ctx, parser->ctx->variables[index].id,
                              symbol, sizeof(symbol))) {
            snprintf(parser->ctx->error, sizeof(parser->ctx->error),
                     "Expression references unknown or unsupported variable '$%s'", name);
            return 0;
        }
        return !parser->emit ||
            buffer_append(&parser->ctx->body, "            .R_REF %s\n", symbol);
    }
    if (isdigit((unsigned char)ch)) {
        char *end = NULL;
        long value = strtol(parser->text + parser->position, &end, 10);
        if (end == parser->text + parser->position || value < -32768 || value > 65535) {
            snprintf(parser->ctx->error, sizeof(parser->ctx->error),
                     "Expression integer is outside the GBVM range");
            return 0;
        }
        parser->position = (size_t)(end - parser->text);
        return !parser->emit ||
            buffer_append(&parser->ctx->body, "            .R_INT16 %ld\n", value);
    }
    snprintf(parser->ctx->error, sizeof(parser->ctx->error),
             "Expression contains an unexpected token near '%s'",
             parser->text + parser->position);
    return 0;
}

static int expression_parse_unary(ScExpressionParser *parser) {
    expression_skip_space(parser);
    if (parser->text[parser->position] == '!') {
        parser->position++;
        return expression_parse_unary(parser) && expression_emit(parser, ".NOT");
    }
    if (parser->text[parser->position] == '-') {
        parser->position++;
        return expression_parse_unary(parser) && expression_emit(parser, ".NEG");
    }
    if (parser->text[parser->position] == '+') {
        parser->position++;
        return expression_parse_unary(parser);
    }
    return expression_parse_primary(parser);
}

static int expression_parse_mul(ScExpressionParser *parser) {
    if (!expression_parse_unary(parser)) return 0;
    for (;;) {
        expression_skip_space(parser);
        char op = parser->text[parser->position];
        const char *code = op == '*' ? ".MUL" : op == '/' ? ".DIV" : op == '%' ? ".MOD" : NULL;
        if (!code) return 1;
        parser->position++;
        if (!expression_parse_unary(parser) || !expression_emit(parser, code)) return 0;
    }
}

static int expression_parse_add(ScExpressionParser *parser) {
    if (!expression_parse_mul(parser)) return 0;
    for (;;) {
        expression_skip_space(parser);
        char op = parser->text[parser->position];
        const char *code = op == '+' ? ".ADD" : op == '-' ? ".SUB" : NULL;
        if (!code) return 1;
        parser->position++;
        if (!expression_parse_mul(parser) || !expression_emit(parser, code)) return 0;
    }
}

static int expression_parse_compare(ScExpressionParser *parser) {
    if (!expression_parse_add(parser)) return 0;
    for (;;) {
        expression_skip_space(parser);
        const char *remaining = parser->text + parser->position;
        const char *code = NULL;
        size_t length = 0;
        if (!strncmp(remaining, "==", 2)) { code = ".EQ"; length = 2; }
        else if (!strncmp(remaining, "!=", 2)) { code = ".NE"; length = 2; }
        else if (!strncmp(remaining, "<=", 2)) { code = ".LTE"; length = 2; }
        else if (!strncmp(remaining, ">=", 2)) { code = ".GTE"; length = 2; }
        else if (*remaining == '<') { code = ".LT"; length = 1; }
        else if (*remaining == '>') { code = ".GT"; length = 1; }
        if (!code) return 1;
        parser->position += length;
        if (!expression_parse_add(parser) || !expression_emit(parser, code)) return 0;
    }
}

static int expression_parse_and(ScExpressionParser *parser) {
    if (!expression_parse_compare(parser)) return 0;
    for (;;) {
        expression_skip_space(parser);
        if (strncmp(parser->text + parser->position, "&&", 2) != 0) return 1;
        parser->position += 2;
        if (!expression_parse_compare(parser) || !expression_emit(parser, ".AND")) return 0;
    }
}

static int expression_parse_or(ScExpressionParser *parser) {
    if (!expression_parse_and(parser)) return 0;
    for (;;) {
        expression_skip_space(parser);
        if (strncmp(parser->text + parser->position, "||", 2) != 0) return 1;
        parser->position += 2;
        if (!expression_parse_and(parser) || !expression_emit(parser, ".OR")) return 0;
    }
}

static int compile_expression_rpn(ScContext *ctx, const char *expression, int emit) {
    ScExpressionParser parser;
    parser.ctx = ctx;
    parser.text = expression && expression[0] ? expression : "0";
    parser.position = 0;
    parser.emit = emit;
    if (!expression_parse_or(&parser)) return 0;
    expression_skip_space(&parser);
    if (parser.text[parser.position]) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Expression contains unsupported syntax near '%s'",
                 parser.text + parser.position);
        return 0;
    }
    return 1;
}

static int emit_script_value_assignment(ScContext *ctx,
                                        const GbsScriptEvent *event,
                                        const char *value_pointer,
                                        const char *destination_symbol) {
    size_t initial_length = ctx->body.length;
    if (!buffer_append(&ctx->body, "        VM_RPN\n") ||
        !emit_script_value_rpn(ctx, event->document, value_pointer, 0u) ||
        !buffer_append(&ctx->body,
            "            .R_REF_SET %s\n"
            "            .R_STOP\n", destination_symbol)) {
        /* Drop the incomplete RPN block so no malformed assembly is retained. */
        ctx->body.length = initial_length;
        if (ctx->body.data) ctx->body.data[initial_length] = '\0';
        return 0;
    }
    return 1;
}

static int compile_variable_set(ScContext *ctx, const GbsScriptEvent *event) {
    char destination_id[GBS_MODEL_TEXT_CAP] = "";
    char destination[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "variable", destination_id,
                              sizeof(destination_id)) ||
        !resolve_variable(ctx, destination_id, destination, sizeof(destination))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE has an invalid destination variable");
        return 0;
    }

    char value_pointer[GBS_SCRIPT_MAX_PATH], value_type[32] = "";
    if (!args_pointer(value_pointer, sizeof(value_pointer), event, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE value path is too long");
        return 0;
    }
    GbsJsonValueType json_type =
        gbs_json_document_value_type(event->document, value_pointer);
    if (json_type == GBS_JSON_NUMBER) {
        double value = 0;
        if (!gbs_json_document_read_number(event->document, value_pointer, &value) ||
            floor(value) != value || value < -32768 || value > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE requires an integer value from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %.0f\n", destination, value);
    }
    if (json_type != GBS_JSON_OBJECT) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "EVENT_SET_VALUE expects a GB Studio ScriptValue object");
        return 0;
    }

    char type_pointer[GBS_SCRIPT_MAX_PATH], raw_value_pointer[GBS_SCRIPT_MAX_PATH];
    char raw_value[GBS_MODEL_TEXT_CAP] = "";
    if (!append_pointer(type_pointer, sizeof(type_pointer), value_pointer, "type") ||
        !gbs_json_document_read_string(event->document, type_pointer,
                                       value_type, sizeof(value_type)) ||
        !append_pointer(raw_value_pointer, sizeof(raw_value_pointer),
                        value_pointer, "value")) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE ScriptValue is malformed");
        return 0;
    }

    if (strcmp(value_type, "number") == 0) {
        double value = 0;
        if (!gbs_json_document_read_number(event->document, raw_value_pointer, &value) ||
            floor(value) != value || value < -32768 || value > 65535) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE number must be an integer from -32768 to 65535");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %.0f\n", destination, value);
    }
    if (strcmp(value_type, "true") == 0)
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, 1\n", destination);
    if (strcmp(value_type, "false") == 0)
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, 0\n", destination);

    /* Arithmetic ScriptValues are JSON objects, not string-valued leaves.
       Compile them through the recursive GBVM RPN emitter before attempting
       to read the leaf "value" field. */
    if (strcmp(value_type, "add") == 0 ||
        strcmp(value_type, "sub") == 0 ||
        strcmp(value_type, "mul") == 0 ||
        strcmp(value_type, "div") == 0 ||
        strcmp(value_type, "mod") == 0) {
        return emit_script_value_assignment(ctx, event, value_pointer, destination);
    }

    if (!gbs_json_document_read_string(event->document, raw_value_pointer,
                                       raw_value, sizeof(raw_value))) {
        snprintf(ctx->error, sizeof(ctx->error), "EVENT_SET_VALUE ScriptValue is missing its value");
        return 0;
    }
    if (strcmp(value_type, "variable") == 0) {
        char source[SC_TEXT_CAP];
        if (!resolve_variable(ctx, raw_value, source, sizeof(source))) return 0;
        return buffer_append(&ctx->body, "        VM_SET %s, %s\n", destination, source);
    }
    if (strcmp(value_type, "constant") == 0) {
        char constant[SC_TEXT_CAP];
        if (!resolve_constant(ctx, raw_value, constant, sizeof(constant))) return 0;
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %s\n", destination, constant);
    }

    snprintf(ctx->error, sizeof(ctx->error),
             "EVENT_SET_VALUE ScriptValue type '%s' needs the unported GB Studio expression compiler",
             value_type);
    return 0;
}

static int compile_variable_math(ScContext *ctx, const GbsScriptEvent *event) {
    char destination_id[GBS_MODEL_TEXT_CAP] = "", destination[SC_TEXT_CAP] = "";
    char operation[16] = "set", other[16] = "true";
    if (!read_argument_string(event,"vectorX",destination_id,sizeof(destination_id)) ||
        !resolve_variable(ctx,destination_id,destination,sizeof(destination))) {
        if(!ctx->error[0])snprintf(ctx->error,sizeof(ctx->error),"Variable math has an invalid destination");
        return 0;
    }
    (void)read_argument_string(event,"operation",operation,sizeof(operation));
    (void)read_argument_string(event,"other",other,sizeof(other));
    if (!strcmp(other, "rnd")) {
        char min_pointer[GBS_SCRIPT_MAX_PATH], max_pointer[GBS_SCRIPT_MAX_PATH];
        double minimum = 0, maximum = 0;
        if (!args_pointer(min_pointer, sizeof(min_pointer), event, "minValue") ||
            !args_pointer(max_pointer, sizeof(max_pointer), event, "maxValue") ||
            !gbs_json_document_read_number(event->document, min_pointer, &minimum) ||
            !gbs_json_document_read_number(event->document, max_pointer, &maximum) ||
            floor(minimum) != minimum || floor(maximum) != maximum ||
            minimum < -32768 || minimum > 32767 ||
            maximum < minimum || maximum > 32767 ||
            maximum - minimum > 32767) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Random assignment/operation needs valid integer min/max bounds with a range no larger than 32767");
            return 0;
        }
        unsigned range = (unsigned)(maximum - minimum + 1);
        if (strcmp(operation, "set") == 0)
            return buffer_append(&ctx->body, "        VM_RAND %s, %.0f, %u\n",
                                 destination, minimum, range);

        const char *random_op = NULL;
        if (!strcmp(operation, "add")) random_op = ".ADD";
        else if (!strcmp(operation, "sub")) random_op = ".SUB";
        else if (!strcmp(operation, "mul")) random_op = ".MUL";
        else if (!strcmp(operation, "div")) random_op = ".DIV";
        else if (!strcmp(operation, "mod")) random_op = ".MOD";
        if (!random_op) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Random variable math operation '%s' is not supported", operation);
            return 0;
        }
        int clamp = 0;
        char clamp_pointer[GBS_SCRIPT_MAX_PATH];
        if (args_pointer(clamp_pointer, sizeof(clamp_pointer), event, "clamp"))
            (void)gbs_json_document_read_boolean(event->document, clamp_pointer, &clamp);
        ctx->has_random_local = 1;
        if (!buffer_append(&ctx->body,
            "        VM_RAND .LOCAL_TMP0_RAND, %.0f, %u\n", minimum, range))
            return 0;
        if (clamp && !buffer_append(&ctx->body,
            "            .R_INT16 0\n            .R_INT16 255\n")) return 0;
        if (!buffer_append(&ctx->body,
            "            .R_REF %s\n"
            "            .R_REF .LOCAL_TMP0_RAND\n"
            "            .R_OPERATOR %s\n", destination, random_op)) return 0;
        if (clamp && !buffer_append(&ctx->body,
            "            .R_OPERATOR .MIN\n            .R_OPERATOR .MAX\n")) return 0;
        return buffer_append(&ctx->body,
            "            .R_REF_SET %s\n"
            "            .R_STOP\n"
            "        VM_RPN\n", destination);
    }
    if(!strcmp(operation,"set")){
        if(!strcmp(other,"var")){
            char id[GBS_MODEL_TEXT_CAP]="",value[SC_TEXT_CAP]="";
            if(!read_argument_string(event,"vectorY",id,sizeof(id))||
               !resolve_variable(ctx,id,value,sizeof(value)))return 0;
            return buffer_append(&ctx->body,"        VM_SET %s, %s\n",destination,value);
        }
        if(!strcmp(other,"true"))return buffer_append(&ctx->body,"        VM_SET_CONST %s, 1\n",destination);
        if(!strcmp(other,"false"))return buffer_append(&ctx->body,"        VM_SET_CONST %s, 0\n",destination);
        if(!strcmp(other,"val")){
            char pointer[GBS_SCRIPT_MAX_PATH];double value=0;
            if(!args_pointer(pointer,sizeof(pointer),event,"value")||
               !gbs_json_document_read_number(event->document,pointer,&value)||
               floor(value)!=value||value<-32768||value>32767){
                snprintf(ctx->error,sizeof(ctx->error),"Variable set value must be an integer from -32768 to 32767");return 0;
            }
            return buffer_append(&ctx->body,"        VM_SET_CONST %s, %.0f\n",destination,value);
        }
        snprintf(ctx->error,sizeof(ctx->error),"Variable set operand '%s' is not supported",other);return 0;
    }
    const char *op=NULL;
    if(!strcmp(operation,"add"))op=".ADD";
    else if(!strcmp(operation,"sub"))op=".SUB";
    else if(!strcmp(operation,"mul"))op=".MUL";
    else if(!strcmp(operation,"div"))op=".DIV";
    else if(!strcmp(operation,"mod"))op=".MOD";
    if(!op){snprintf(ctx->error,sizeof(ctx->error),"Variable math operation '%s' is not supported",operation);return 0;}

    char source[SC_TEXT_CAP]="";
    double constant=0;
    int operand_kind=0;
    if(!strcmp(other,"var")){
        char id[GBS_MODEL_TEXT_CAP]="";
        if(!read_argument_string(event,"vectorY",id,sizeof(id))||
           !resolve_variable(ctx,id,source,sizeof(source)))return 0;
        operand_kind=1;
    }else if(!strcmp(other,"true")){constant=1;operand_kind=2;}
    else if(!strcmp(other,"false")){constant=0;operand_kind=2;}
    else if(!strcmp(other,"val")){
        char pointer[GBS_SCRIPT_MAX_PATH];
        if(!args_pointer(pointer,sizeof(pointer),event,"value")||
           !gbs_json_document_read_number(event->document,pointer,&constant)||
           floor(constant)!=constant||constant<-32768||constant>32767){
            snprintf(ctx->error,sizeof(ctx->error),"Variable math operand must be an integer from -32768 to 32767");return 0;
        }
        /* GB Studio treats an integer zero operand as a no-op. */
        if(constant==0)return 1;
        operand_kind=2;
    }else{
        snprintf(ctx->error,sizeof(ctx->error),"Variable math operand '%s' is not supported",other);return 0;
    }

    int clamp=0;char pointer[GBS_SCRIPT_MAX_PATH];
    if(args_pointer(pointer,sizeof(pointer),event,"clamp"))
        (void)gbs_json_document_read_boolean(event->document,pointer,&clamp);
    if(clamp&&!buffer_append(&ctx->body,"            .R_INT16 0\n            .R_INT16 255\n"))return 0;
    if(!buffer_append(&ctx->body,"            .R_REF %s\n",destination))return 0;
    if(operand_kind==1){
        if(!buffer_append(&ctx->body,"            .R_REF %s\n",source))return 0;
    }else{
        if(!buffer_append(&ctx->body,"            .R_INT16 %.0f\n",constant))return 0;
    }
    if(!buffer_append(&ctx->body,"            .R_OPERATOR %s\n",op))return 0;
    if(clamp&&!buffer_append(&ctx->body,"            .R_OPERATOR .MIN\n            .R_OPERATOR .MAX\n"))return 0;
    return buffer_append(&ctx->body,
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",destination);
}

static int compile_variable_flags(ScContext *ctx, const GbsScriptEvent *event,
                                  int mode) {
    char id[GBS_MODEL_TEXT_CAP]="",variable[SC_TEXT_CAP]="";
    if(!read_argument_string(event,"variable",id,sizeof(id))||
       !resolve_variable(ctx,id,variable,sizeof(variable))){
        if(!ctx->error[0])snprintf(ctx->error,sizeof(ctx->error),"Flag event has an invalid variable");
        return 0;
    }
    unsigned mask=0;
    for(unsigned i=0;i<16;i++){
        char key[16],pointer[GBS_SCRIPT_MAX_PATH];int enabled=0;
        snprintf(key,sizeof(key),"flag%u",i+1u);
        if(!args_pointer(pointer,sizeof(pointer),event,key))return 0;
        (void)gbs_json_document_read_boolean(event->document,pointer,&enabled);
        if(enabled)mask|=1u<<i;
    }
    if (mode == 2)
        return buffer_append(&ctx->body,
            "        VM_SET_CONST %s, %u\n", variable, mask);
    if (mode == 1) return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT16 -1\n"
        "            .R_INT16 %u\n"
        "            .R_OPERATOR .B_XOR\n"
        "            .R_OPERATOR .B_AND\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",variable,mask,variable);
    return buffer_append(&ctx->body,
        "            .R_REF %s\n"
        "            .R_INT16 %u\n"
        "            .R_OPERATOR .B_OR\n"
        "            .R_REF_SET %s\n"
        "            .R_STOP\n"
        "        VM_RPN\n",variable,mask,variable);
}

static int reserve_all_global_variables(ScContext *ctx) {
    for (size_t i = 0; i < ctx->variable_count; i++) {
        ScVariable *variable = &ctx->variables[i];
        /* Entity-local variables are stored in per-entity memory, not the
           global variable block cleared by EVENT_RESET_VARIABLES. */
        if (strstr(variable->id, "__L") != NULL || variable->used) continue;
        size_t allocation = variable->length ? variable->length : 1u;
        if (allocation > 256u || ctx->next_variable_offset > 256u - allocation) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "Project global variables exceed GB Studio's 256-byte global variable area");
            return 0;
        }
        variable->used = 1;
        variable->offset = ctx->next_variable_offset;
        ctx->next_variable_offset += allocation;
    }
    return 1;
}

static int compile_variables_reset(ScContext *ctx) {
    if (!reserve_all_global_variables(ctx)) return 0;
    /* GB Studio clears the complete global variable block, including unused
       gaps and arrays, rather than issuing one assignment per variable. */
    return buffer_append(&ctx->body,
                         "        VM_MEMSET 0, 0, MAX_GLOBAL_VARS\n");
}

static int close_conditional_frame(ScContext *ctx) {
    if (!ctx->conditional_depth) return 1;
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth - 1u];
    if (frame->is_loop == 2) {
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n", frame->true_label, frame->end_label)) return 0;
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->is_loop) {
        if (!buffer_append(&ctx->body,
            "        VM_IDLE\n"
            "        VM_JUMP %s$\n", frame->true_label)) return 0;
        ctx->conditional_depth--;
        return 1;
    }
    if (frame->true_branch_started) {
        if (!frame->false_branch_started) {
            if (!buffer_append(&ctx->body, "%s$:\n", frame->false_label)) return 0;
        }
        if (!buffer_append(&ctx->body, "%s$:\n", frame->end_label)) return 0;
    } else {
        /* With no true branch, false events are emitted first. The condition
           jumps over them to the empty true branch at the end. */
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n"
            "%s$:\n", frame->end_label, frame->true_label, frame->end_label)) return 0;
    }
    ctx->conditional_depth--;
    return 1;
}

static int prepare_conditional_child(ScContext *ctx,
                                     const GbsScriptEvent *event) {
    while (ctx->conditional_depth &&
           ctx->conditional_stack[ctx->conditional_depth - 1u].parent_depth >= event->depth) {
        if (!close_conditional_frame(ctx)) return 0;
    }
    if (!ctx->conditional_depth) return 1;
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth - 1u];
    if (frame->is_loop || event->depth != frame->parent_depth + 1u) return 1;
    if (strcmp(event->branch, "true") == 0 && !frame->true_branch_started) {
        if (!buffer_append(&ctx->body,
            "        VM_JUMP %s$\n"
            "%s$:\n", frame->false_label, frame->true_label)) return 0;
        frame->true_branch_started = 1;
    } else if (strcmp(event->branch, "false") == 0 && !frame->false_branch_started) {
        if (frame->true_branch_started) {
            if (!buffer_append(&ctx->body,
                "        VM_JUMP %s$\n"
                "%s$:\n", frame->end_label, frame->false_label)) return 0;
        }
        frame->false_branch_started = 1;
    }
    return 1;
}

static int compile_if_value(ScContext *ctx, const GbsScriptEvent *event) {
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    char operation[16] = "==", pointer[GBS_SCRIPT_MAX_PATH];
    double comparator = 0.0;
    if (!read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable)) ||
        !args_pointer(pointer, sizeof(pointer), event, "operator") ||
        !gbs_json_document_read_string(event->document, pointer, operation, sizeof(operation))) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable comparison event is malformed");
        return 0;
    }
    if (!args_pointer(pointer, sizeof(pointer), event, "comparator") ||
        !gbs_json_document_read_number(event->document, pointer, &comparator) ||
        floor(comparator) != comparator || comparator < -32768 || comparator > 32767) {
        snprintf(ctx->error, sizeof(ctx->error), "Variable comparison value must be an integer from -32768 to 32767");
        return 0;
    }
    const char *op = NULL;
    if (!strcmp(operation, "==")) op = ".EQ";
    else if (!strcmp(operation, "!=")) op = ".NE";
    else if (!strcmp(operation, "<")) op = ".LT";
    else if (!strcmp(operation, ">")) op = ".GT";
    else if (!strcmp(operation, "<=")) op = ".LTE";
    else if (!strcmp(operation, ">=")) op = ".GTE";
    if (!op) {
        snprintf(ctx->error, sizeof(ctx->error), "Unsupported variable comparison operator '%s'", operation);
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF_CONST %s, %s, %.0f, %s$, 0\n",
                         op, variable, comparator, frame->true_label);
}

static int compile_if_input(ScContext *ctx, const GbsScriptEvent *event) {
    static const struct { const char *name; unsigned mask; } keys[] = {
        {"left", 0x02}, {"right", 0x01}, {"up", 0x04}, {"down", 0x08},
        {"a", 0x10}, {"b", 0x20}, {"select", 0x40}, {"start", 0x80}
    };
    char pointer[GBS_SCRIPT_MAX_PATH];
    size_t count = 0;
    unsigned mask = 0;
    if (!args_pointer(pointer, sizeof(pointer), event, "input") ||
        !gbs_json_document_array_length(event->document, pointer, &count) ||
        count > 8u) {
        snprintf(ctx->error, sizeof(ctx->error), "Input condition has an invalid button list");
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        char item_pointer[GBS_SCRIPT_MAX_PATH], name[16] = "";
        if (!append_index(item_pointer, sizeof(item_pointer), pointer, i) ||
            !gbs_json_document_read_string(event->document, item_pointer, name, sizeof(name))) {
            snprintf(ctx->error, sizeof(ctx->error), "Input condition contains an invalid button name");
            return 0;
        }
        int found = 0;
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            if (strcmp(name, keys[k].name) == 0) {
                mask |= keys[k].mask;
                found = 1;
                break;
            }
        }
        if (!found) {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported input button '%s'", name);
            return 0;
        }
    }
    if (!mask) mask = 255u;
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    ctx->has_random_local = 1;
    return buffer_append(&ctx->body,
        "        VM_GET_INT8 .LOCAL_TMP0_RAND, ^/(_joypads + 1)/\n"
        "        VM_RPN\n"
        "            .R_REF .LOCAL_TMP0_RAND\n"
        "            .R_INT8 %u\n"
        "            .R_OPERATOR .B_AND\n"
        "            .R_STOP\n"
        "        VM_IF_CONST .NE, .ARG0, 0, %s$, 1\n",
        mask, frame->true_label);
}

static int compile_if_variable_compare(ScContext *ctx, const GbsScriptEvent *event) {
    char left_id[GBS_MODEL_TEXT_CAP] = "", right_id[GBS_MODEL_TEXT_CAP] = "";
    char left[SC_TEXT_CAP] = "", right[SC_TEXT_CAP] = "";
    char operation[16] = "==", pointer[GBS_SCRIPT_MAX_PATH];
    if (!read_argument_string(event, "vectorX", left_id, sizeof(left_id)) ||
        !read_argument_string(event, "vectorY", right_id, sizeof(right_id)) ||
        !resolve_variable(ctx, left_id, left, sizeof(left)) ||
        !resolve_variable(ctx, right_id, right, sizeof(right)) ||
        !args_pointer(pointer, sizeof(pointer), event, "operator") ||
        !gbs_json_document_read_string(event->document, pointer, operation, sizeof(operation))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Variable-to-variable comparison is malformed");
        return 0;
    }
    const char *op = NULL;
    if (!strcmp(operation, "==")) op = ".EQ";
    else if (!strcmp(operation, "!=")) op = ".NE";
    else if (!strcmp(operation, "<")) op = ".LT";
    else if (!strcmp(operation, ">")) op = ".GT";
    else if (!strcmp(operation, "<=")) op = ".LTE";
    else if (!strcmp(operation, ">=")) op = ".GTE";
    if (!op) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "Unsupported variable comparison operator '%s'", operation);
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "IF_TRUE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label), "IF_FALSE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "IF_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF %s, %s, %s, %s$, 0\n",
                         op, left, right, frame->true_label);
}

static int compile_event_loop_while(ScContext *ctx,
                                    const GbsScriptEvent *event) {
    char pointer[GBS_SCRIPT_MAX_PATH];
    if (!args_pointer(pointer, sizeof(pointer), event, "condition")) {
        snprintf(ctx->error, sizeof(ctx->error), "While-loop condition path is too long");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_loop = 2;
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label), "WHILE_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label), "WHILE_END_%lu",
                 (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "While-loop label is too long");
        return 0;
    }
    ctx->has_random_local = 1;
    return buffer_append(&ctx->body, "%s$:\n        VM_RPN\n", frame->true_label) &&
           emit_script_value_rpn(ctx, event->document, pointer, 0u) &&
           buffer_append(&ctx->body,
               "            .R_STOP\n"
               "        VM_IF_CONST .EQ, .ARG0, 0, %s$, 1\n",
               frame->end_label);
}

static int compile_event_loop(ScContext *ctx,
                                  const GbsScriptEvent *event) {
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->is_loop = 1;
    frame->parent_depth = event->depth;
    if (snprintf(frame->true_label, sizeof(frame->true_label),
                 "LOOP_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Loop label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "%s$:\n", frame->true_label);
}

static int compile_if_variable(ScContext *ctx, const GbsScriptEvent *event,
                               int invert) {
    char id[GBS_MODEL_TEXT_CAP] = "", variable[SC_TEXT_CAP] = "";
    if (!read_argument_string(event, "variable", id, sizeof(id)) ||
        !resolve_variable(ctx, id, variable, sizeof(variable))) {
        if (!ctx->error[0])
            snprintf(ctx->error, sizeof(ctx->error), "Conditional event has an invalid variable");
        return 0;
    }
    if (ctx->conditional_depth >= GBS_SCRIPT_MAX_DEPTH) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional nesting exceeds the GB Studio script limit");
        return 0;
    }
    ScConditionalFrame *frame = &ctx->conditional_stack[ctx->conditional_depth++];
    memset(frame, 0, sizeof(*frame));
    frame->parent_depth = event->depth;
    frame->parent_ordinal = event->ordinal;
    if (snprintf(frame->true_label, sizeof(frame->true_label),
                 "IF_TRUE_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->true_label) ||
        snprintf(frame->false_label, sizeof(frame->false_label),
                 "IF_FALSE_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->false_label) ||
        snprintf(frame->end_label, sizeof(frame->end_label),
                 "IF_END_%lu", (unsigned long)event->ordinal) >= (int)sizeof(frame->end_label)) {
        snprintf(ctx->error, sizeof(ctx->error), "Conditional label is too long");
        return 0;
    }
    return buffer_append(&ctx->body, "        VM_IF_CONST %s, %s, 0, %s$, 0\n",
                         invert ? ".EQ" : ".NE", variable, frame->true_label);
}

static int finish_conditionals(ScContext *ctx) {
    while (ctx->conditional_depth) {
        if (!close_conditional_frame(ctx)) return 0;
    }
    return 1;
}

static int compile_event(ScContext *ctx, const GbsScriptEvent *event) {
    if (event->commented || strcmp(event->command, "EVENT_END") == 0 ||
        strcmp(event->command, "EVENT_COMMENT") == 0) return 1;

    if (strcmp(event->command, "EVENT_LOOP") == 0)
        return compile_event_loop(ctx, event);
    if (strcmp(event->command, "EVENT_LOOP_WHILE") == 0)
        return compile_event_loop_while(ctx, event);
    if (strcmp(event->command, "EVENT_IF_TRUE") == 0)
        return compile_if_variable(ctx, event, 0);
    if (strcmp(event->command, "EVENT_IF_FALSE") == 0)
        return compile_if_variable(ctx, event, 1);
    if (strcmp(event->command, "EVENT_IF_VALUE") == 0)
        return compile_if_value(ctx, event);
    if (strcmp(event->command, "EVENT_IF_VALUE_COMPARE") == 0)
        return compile_if_variable_compare(ctx, event);
    if (strcmp(event->command, "EVENT_IF_INPUT") == 0)
        return compile_if_input(ctx, event);

    if (strcmp(event->command, "INTERNAL_SET_SPRITE_MODE") == 0) {
        char pointer[GBS_SCRIPT_MAX_PATH], mode[16] = "";
        if (!args_pointer(pointer, sizeof(pointer), event, "mode") ||
            !gbs_json_document_read_string(event->document, pointer, mode, sizeof(mode))) {
            snprintf(ctx->error, sizeof(ctx->error), "Internal sprite mode event is malformed");
            return 0;
        }
        if (strcmp(mode, "8x8") == 0) {
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_8X8\n")) return 0;
        } else if (strcmp(mode, "8x16") == 0) {
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_8X16\n")) return 0;
        } else {
            snprintf(ctx->error, sizeof(ctx->error), "Unsupported sprite mode in scene init");
            return 0;
        }
        return 1;
    }

    if (strcmp(event->command, "EVENT_WAIT") == 0) {
        char units_pointer[GBS_SCRIPT_MAX_PATH], value_pointer[GBS_SCRIPT_MAX_PATH];
        char units[16] = "time";
        double value = 0.5;
        if (!args_pointer(units_pointer, sizeof(units_pointer), event, "units")) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_WAIT units path is too long");
            return 0;
        }
        (void)gbs_json_document_read_string(event->document, units_pointer, units, sizeof(units));
        const char *key = strcmp(units, "frames") == 0 ? "frames" : "time";
        if (strcmp(units, "frames") != 0 && strcmp(units, "time") != 0) {
            snprintf(ctx->error, sizeof(ctx->error), "EVENT_WAIT has an unknown time unit");
            return 0;
        }
        if (!args_pointer(value_pointer, sizeof(value_pointer), event, key) ||
            !read_script_number(event->document, value_pointer,
                                strcmp(units, "frames") == 0 ? 1.0 : 0.5, &value) ||
            value < 0.0 || value > (strcmp(units, "frames") == 0 ? 3600.0 : 60.0)) {
            snprintf(ctx->error, sizeof(ctx->error),
                     "EVENT_WAIT currently supports literal numeric durations only");
            return 0;
        }
        long frames = strcmp(units, "time") == 0
            ? (long)ceil(value * 60.0) : (long)floor(value + 0.5);
        if (frames < 5) {
            for (long i = 0; i < frames; i++) {
                if (!buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
            }
        } else {
            ctx->has_wait_local = 1;
            ctx->has_wait_call = 1;
            if (!buffer_append(&ctx->body,
                "        VM_SET_CONST .LOCAL_TMP0_WAIT_ARGS, %ld\n"
                "        VM_INVOKE b_wait_frames, _wait_frames, 0, .LOCAL_TMP0_WAIT_ARGS\n",
                frames)) return 0;
        }
        return 1;
    }

    if (strcmp(event->command, "EVENT_FADE_IN") == 0 ||
        strcmp(event->command, "EVENT_FADE_OUT") == 0) {
        static const unsigned fade_speeds[] = {0x00, 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F};
        int speed = 2;
        if (!read_fade_speed(event, &speed)) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not read fade speed");
            return 0;
        }
        if (speed < 0 || speed > 6) speed = 2;
        ctx->has_fade_dependency = 1;
        if (strcmp(event->command, "EVENT_FADE_IN") == 0 &&
            !buffer_append(&ctx->body, "        VM_IDLE\n")) return 0;
        if (!buffer_append(&ctx->body,
            "        VM_SET_CONST_INT8 _fade_frames_per_step, 0x%02X\n"
            "        %s 1\n",
            fade_speeds[speed],
            strcmp(event->command, "EVENT_FADE_IN") == 0 ? "VM_FADE_IN" : "VM_FADE_OUT"))
            return 0;
        return 1;
    }

    if (strcmp(event->command, "EVENT_MUSIC_STOP") == 0) {
        return buffer_append(&ctx->body, "        VM_MUSIC_STOP\n");
    }

    /* These control-flow commands do not require event arguments or scene
       metadata, so they can be emitted directly and exactly as GB Studio does. */
    if (strcmp(event->command, "EVENT_IDLE") == 0)
        return buffer_append(&ctx->body, "        VM_IDLE\n");

    if (strcmp(event->command, "EVENT_SCRIPT_LOCK") == 0)
        return buffer_append(&ctx->body, "        VM_LOCK\n");

    if (strcmp(event->command, "EVENT_SCRIPT_UNLOCK") == 0)
        return buffer_append(&ctx->body, "        VM_UNLOCK\n");

    if (strcmp(event->command, "EVENT_STOP") == 0)
        return buffer_append(&ctx->body, "        VM_STOP\n");

    if (strcmp(event->command, "EVENT_RNG_SEED") == 0)
        return buffer_append(&ctx->body, "        VM_RANDOMIZE\n");

    if (strcmp(event->command, "EVENT_SOUND_PLAY_EFFECT") == 0)
        return compile_sound_play_effect(ctx, event);

    if (strcmp(event->command, "EVENT_INC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_DEC_VALUE") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char symbol[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "variable", id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Variable increment/decrement has an invalid variable id");
            return 0;
        }
        return emit_variable_increment(ctx, symbol,
               strcmp(event->command, "EVENT_DEC_VALUE") == 0);
    }

    if (strcmp(event->command, "EVENT_RESET_VARIABLES") == 0)
        return compile_variables_reset(ctx);

    if (strcmp(event->command, "EVENT_VARIABLE_MATH") == 0)
        return compile_variable_math(ctx, event);
    if (strcmp(event->command, "EVENT_ADD_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 0);
    if (strcmp(event->command, "EVENT_CLEAR_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 1);
    if (strcmp(event->command, "EVENT_SET_FLAGS") == 0)
        return compile_variable_flags(ctx, event, 2);

    if (strcmp(event->command, "EVENT_SET_VALUE") == 0)
        return compile_variable_set(ctx, event);

    if (strcmp(event->command, "EVENT_SET_TRUE") == 0 ||
        strcmp(event->command, "EVENT_SET_FALSE") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "";
        char symbol[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "variable", id, sizeof(id)) ||
            !resolve_variable(ctx, id, symbol, sizeof(symbol))) {
            if (!ctx->error[0])
                snprintf(ctx->error, sizeof(ctx->error), "Boolean variable event has an invalid variable id");
            return 0;
        }
        return buffer_append(&ctx->body, "        VM_SET_CONST %s, %d\n",
                             symbol, strcmp(event->command, "EVENT_SET_TRUE") == 0 ? 1 : 0);
    }

    snprintf(ctx->error, sizeof(ctx->error),
             "Unsupported event %s: its GB Studio event handler has not been ported",
             event->command);
    return 0;
}


static int compile_empty_scene_initializers(const GbsProject *project,
                                            ScContext *ctx) {
    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (strcmp(resource->type, "scene") != 0) continue;
        GbsJsonDocument document;
        if (!gbs_json_document_open(&document, resource->path)) {
            snprintf(ctx->error, sizeof(ctx->error), "Could not read scene resource for empty initialization script");
            return 0;
        }
        char symbol[SC_TEXT_CAP] = "";
        if (!gbs_json_document_read_string(&document, "/symbol", symbol, sizeof(symbol)) ||
            !safe_symbol(symbol)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Scene has a missing or invalid GBVM symbol");
            return 0;
        }
        char filename[SC_TEXT_CAP + 8], path[SC_PATH_CAP];
        snprintf(filename, sizeof(filename), "%s_init.s", symbol);
        char source_dir[SC_PATH_CAP];
        if (!path_join(source_dir, sizeof(source_dir), ctx->build_root, "src/data") ||
            !path_join(path, sizeof(path), source_dir, filename)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Empty scene initializer output path is too long");
            return 0;
        }
        FILE *existing = fopen(path, "rb");
        if (existing) {
            fclose(existing);
            gbs_json_document_close(&document);
            continue;
        }

        char mode[16] = "";
        if (!gbs_json_document_read_string(&document, "/spriteMode", mode, sizeof(mode)))
            snprintf(mode, sizeof(mode), "%s", ctx->default_sprite_mode[0]
                     ? ctx->default_sprite_mode : "8x16");
        if (strcmp(mode, "8x8") != 0 && strcmp(mode, "8x16") != 0) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Scene has an unsupported sprite mode");
            return 0;
        }

        ctx->current_open = 1;
        ctx->current_lock = 1;
        ctx->has_wait_local = 0;
        ctx->has_random_local = 0;
        ctx->has_wait_call = 0;
        ctx->has_fade_dependency = 0;
        ctx->current_scene_manual_fade = 0;
        ctx->current_scene_auto_fade = 1;
        ctx->current_scene_auto_fade_speed = 1;
        snprintf(ctx->current_symbol, sizeof(ctx->current_symbol), "%s_init", symbol);
        snprintf(ctx->current_key, sizeof(ctx->current_key), "%s|scene_init", resource->path);
        if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_%s\n", mode)) {
            gbs_json_document_close(&document);
            snprintf(ctx->error, sizeof(ctx->error), "Could not write empty scene sprite-mode instruction");
            return 0;
        }

        GbsJsonValueType fade_type =
            gbs_json_document_value_type(&document, "/autoFadeSpeed");
        if (fade_type == GBS_JSON_NULL) {
            ctx->current_scene_auto_fade = 0;
        } else if (fade_type == GBS_JSON_NUMBER) {
            double speed = 1.0;
            if (!gbs_json_document_read_number(&document, "/autoFadeSpeed", &speed) ||
                floor(speed) != speed || speed < 0 || speed > 6) {
                gbs_json_document_close(&document);
                snprintf(ctx->error, sizeof(ctx->error), "Scene automatic fade speed is invalid");
                return 0;
            }
            ctx->current_scene_auto_fade_speed = (int)speed;
        }
        gbs_json_document_close(&document);
        if (!output_script(ctx)) return 0;
    }
    return 1;
}



static int discover_script_value_variables(ScContext *ctx,
                                           const GbsJsonDocument *document,
                                           const char *pointer,
                                           unsigned depth) {
    if (depth > 24u) {
        snprintf(ctx->error, sizeof(ctx->error),
                 "ScriptValue reference scan exceeds the native nesting limit");
        return 0;
    }
    if (gbs_json_document_value_type(document, pointer) != GBS_JSON_OBJECT)
        return 1;

    char type_path[GBS_SCRIPT_MAX_PATH], value_path[GBS_SCRIPT_MAX_PATH];
    char type[32] = "";
    if (!append_pointer(type_path, sizeof(type_path), pointer, "type") ||
        !gbs_json_document_read_string(document, type_path, type, sizeof(type)))
        return 1;

    if (strcmp(type, "variable") == 0) {
        char id[GBS_MODEL_TEXT_CAP] = "", symbol[SC_TEXT_CAP] = "";
        if (!append_pointer(value_path, sizeof(value_path), pointer, "value") ||
            !gbs_json_document_read_string(document, value_path, id, sizeof(id)))
            return 1;
        return resolve_variable(ctx, id, symbol, sizeof(symbol));
    }

    if (strcmp(type, "not") == 0 || strcmp(type, "rnd") == 0 ||
        strcmp(type, "isqrt") == 0 || strcmp(type, "abs") == 0 ||
        strcmp(type, "neg") == 0 || strcmp(type, "bNOT") == 0) {
        char value[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(value, sizeof(value), pointer, "value")) return 1;
        return discover_script_value_variables(ctx, document, value, depth + 1u);
    }
    if (strcmp(type, "add") == 0 || strcmp(type, "sub") == 0 ||
        strcmp(type, "mul") == 0 || strcmp(type, "div") == 0 ||
        strcmp(type, "mod") == 0 || strcmp(type, "eq") == 0 ||
        strcmp(type, "ne") == 0 || strcmp(type, "lt") == 0 ||
        strcmp(type, "gt") == 0 || strcmp(type, "lte") == 0 ||
        strcmp(type, "gte") == 0 || strcmp(type, "min") == 0 ||
        strcmp(type, "max") == 0 || strcmp(type, "and") == 0 ||
        strcmp(type, "or") == 0 || strcmp(type, "atan2") == 0 ||
        strcmp(type, "shl") == 0 || strcmp(type, "shr") == 0 ||
        strcmp(type, "bAND") == 0 || strcmp(type, "bOR") == 0 ||
        strcmp(type, "bXOR") == 0) {
        char left[GBS_SCRIPT_MAX_PATH], right[GBS_SCRIPT_MAX_PATH];
        if (!append_pointer(left, sizeof(left), pointer, "valueA") ||
            !append_pointer(right, sizeof(right), pointer, "valueB")) return 1;
        if (!discover_script_value_variables(ctx, document, left, depth + 1u) ||
            !discover_script_value_variables(ctx, document, right, depth + 1u)) return 0;
    }
    return 1;
}

static int variable_discovery_bridge(const GbsScriptSource *source,
                                     const GbsScriptEvent *event,
                                     void *context) {
    ScContext *ctx = (ScContext *)context;
    if (event->commented || strcmp(source->owner_type, "customEvent") == 0)
        return 1;

    char id[GBS_MODEL_TEXT_CAP] = "";
    char symbol[SC_TEXT_CAP] = "";
    if (strcmp(event->command, "EVENT_RESET_VARIABLES") == 0)
        return reserve_all_global_variables(ctx);

    if (strcmp(event->command, "EVENT_LOOP_WHILE") == 0) {
        char condition_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(condition_pointer, sizeof(condition_pointer), event, "condition"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                condition_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_SET_VALUE") == 0) {
        if (!read_argument_string(event, "variable", id, sizeof(id)))
            return 1;
        if (!resolve_variable(ctx, id, symbol, sizeof(symbol))) return 0;

        char value_pointer[GBS_SCRIPT_MAX_PATH];
        if (!args_pointer(value_pointer, sizeof(value_pointer), event, "value"))
            return 1;
        return discover_script_value_variables(ctx, event->document,
                                                value_pointer, 0u);
    }

    if (strcmp(event->command, "EVENT_IF_VALUE_COMPARE") == 0) {
        char left_id[GBS_MODEL_TEXT_CAP] = "", right_id[GBS_MODEL_TEXT_CAP] = "";
        char left[SC_TEXT_CAP] = "", right[SC_TEXT_CAP] = "";
        if (!read_argument_string(event, "vectorX", left_id, sizeof(left_id)) ||
            !read_argument_string(event, "vectorY", right_id, sizeof(right_id))) return 1;
        return resolve_variable(ctx, left_id, left, sizeof(left)) &&
               resolve_variable(ctx, right_id, right, sizeof(right));
    }

    if (strcmp(event->command, "EVENT_INC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_DEC_VALUE") == 0 ||
        strcmp(event->command, "EVENT_SET_TRUE") == 0 ||
        strcmp(event->command, "EVENT_SET_FALSE") == 0 ||
        strcmp(event->command, "EVENT_IF_TRUE") == 0 ||
        strcmp(event->command, "EVENT_IF_FALSE") == 0 ||
        strcmp(event->command, "EVENT_IF_VALUE") == 0 ||
        strcmp(event->command, "EVENT_ADD_FLAGS") == 0 ||
        strcmp(event->command, "EVENT_CLEAR_FLAGS") == 0 ||
        strcmp(event->command, "EVENT_SET_FLAGS") == 0) {
        if (read_argument_string(event, "variable", id, sizeof(id)))
            return resolve_variable(ctx, id, symbol, sizeof(symbol));
        return 1;
    }

    (void)source;
    return 1;
}

static int script_event_bridge(const GbsScriptSource *source,
                               const GbsScriptEvent *event,
                               void *context) {
    ScContext *ctx = (ScContext *)context;
    char source_key[SC_PATH_CAP];
    int is_scene_init = strcmp(source->owner_type, "scene") == 0 &&
                        strcmp(source->script_key, "script") == 0;
    int is_actor_start = strcmp(source->owner_type, "actor") == 0 &&
                         strcmp(source->script_key, "startScript") == 0;
    int key_length = is_scene_init || is_actor_start
        ? snprintf(source_key, sizeof(source_key), "%s|scene_init", source->resource_path)
        : snprintf(source_key, sizeof(source_key), "%s|%s|%s|%s",
                   source->resource_path, source->pointer,
                   source->owner_type, source->script_key);
    if (key_length < 0 || (size_t)key_length >= sizeof(source_key)) {
        snprintf(ctx->error, sizeof(ctx->error), "Script source key is too long");
        return 0;
    }

    if (!ctx->current_open || strcmp(ctx->current_key, source_key) != 0) {
        if (!finish_conditionals(ctx)) return 0;
        if (!output_script(ctx)) return 0;
        char symbol[SC_TEXT_CAP] = "";
        int lock_script = 0, skip_script = 0;
        if (!make_script_symbol(source, event, symbol, sizeof(symbol),
                                &lock_script, &skip_script,
                                ctx->error, sizeof(ctx->error))) return 0;
        if (skip_script) return 1;
        snprintf(ctx->current_key, sizeof(ctx->current_key), "%s", source_key);
        snprintf(ctx->current_symbol, sizeof(ctx->current_symbol), "%s", symbol);
        ctx->current_open = 1;
        ctx->current_lock = lock_script;
        ctx->next_sfx_index = 0;
        ctx->sound_dependency_count = 0;
        ctx->has_wait_local = 0;
        ctx->has_random_local = 0;
        ctx->has_wait_call = 0;
        ctx->has_fade_dependency = 0;
        ctx->current_scene_auto_fade = 0;
        ctx->current_scene_auto_fade_speed = 1;
        ctx->current_scene_manual_fade = 0;

        if (is_scene_init || is_actor_start) {
            char mode[16] = "";
            if (!gbs_json_document_read_string(event->document, "/spriteMode",
                                               mode, sizeof(mode)))
                snprintf(mode, sizeof(mode), "%s", ctx->default_sprite_mode[0]
                         ? ctx->default_sprite_mode : "8x16");
            if (strcmp(mode, "8x8") != 0 && strcmp(mode, "8x16") != 0) {
                snprintf(ctx->error, sizeof(ctx->error), "Scene has an unsupported sprite mode");
                return 0;
            }
            if (!buffer_append(&ctx->body, "        VM_SET_SPRITE_MODE .MODE_%s\n", mode)) {
                snprintf(ctx->error, sizeof(ctx->error), "Could not prepend scene sprite mode");
                return 0;
            }

            GbsJsonValueType fade_type =
                gbs_json_document_value_type(event->document, "/autoFadeSpeed");
            if (fade_type == GBS_JSON_NULL) {
                ctx->current_scene_auto_fade = 0;
            } else if (fade_type == GBS_JSON_NUMBER) {
                double fade = 1.0;
                if (!gbs_json_document_read_number(event->document, "/autoFadeSpeed", &fade) ||
                    floor(fade) != fade || fade < 0 || fade > 6) {
                    snprintf(ctx->error, sizeof(ctx->error), "Scene automatic fade speed is invalid");
                    return 0;
                }
                ctx->current_scene_auto_fade = 1;
                ctx->current_scene_auto_fade_speed = (int)fade;
            } else {
                /* GB Studio's default is 1 when older resources omit this field. */
                ctx->current_scene_auto_fade = 1;
                ctx->current_scene_auto_fade_speed = 1;
            }
        }
    }

    if (!prepare_conditional_child(ctx, event)) {
        snprintf(ctx->error, sizeof(ctx->error), "Could not close GB Studio conditional branch");
        return 0;
    }

    if (!event->commented && strcmp(event->command, "EVENT_FADE_IN") == 0 &&
        (is_scene_init || ctx->current_scene_auto_fade))
        ctx->current_scene_manual_fade = 1;

    if (!compile_event(ctx, event)) {
        char detail[sizeof(ctx->error)];
        snprintf(detail, sizeof(detail), "%s",
                 ctx->error[0] ? ctx->error : "Unknown GBVM event compilation error");
        snprintf(ctx->error, sizeof(ctx->error),
                 "%s: %s '%s' (owner '%s', resource %s, field %s, event #%lu)",
                 detail, source->owner_type, source->owner_name,
                 source->owner_id, source->script_key, event->command,
                 (unsigned long)event->ordinal);
        return 0;
    }
    return 1;
}

int gbs_compile_project_scripts(const char *project_root,
                                const char *build_root,
                                GbsNativeCompileReport *report,
                                char *error, size_t error_capacity) {
    if (!project_root || !project_root[0] || !build_root || !build_root[0] || !report) {
        set_error(error, error_capacity, "Missing project or generated build path");
        return 0;
    }
    report->scripts_total = report->scripts_compiled = report->scripts_failed = 0;
    if (error && error_capacity) error[0] = '\0';

    GbsProject *project = (GbsProject *)malloc(sizeof(*project));
    if (!project) {
        set_error(error, error_capacity, "Not enough memory for project script compilation");
        return 0;
    }
    if (!gbs_project_open(project_root, project) || project->truncated) {
        free(project);
        set_error(error, error_capacity, "Could not open the complete GB Studio project resource index");
        return 0;
    }

    ScContext context;
    memset(&context, 0, sizeof(context));
    context.project = project;
    snprintf(context.default_sprite_mode, sizeof(context.default_sprite_mode), "8x16");
    char settings_path[SC_PATH_CAP];
    if (snprintf(settings_path, sizeof(settings_path), "%s/project/settings.gbsres",
                 project_root) < (int)sizeof(settings_path)) {
        (void)gbs_json_read_string(settings_path, "spriteMode",
                                   context.default_sprite_mode,
                                   sizeof(context.default_sprite_mode));
    }
    int root_len = snprintf(context.build_root, sizeof(context.build_root), "%s", build_root);
    if (root_len < 0 || (size_t)root_len >= sizeof(context.build_root)) {
        free(project);
        set_error(error, error_capacity, "Generated build root is too long");
        return 0;
    }

    if (!load_project_variables(project, &context)) {
        set_error(error, error_capacity, context.error);
        free(context.variables);
        free(context.constants);
        free(project);
        return 0;
    }

    GbsProjectScriptWalkStats variable_stats;
    if (!gbs_project_script_walk_asset_order(
            project, variable_discovery_bridge, &context, &variable_stats) ||
        variable_stats.truncated || variable_stats.invalid_event_count ||
        variable_stats.malformed_field_count) {
        set_error(error, error_capacity,
                  context.error[0] ? context.error :
                  "Could not resolve the project's global variable references in desktop order");
        free(context.variables);
        free(context.constants);
        free(project);
        return 0;
    }

    GbsProjectScriptWalkStats stats;
    int walk_ok = gbs_project_script_walk(project, script_event_bridge, &context, &stats);
    if (walk_ok && !finish_conditionals(&context)) {
        snprintf(context.error, sizeof(context.error), "Could not finish nested GB Studio conditional branches");
        walk_ok = 0;
    }
    int output_ok = walk_ok && output_script(&context);
    int scene_init_ok = output_ok && compile_empty_scene_initializers(project, &context);
    int globals_ok = scene_init_ok && write_global_tables(&context);
    report->scripts_total = stats.script_count;
    report->scripts_compiled = context.compiled_count;
    if (!walk_ok || !output_ok || !scene_init_ok || !globals_ok || stats.truncated || stats.invalid_event_count ||
        stats.malformed_field_count || stats.unresolved_custom_event_count) {
        report->scripts_failed = 1;
        set_error(error, error_capacity,
                  context.error[0] ? context.error :
                  "Project scripts are malformed, truncated, or contain unresolved custom events");
        free(context.body.data);
        free(context.emitted_symbols);
        free(context.variables);
        free(context.constants);
        free(project);
        return 0;
    }

    free(context.body.data);
    free(context.emitted_symbols);
    free(context.variables);
    free(context.constants);
    free(project);
    set_error(error, error_capacity, "");
    return 1;
}

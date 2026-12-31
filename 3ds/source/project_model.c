#include "project_model.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define JSON_MAX_BYTES (2u * 1024u * 1024u)
#define JSON_MAX_TOKENS 32768
#define JSON_MAX_DEPTH 48
#define MODEL_MAX_PATH 768

typedef enum { JT_OBJECT, JT_ARRAY, JT_STRING, JT_PRIMITIVE } JsonKind;
typedef struct {
    JsonKind kind;
    size_t start, end, next;
    int parent;
} JsonToken;
typedef struct {
    const char *source;
    size_t length, position, count;
    JsonToken *tokens;
    size_t capacity;
    int failed;
} JsonParser;

static void skip_space(JsonParser *p) {
    while (p->position < p->length &&
           (p->source[p->position] == ' ' || p->source[p->position] == '\n' ||
            p->source[p->position] == '\r' || p->source[p->position] == '\t'))
        p->position++;
}
static int add_token(JsonParser *p, JsonKind kind, size_t start, int parent) {
    if (p->count >= JSON_MAX_TOKENS) { p->failed = 1; return -1; }
    if (p->count == p->capacity) {
        size_t capacity = p->capacity ? p->capacity * 2 : 128;
        if (capacity > JSON_MAX_TOKENS) capacity = JSON_MAX_TOKENS;
        JsonToken *tokens = realloc(p->tokens, capacity * sizeof(JsonToken));
        if (!tokens) { p->failed = 1; return -1; }
        p->tokens = tokens;
        p->capacity = capacity;
    }
    size_t n = p->count++;
    p->tokens[n].kind = kind;
    p->tokens[n].start = start;
    p->tokens[n].end = start;
    p->tokens[n].next = n + 1;
    p->tokens[n].parent = parent;
    return (int)n;
}
static int parse_value(JsonParser *p, int parent, unsigned depth);
static int parse_string(JsonParser *p, int parent) {
    if (p->source[p->position] != '"') return -1;
    size_t start = ++p->position;
    int token = add_token(p, JT_STRING, start, parent);
    if (token < 0) return -1;
    while (p->position < p->length) {
        char c = p->source[p->position++];
        if (c == '"') {
            p->tokens[token].end = p->position - 1;
            p->tokens[token].next = p->count;
            return token;
        }
        if ((unsigned char)c < 0x20) { p->failed = 1; return -1; }
        if (c == '\\') {
            if (p->position >= p->length) { p->failed = 1; return -1; }
            char e = p->source[p->position++];
            if (e == 'u') {
                for (int i = 0; i < 4; i++) {
                    if (p->position >= p->length ||
                        !isxdigit((unsigned char)p->source[p->position++])) {
                        p->failed = 1; return -1;
                    }
                }
            } else if (!strchr("\"\\/bfnrt", e)) {
                p->failed = 1; return -1;
            }
        }
    }
    p->failed = 1;
    return -1;
}
static int parse_value(JsonParser *p, int parent, unsigned depth) {
    if (depth > JSON_MAX_DEPTH || p->position >= p->length) {
        p->failed = 1; return -1;
    }
    skip_space(p);
    if (p->position >= p->length) { p->failed = 1; return -1; }
    char c = p->source[p->position];
    if (c == '"') return parse_string(p, parent);
    if (c == '{' || c == '[') {
        JsonKind kind = c == '{' ? JT_OBJECT : JT_ARRAY;
        int token = add_token(p, kind, p->position++, parent);
        if (token < 0) return -1;
        skip_space(p);
        char close = c == '{' ? '}' : ']';
        if (p->position < p->length && p->source[p->position] == close) {
            p->position++;
        } else {
            for (;;) {
                skip_space(p);
                if (kind == JT_OBJECT) {
                    if (p->position >= p->length || p->source[p->position] != '"') {
                        p->failed = 1; return -1;
                    }
                    if (parse_string(p, token) < 0) return -1;
                    skip_space(p);
                    if (p->position >= p->length || p->source[p->position++] != ':') {
                        p->failed = 1; return -1;
                    }
                }
                if (parse_value(p, token, depth + 1) < 0) return -1;
                skip_space(p);
                if (p->position >= p->length) { p->failed = 1; return -1; }
                char separator = p->source[p->position++];
                if (separator == close) break;
                if (separator != ',') { p->failed = 1; return -1; }
            }
        }
        p->tokens[token].end = p->position;
        p->tokens[token].next = p->count;
        return token;
    }
    size_t start = p->position;
    if (c == 't' || c == 'f' || c == 'n') {
        const char *literal = c == 't' ? "true" : (c == 'f' ? "false" : "null");
        size_t literal_length = strlen(literal);
        if (literal_length > p->length - p->position ||
            memcmp(p->source + p->position, literal, literal_length) != 0) {
            p->failed = 1; return -1;
        }
        p->position += literal_length;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        if (c == '-') {
            p->position++;
            if (p->position >= p->length) { p->failed = 1; return -1; }
            c = p->source[p->position];
        }
        if (c == '0') {
            p->position++;
            if (p->position < p->length &&
                p->source[p->position] >= '0' && p->source[p->position] <= '9') {
                p->failed = 1; return -1;
            }
        } else if (c >= '1' && c <= '9') {
            do { p->position++; }
            while (p->position < p->length &&
                   p->source[p->position] >= '0' && p->source[p->position] <= '9');
        } else { p->failed = 1; return -1; }
        if (p->position < p->length && p->source[p->position] == '.') {
            p->position++;
            size_t fraction = p->position;
            while (p->position < p->length &&
                   p->source[p->position] >= '0' && p->source[p->position] <= '9')
                p->position++;
            if (p->position == fraction) { p->failed = 1; return -1; }
        }
        if (p->position < p->length &&
            (p->source[p->position] == 'e' || p->source[p->position] == 'E')) {
            p->position++;
            if (p->position < p->length &&
                (p->source[p->position] == '+' || p->source[p->position] == '-'))
                p->position++;
            size_t exponent = p->position;
            while (p->position < p->length &&
                   p->source[p->position] >= '0' && p->source[p->position] <= '9')
                p->position++;
            if (p->position == exponent) { p->failed = 1; return -1; }
        }
    } else { p->failed = 1; return -1; }
    if (p->position < p->length) {
        c = p->source[p->position];
        if (c != ',' && c != ']' && c != '}' && c != ' ' &&
            c != '\n' && c != '\r' && c != '\t') {
            p->failed = 1; return -1;
        }
    }
    int token = add_token(p, JT_PRIMITIVE, start, parent);
    if (token < 0) return -1;
    p->tokens[token].end = p->position;
    p->tokens[token].next = p->count;
    return token;
}
static int parse_json(const char *json, size_t length, JsonToken **out,
                      size_t *token_count) {
    JsonParser p;
    memset(&p, 0, sizeof(p));
    p.source = json; p.length = length;
    p.tokens = NULL;
    p.capacity = 0;
    skip_space(&p);
    int root = parse_value(&p, -1, 0);
    skip_space(&p);
    if (root != 0 || p.failed || p.position != p.length) {
        free(p.tokens); return 0;
    }
    *out = p.tokens; *token_count = p.count;
    return 1;
}
static int token_equal(const char *json, const JsonToken *t, const char *s) {
    size_t n = strlen(s);
    return t->kind == JT_STRING && t->end - t->start == n &&
           memcmp(json + t->start, s, n) == 0;
}
static int object_get(const char *json, const JsonToken *tokens,
                      size_t count, int object, const char *key) {
    if (object < 0 || (size_t)object >= count ||
        tokens[object].kind != JT_OBJECT) return -1;
    size_t i = (size_t)object + 1;
    while (i < tokens[object].next) {
        int k = (int)i;
        if (tokens[k].parent != object || tokens[k].kind != JT_STRING) return -1;
        int v = k + 1;
        if ((size_t)v >= count || tokens[v].parent != object) return -1;
        if (token_equal(json, &tokens[k], key)) return v;
        i = tokens[v].next;
    }
    return -1;
}
static unsigned read_hex4(const char *s) {
    unsigned value = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)s[i];
        value <<= 4;
        if (c >= '0' && c <= '9') value |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') value |= (unsigned)(c - 'a' + 10);
        else value |= (unsigned)(c - 'A' + 10);
    }
    return value;
}
static size_t encode_utf8(unsigned cp, char *out) {
    if (cp <= 0x7f) { out[0] = (char)cp; return 1; }
    if (cp <= 0x7ff) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp <= 0xffff) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}
static void token_string(const char *json, const JsonToken *t,
                         char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!t || t->kind != JT_STRING) return;
    size_t w = 0;
    for (size_t i = t->start; i < t->end;) {
        unsigned cp;
        char c = json[i++];
        if (c != '\\') {
            cp = (unsigned char)c;
        } else {
            if (i >= t->end) break;
            char e = json[i++];
            switch (e) {
                case '"': case '\\': case '/': cp = (unsigned char)e; break;
                case 'b': cp = '\b'; break;
                case 'f': cp = '\f'; break;
                case 'n': cp = '\n'; break;
                case 'r': cp = '\r'; break;
                case 't': cp = '\t'; break;
                case 'u': {
                    if (t->end - i < 4) { cp = 0xfffd; break; }
                    cp = read_hex4(json + i);
                    i += 4;
                    if (cp >= 0xd800 && cp <= 0xdbff && t->end - i >= 6 &&
                        json[i] == '\\' && json[i + 1] == 'u') {
                        unsigned low = read_hex4(json + i + 2);
                        if (low >= 0xdc00 && low <= 0xdfff) {
                            cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                            i += 6;
                        } else cp = 0xfffd;
                    } else if (cp >= 0xd800 && cp <= 0xdfff) cp = 0xfffd;
                    break;
                }
                default: cp = (unsigned char)e; break;
            }
        }
        char encoded[4];
        size_t bytes = encode_utf8(cp, encoded);
        if (w + bytes >= cap) break;
        memcpy(out + w, encoded, bytes);
        w += bytes;
    }
    out[w] = '\0';
}
static void read_field(const char *json, const JsonToken *tokens, size_t count,
                       int root, const char *key, char *out, size_t cap) {
    int value = object_get(json, tokens, count, root, key);
    if (value >= 0) token_string(json, &tokens[value], out, cap);
}
static int parse_resource_file(const char *path, GbsResource *resource) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long length = ftell(f);
    if (length < 2 || (unsigned long)length > JSON_MAX_BYTES ||
        fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    char *json = malloc((size_t)length + 1);
    if (!json) { fclose(f); return 0; }
    size_t bytes = fread(json, 1, (size_t)length, f);
    int ok = bytes == (size_t)length && !ferror(f);
    fclose(f);
    if (!ok) { free(json); return 0; }
    json[bytes] = '\0';
    JsonToken *tokens = NULL; size_t count = 0;
    ok = parse_json(json, bytes, &tokens, &count);
    if (ok && tokens[0].kind == JT_OBJECT) {
        read_field(json,tokens,count,0,"_resourceType",resource->type,sizeof(resource->type));
        read_field(json,tokens,count,0,"id",resource->id,sizeof(resource->id));
        read_field(json,tokens,count,0,"name",resource->name,sizeof(resource->name));
        read_field(json,tokens,count,0,"filename",resource->filename,sizeof(resource->filename));
    } else ok = 0;
    free(tokens); free(json);
    if (ok) {
        snprintf(resource->path, sizeof(resource->path), "%s", path);
        resource->file_size = (unsigned long)length;
        resource->valid_json = 1;
    }
    return ok;
}
static int has_suffix(const char *name, const char *suffix) {
    size_t a = strlen(name), b = strlen(suffix);
    return a >= b && strcasecmp(name + a - b, suffix) == 0;
}
static void scan_resources(const char *path, GbsProject *project, unsigned depth) {
    if (depth > 12 || project->resource_count >= GBS_MODEL_MAX_RESOURCES) {
        project->truncated = 1; return;
    }
    DIR *dir = opendir(path);
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char child[MODEL_MAX_PATH];
        int n = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(child)) continue;
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scan_resources(child, project, depth + 1);
        } else if (S_ISREG(st.st_mode) && has_suffix(entry->d_name, ".gbsres")) {
            GbsResource item;
            memset(&item, 0, sizeof(item));
            if (parse_resource_file(child, &item)) {
                project->resources[project->resource_count++] = item;
            } else project->invalid_resource_count++;
            if (project->resource_count >= GBS_MODEL_MAX_RESOURCES) {
                project->truncated = 1; break;
            }
        }
    }
    closedir(dir);
}
int gbs_project_open(const char *root, GbsProject *project) {
    if (!root || !project) return 0;
    memset(project, 0, sizeof(*project));
    snprintf(project->root, sizeof(project->root), "%s", root);
    char path[MODEL_MAX_PATH];
    if (snprintf(path, sizeof(path), "%s/project.gbsproj", root) >= (int)sizeof(path))
        return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *json = malloc(JSON_MAX_BYTES + 1);
    if (!json) { fclose(f); return 0; }
    size_t bytes = fread(json, 1, JSON_MAX_BYTES, f);
    int io_ok = !ferror(f) && feof(f);
    fclose(f);
    JsonToken *tokens = NULL; size_t count = 0;
    if (io_ok && parse_json(json, bytes, &tokens, &count) &&
        tokens[0].kind == JT_OBJECT) {
        read_field(json,tokens,count,0,"name",project->name,sizeof(project->name));
        read_field(json,tokens,count,0,"author",project->author,sizeof(project->author));
        read_field(json,tokens,count,0,"_version",project->version,sizeof(project->version));
        project->metadata_valid = project->name[0] != '\0';
    }
    free(tokens); free(json);
    if (!project->metadata_valid) return 0;
    char project_dir[MODEL_MAX_PATH], assets_dir[MODEL_MAX_PATH];
    snprintf(project_dir, sizeof(project_dir), "%s/project", root);
    snprintf(assets_dir, sizeof(assets_dir), "%s/assets", root);
    scan_resources(project_dir, project, 0);
    scan_resources(assets_dir, project, 0);
    return 1;
}
const GbsResource *gbs_project_resource(const GbsProject *p, size_t i) {
    return p && i < p->resource_count ? &p->resources[i] : NULL;
}
size_t gbs_project_count_type(const GbsProject *p, const char *type) {
    size_t n = 0;
    if (!p || !type) return 0;
    for (size_t i=0;i<p->resource_count;i++)
        if (strcmp(p->resources[i].type,type)==0) n++;
    return n;
}
const GbsResource *gbs_project_find_id(const GbsProject *p, const char *id) {
    if (!p || !id || !*id) return NULL;
    for (size_t i=0;i<p->resource_count;i++)
        if (strcmp(p->resources[i].id,id)==0) return &p->resources[i];
    return NULL;
}

static int read_json_document(const char *path, char **json, size_t *length,
                              JsonToken **tokens, size_t *count) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long n = ftell(f);
    if (n < 2 || (unsigned long)n > JSON_MAX_BYTES ||
        fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    char *data = malloc((size_t)n + 1);
    if (!data) { fclose(f); return 0; }
    size_t got = fread(data, 1, (size_t)n, f);
    int ok = got == (size_t)n && !ferror(f);
    fclose(f);
    if (!ok || !parse_json(data, got, tokens, count)) {
        free(data); return 0;
    }
    data[got] = '\0';
    *json = data; *length = got;
    return 1;
}
int gbs_json_read_string(const char *path, const char *key,
                         char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int value = object_get(json, tokens, count, 0, key);
    int ok = value >= 0 && tokens[value].kind == JT_STRING;
    if (ok) token_string(json, &tokens[value], out, capacity);
    free(tokens); free(json);
    return ok;
}
int gbs_json_read_integer(const char *path, const char *key, int *out) {
    if (!out) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int value = object_get(json, tokens, count, 0, key);
    int ok = value >= 0 && tokens[value].kind == JT_PRIMITIVE;
    if (ok) {
        char number[32]; size_t n = tokens[value].end - tokens[value].start;
        if (n == 0 || n >= sizeof(number)) ok = 0;
        else {
            memcpy(number, json + tokens[value].start, n); number[n] = '\0';
            char *end = NULL; long parsed = strtol(number, &end, 10);
            if (!end || *end || parsed < -2147483647L-1 || parsed > 2147483647L)
                ok = 0;
            else *out = (int)parsed;
        }
    }
    free(tokens); free(json);
    return ok;
}
static int write_json_field(const char *path, const char *key,
                            const char *encoded_value) {
    if (!path || !key || !*key || !encoded_value) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    if (tokens[0].kind != JT_OBJECT) { free(tokens); free(json); return 0; }
    int value = object_get(json, tokens, count, 0, key);
    size_t replace_start, replace_end;
    if (value >= 0) {
        replace_start = tokens[value].start;
        replace_end = tokens[value].end;
        if (tokens[value].kind == JT_STRING) {
            replace_start--;
            replace_end++;
        }
    } else {
        replace_start = tokens[0].end - 1;
        replace_end = replace_start;
    }
    size_t encoded_len = strlen(encoded_value);
    size_t key_len = strlen(key);
    size_t insert_extra = value < 0 ? key_len + 4 : 0;
    size_t new_length = replace_start + encoded_len + insert_extra +
                        (length - replace_end);
    if (new_length > JSON_MAX_BYTES + 1024) {
        free(tokens); free(json); return 0;
    }
    char *output = malloc(new_length + 1);
    if (!output) { free(tokens); free(json); return 0; }
    memcpy(output, json, replace_start);
    size_t at = replace_start;
    if (value < 0) {
        int has_members = tokens[0].next > 1;
        if (has_members) output[at++] = ',';
        output[at++] = '"';
        memcpy(output + at, key, key_len); at += key_len;
        output[at++] = '"'; output[at++] = ':';
    }
    memcpy(output + at, encoded_value, encoded_len); at += encoded_len;
    memcpy(output + at, json + replace_end, length - replace_end);
    at += length - replace_end;
    output[at] = '\0';
    free(tokens); free(json);
    char temporary[GBS_MODEL_PATH_CAP + 16];
    if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >= (int)sizeof(temporary)) {
        free(output); return 0;
    }
    FILE *f = fopen(temporary, "wb");
    if (!f) { free(output); return 0; }
    int ok = fwrite(output, 1, at, f) == at;
    if (fclose(f) != 0) ok = 0;
    if (ok) ok = rename(temporary, path) == 0;
    if (!ok) remove(temporary);
    free(output);
    return ok;
}
int gbs_json_write_string(const char *path, const char *key, const char *value) {
    if (!value) return 0;
    size_t n = strlen(value);
    if (n > JSON_MAX_BYTES / 2) return 0;
    char *encoded = malloc(n * 6 + 3);
    if (!encoded) return 0;
    size_t at = 0; encoded[at++] = '"';
    for (size_t i=0;i<n;i++) {
        unsigned char c=(unsigned char)value[i];
        if (c=='"' || c=='\\') { encoded[at++]='\\'; encoded[at++]=(char)c; }
        else if (c=='\n') { encoded[at++]='\\'; encoded[at++]='n'; }
        else if (c=='\r') { encoded[at++]='\\'; encoded[at++]='r'; }
        else if (c=='\t') { encoded[at++]='\\'; encoded[at++]='t'; }
        else if (c<0x20) { free(encoded); return 0; }
        else encoded[at++]=(char)c;
    }
    encoded[at++]='"'; encoded[at]='\0';
    int ok=write_json_field(path,key,encoded);
    free(encoded); return ok;
}
int gbs_json_write_integer(const char *path, const char *key, int value) {
    char number[32];
    snprintf(number,sizeof(number),"%d",value);
    return write_json_field(path,key,number);
}


static int array_get(const JsonToken *tokens, size_t count, int array, size_t index) {
    if (array < 0 || (size_t)array >= count || tokens[array].kind != JT_ARRAY)
        return -1;
    size_t i = (size_t)array + 1;
    while (i < tokens[array].next) {
        if (tokens[i].parent != array) return -1;
        if (index == 0) return (int)i;
        index--;
        i = tokens[i].next;
    }
    return -1;
}
static int decode_pointer_segment(const char *start, size_t length,
                                  char *out, size_t capacity) {
    size_t w = 0;
    if (!capacity) return 0;
    for (size_t i = 0; i < length; i++) {
        char c = start[i];
        if (c == '~') {
            if (++i >= length) return 0;
            if (start[i] == '0') c = '~';
            else if (start[i] == '1') c = '/';
            else return 0;
        }
        if (w + 1 >= capacity) return 0;
        out[w++] = c;
    }
    out[w] = '\0';
    return 1;
}
static int pointer_array_index(const char *segment, size_t *index) {
    if (!segment || !*segment || (segment[0] == '0' && segment[1] != '\0'))
        return 0;
    size_t value = 0;
    for (size_t i = 0; segment[i]; i++) {
        if (segment[i] < '0' || segment[i] > '9') return 0;
        unsigned digit = (unsigned)(segment[i] - '0');
        if (value > (SIZE_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    *index = value;
    return 1;
}
static int resolve_pointer(const char *json, const JsonToken *tokens,
                           size_t count, const char *pointer) {
    if (!json || !tokens || !count || !pointer) return -1;
    if (!*pointer) return 0;
    if (*pointer != '/') return -1;
    int current = 0;
    const char *segment = pointer + 1;
    for (;;) {
        const char *slash = strchr(segment, '/');
        size_t length = slash ? (size_t)(slash - segment) : strlen(segment);
        char key[256];
        if (!decode_pointer_segment(segment, length, key, sizeof(key))) return -1;
        if (tokens[current].kind == JT_OBJECT) {
            current = object_get(json, tokens, count, current, key);
        } else if (tokens[current].kind == JT_ARRAY) {
            size_t index;
            if (!pointer_array_index(key, &index)) return -1;
            current = array_get(tokens, count, current, index);
        } else return -1;
        if (current < 0) return -1;
        if (!slash) return current;
        segment = slash + 1;
    }
}
static int token_integer(const char *json, const JsonToken *token, int *out) {
    if (!json || !token || !out || token->kind != JT_PRIMITIVE) return 0;
    char number[32];
    size_t n = token->end - token->start;
    if (!n || n >= sizeof(number)) return 0;
    memcpy(number, json + token->start, n);
    number[n] = '\0';
    char *end = NULL;
    long parsed = strtol(number, &end, 10);
    if (!end || *end || parsed < -2147483647L-1 || parsed > 2147483647L)
        return 0;
    *out = (int)parsed;
    return 1;
}
static int token_number(const char *json, const JsonToken *token, double *out) {
    if (!json || !token || !out || token->kind != JT_PRIMITIVE) return 0;
    char number[64];
    size_t n = token->end - token->start;
    if (!n || n >= sizeof(number)) return 0;
    memcpy(number, json + token->start, n);
    number[n] = '\0';
    char *end = NULL;
    double parsed = strtod(number, &end);
    if (!end || *end || parsed != parsed || parsed < -1000000000.0 ||
        parsed > 1000000000.0) return 0;
    *out = parsed;
    return 1;
}
int gbs_json_read_string_path(const char *path, const char *pointer,
                              char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int value = resolve_pointer(json, tokens, count, pointer);
    int ok = value >= 0 && tokens[value].kind == JT_STRING;
    if (ok) token_string(json, &tokens[value], out, capacity);
    free(tokens); free(json);
    return ok;
}
int gbs_json_read_integer_path(const char *path, const char *pointer, int *out) {
    if (!out) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int value = resolve_pointer(json, tokens, count, pointer);
    int ok = value >= 0 && token_integer(json, &tokens[value], out);
    free(tokens); free(json);
    return ok;
}
int gbs_json_read_boolean_path(const char *path, const char *pointer, int *out) {
    if (!out) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int value = resolve_pointer(json, tokens, count, pointer);
    int ok = value >= 0 && tokens[value].kind == JT_PRIMITIVE;
    if (ok) {
        size_t n = tokens[value].end - tokens[value].start;
        if (n == 4 && memcmp(json + tokens[value].start, "true", 4) == 0) *out = 1;
        else if (n == 5 && memcmp(json + tokens[value].start, "false", 5) == 0) *out = 0;
        else ok = 0;
    }
    free(tokens); free(json);
    return ok;
}
int gbs_json_array_length(const char *path, const char *pointer, size_t *out) {
    if (!out) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int array = resolve_pointer(json, tokens, count, pointer);
    int ok = array >= 0 && tokens[array].kind == JT_ARRAY;
    if (ok) {
        size_t n = 0, i = (size_t)array + 1;
        while (i < tokens[array].next) {
            if (tokens[i].parent != array) { ok = 0; break; }
            n++; i = tokens[i].next;
        }
        if (ok) *out = n;
    }
    free(tokens); free(json);
    return ok;
}
int gbs_json_array_read_string(const char *path, const char *pointer,
                               size_t index, char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int array = resolve_pointer(json, tokens, count, pointer);
    int item = array_get(tokens, count, array, index);
    int ok = item >= 0 && tokens[item].kind == JT_STRING;
    if (ok) token_string(json, &tokens[item], out, capacity);
    free(tokens); free(json);
    return ok;
}
int gbs_json_array_read_integer(const char *path, const char *pointer,
                                size_t index, int *out) {
    if (!out) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int array = resolve_pointer(json, tokens, count, pointer);
    int item = array_get(tokens, count, array, index);
    int ok = item >= 0 && token_integer(json, &tokens[item], out);
    free(tokens); free(json);
    return ok;
}
static int write_json_path(const char *path, const char *pointer,
                           const char *encoded_value) {
    if (!path || !pointer || !*pointer || !encoded_value) return 0;
    char *json = NULL; size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    int value = resolve_pointer(json, tokens, count, pointer);
    if (value < 0) { free(tokens); free(json); return 0; }
    size_t replace_start = tokens[value].start;
    size_t replace_end = tokens[value].end;
    if (tokens[value].kind == JT_STRING) { replace_start--; replace_end++; }
    size_t encoded_len = strlen(encoded_value);
    size_t new_length = replace_start + encoded_len + (length - replace_end);
    if (new_length > JSON_MAX_BYTES + 1024) {
        free(tokens); free(json); return 0;
    }
    char *output = malloc(new_length + 1);
    if (!output) { free(tokens); free(json); return 0; }
    memcpy(output, json, replace_start);
    memcpy(output + replace_start, encoded_value, encoded_len);
    memcpy(output + replace_start + encoded_len, json + replace_end,
           length - replace_end);
    output[new_length] = '\0';
    free(tokens); free(json);
    char temporary[GBS_MODEL_PATH_CAP + 16];
    if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >= (int)sizeof(temporary)) {
        free(output); return 0;
    }
    FILE *f = fopen(temporary, "wb");
    if (!f) { free(output); return 0; }
    int ok = fwrite(output, 1, new_length, f) == new_length;
    if (fclose(f) != 0) ok = 0;
    if (ok) ok = rename(temporary, path) == 0;
    if (!ok) remove(temporary);
    free(output);
    return ok;
}
int gbs_json_write_string_path(const char *path, const char *pointer,
                               const char *value) {
    if (!value) return 0;
    size_t n = strlen(value);
    if (n > JSON_MAX_BYTES / 2) return 0;
    char *encoded = malloc(n * 6 + 3);
    if (!encoded) return 0;
    size_t at = 0; encoded[at++] = '"';
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c == '"' || c == '\\') { encoded[at++] = '\\'; encoded[at++] = (char)c; }
        else if (c == '\n') { encoded[at++] = '\\'; encoded[at++] = 'n'; }
        else if (c == '\r') { encoded[at++] = '\\'; encoded[at++] = 'r'; }
        else if (c == '\t') { encoded[at++] = '\\'; encoded[at++] = 't'; }
        else if (c < 0x20) { free(encoded); return 0; }
        else encoded[at++] = (char)c;
    }
    encoded[at++] = '"'; encoded[at] = '\0';
    int ok = write_json_path(path, pointer, encoded);
    free(encoded);
    return ok;
}
int gbs_json_write_integer_path(const char *path, const char *pointer, int value) {
    char number[32];
    snprintf(number, sizeof(number), "%d", value);
    return write_json_path(path, pointer, number);
}


int gbs_json_document_open(GbsJsonDocument *document, const char *path) {
    if (!document || !path) return 0;
    memset(document, 0, sizeof(*document));
    char *json = NULL;
    size_t length = 0, count = 0;
    JsonToken *tokens = NULL;
    if (!read_json_document(path, &json, &length, &tokens, &count)) return 0;
    document->json_data = json;
    document->token_data = tokens;
    document->json_length = length;
    document->token_count = count;
    return 1;
}
void gbs_json_document_close(GbsJsonDocument *document) {
    if (!document) return;
    free(document->token_data);
    free(document->json_data);
    memset(document, 0, sizeof(*document));
}
static int document_token(const GbsJsonDocument *document, const char *pointer,
                          const char **json, const JsonToken **tokens) {
    if (!document || !document->json_data || !document->token_data ||
        !document->token_count || !pointer) return -1;
    *json = (const char *)document->json_data;
    *tokens = (const JsonToken *)document->token_data;
    return resolve_pointer(*json, *tokens, document->token_count, pointer);
}
GbsJsonValueType gbs_json_document_value_type(const GbsJsonDocument *document,
                                               const char *pointer) {
    const char *json;
    const JsonToken *tokens;
    int value = document_token(document, pointer, &json, &tokens);
    (void)json;
    if (value < 0) return GBS_JSON_INVALID;
    switch (tokens[value].kind) {
        case JT_OBJECT: return GBS_JSON_OBJECT;
        case JT_ARRAY: return GBS_JSON_ARRAY;
        case JT_STRING: return GBS_JSON_STRING;
        case JT_PRIMITIVE: {
            size_t n = tokens[value].end - tokens[value].start;
            const char *raw = json + tokens[value].start;
            if (n == 4 && memcmp(raw, "true", 4) == 0) return GBS_JSON_BOOLEAN;
            if (n == 5 && memcmp(raw, "false", 5) == 0) return GBS_JSON_BOOLEAN;
            if (n == 4 && memcmp(raw, "null", 4) == 0) return GBS_JSON_NULL;
            return GBS_JSON_NUMBER;
        }
    }
    return GBS_JSON_INVALID;
}
int gbs_json_document_read_string(const GbsJsonDocument *document,
                                  const char *pointer, char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    const char *json;
    const JsonToken *tokens;
    int value = document_token(document, pointer, &json, &tokens);
    int ok = value >= 0 && tokens[value].kind == JT_STRING;
    if (ok) token_string(json, &tokens[value], out, capacity);
    return ok;
}
int gbs_json_document_read_integer(const GbsJsonDocument *document,
                                   const char *pointer, int *out) {
    if (!out) return 0;
    const char *json;
    const JsonToken *tokens;
    int value = document_token(document, pointer, &json, &tokens);
    return value >= 0 && token_integer(json, &tokens[value], out);
}
int gbs_json_document_read_number(const GbsJsonDocument *document,
                                  const char *pointer, double *out) {
    if (!out) return 0;
    const char *json;
    const JsonToken *tokens;
    int value = document_token(document, pointer, &json, &tokens);
    return value >= 0 && token_number(json, &tokens[value], out);
}
int gbs_json_document_read_boolean(const GbsJsonDocument *document,
                                   const char *pointer, int *out) {
    if (!out) return 0;
    const char *json;
    const JsonToken *tokens;
    int value = document_token(document, pointer, &json, &tokens);
    if (value < 0 || tokens[value].kind != JT_PRIMITIVE) return 0;
    size_t n = tokens[value].end - tokens[value].start;
    const char *raw = json + tokens[value].start;
    if (n == 4 && memcmp(raw, "true", 4) == 0) *out = 1;
    else if (n == 5 && memcmp(raw, "false", 5) == 0) *out = 0;
    else return 0;
    return 1;
}
int gbs_json_document_array_length(const GbsJsonDocument *document,
                                   const char *pointer, size_t *out) {
    if (!out) return 0;
    const char *json = NULL;
    const JsonToken *tokens = NULL;
    int array = document_token(document, pointer, &json, &tokens);
    (void)json;
    if (array < 0 || tokens[array].kind != JT_ARRAY) return 0;
    size_t n = 0, i = (size_t)array + 1;
    while (i < tokens[array].next) {
        if (tokens[i].parent != array) return 0;
        n++;
        i = tokens[i].next;
    }
    *out = n;
    return 1;
}
int gbs_json_document_array_read_string(const GbsJsonDocument *document,
                                        const char *pointer, size_t index,
                                        char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    const char *json = NULL;
    const JsonToken *tokens = NULL;
    int array = document_token(document, pointer, &json, &tokens);
    int item = array_get(tokens, document ? document->token_count : 0, array, index);
    int ok = item >= 0 && tokens[item].kind == JT_STRING;
    if (ok) token_string(json, &tokens[item], out, capacity);
    return ok;
}
int gbs_json_document_array_read_integer(const GbsJsonDocument *document,
                                         const char *pointer, size_t index,
                                         int *out) {
    if (!out) return 0;
    const char *json = NULL;
    const JsonToken *tokens = NULL;
    int array = document_token(document, pointer, &json, &tokens);
    int item = array_get(tokens, document ? document->token_count : 0, array, index);
    return item >= 0 && token_integer(json, &tokens[item], out);
}
int gbs_json_document_object_length(const GbsJsonDocument *document,
                                    const char *pointer, size_t *out) {
    if (!out) return 0;
    const char *json;
    const JsonToken *tokens;
    int object = document_token(document, pointer, &json, &tokens);
    (void)json;
    if (object < 0 || tokens[object].kind != JT_OBJECT) return 0;
    size_t n = 0, i = (size_t)object + 1;
    while (i < tokens[object].next) {
        int key = (int)i;
        if (tokens[key].parent != object || tokens[key].kind != JT_STRING)
            return 0;
        int value = key + 1;
        if ((size_t)value >= document->token_count || tokens[value].parent != object)
            return 0;
        n++;
        i = tokens[value].next;
    }
    *out = n;
    return 1;
}
int gbs_json_document_object_read_key(const GbsJsonDocument *document,
                                      const char *pointer, size_t index,
                                      char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    const char *json;
    const JsonToken *tokens;
    int object = document_token(document, pointer, &json, &tokens);
    if (object < 0 || tokens[object].kind != JT_OBJECT) return 0;
    size_t i = (size_t)object + 1;
    while (i < tokens[object].next) {
        int key = (int)i;
        if (tokens[key].parent != object || tokens[key].kind != JT_STRING)
            return 0;
        int value = key + 1;
        if ((size_t)value >= document->token_count || tokens[value].parent != object)
            return 0;
        if (index == 0) {
            token_string(json, &tokens[key], out, capacity);
            return 1;
        }
        index--;
        i = tokens[value].next;
    }
    return 0;
}


int gbs_project_validate_unique_resources(const GbsProject *project,
                                          char *error, size_t error_capacity) {
    if (error && error_capacity) error[0] = '\0';
    if (!project) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "Project model is missing");
        return 0;
    }
    if (project->truncated) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "Project resource index is truncated");
        return 0;
    }
    if (project->invalid_resource_count) {
        if (error && error_capacity)
            snprintf(error, error_capacity,
                     "Project contains %lu malformed resource files",
                     (unsigned long)project->invalid_resource_count);
        return 0;
    }

    for (size_t i = 0; i < project->resource_count; i++) {
        const GbsResource *resource = &project->resources[i];
        if (!resource->valid_json || !resource->type[0]) {
            if (error && error_capacity)
                snprintf(error, error_capacity,
                         "Project resource %lu has no valid resource type",
                         (unsigned long)i);
            return 0;
        }
        /* Project-wide singleton data files are not addressable resources. */
        int id_optional =
            strcmp(resource->type, "settings") == 0 ||
            strcmp(resource->type, "variables") == 0 ||
            strcmp(resource->type, "engineFieldValues") == 0;
        if (!resource->id[0] && !id_optional) {
            if (error && error_capacity)
                snprintf(error, error_capacity,
                         "Project resource %lu (%s) is missing its resource ID",
                         (unsigned long)i, resource->type);
            return 0;
        }
        if (!resource->id[0]) continue;
        for (size_t j = 0; j < i; j++) {
            const GbsResource *previous = &project->resources[j];
            if (previous->id[0] && strcmp(resource->id, previous->id) == 0) {
                if (error && error_capacity)
                    snprintf(error, error_capacity,
                             "Duplicate GB Studio resource ID '%s' (%s and %s)",
                             resource->id, previous->type, resource->type);
                return 0;
            }
        }
    }
    return 1;
}

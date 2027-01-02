#include "project_browser.h"
#include "sprite_editor.h"
#include "audio_recorder.h"
#include "project_model.h"
#include "scene_editor.h"
#include "entity_editor.h"
#include "settings_editor.h"

#include <dirent.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define PROJECTS_PATH "sdmc:/3ds/gb-studio/projects"
#define MAX_PROJECTS 64
#define PROJECT_NAME_LENGTH 96
#define PROJECT_PATH_LENGTH 320
#define PROJECTS_PER_PAGE 8

typedef struct {
    char folder[PROJECT_NAME_LENGTH];
    char project_file[PROJECT_PATH_LENGTH];
} ProjectEntry;

static ProjectEntry projects[MAX_PROJECTS];
static int project_count = 0;
static int selected_project = 0;
static const char *browser_message = "A: inspect   X: new project   Y: refresh";

static int compare_projects(const void *left, const void *right) {
    const ProjectEntry *a = (const ProjectEntry *)left;
    const ProjectEntry *b = (const ProjectEntry *)right;
    return strcasecmp(a->folder, b->folder);
}

static int has_suffix(const char *name, const char *suffix) {
    size_t name_length = strlen(name);
    size_t suffix_length = strlen(suffix);
    if (name_length < suffix_length) return 0;
    return strcasecmp(name + name_length - suffix_length, suffix) == 0;
}

static int scan_projects(void) {
    project_count = 0;
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/gb-studio", 0777);
    mkdir(PROJECTS_PATH, 0777);

    DIR *directory = opendir(PROJECTS_PATH);
    if (!directory) return 0;

    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL &&
           project_count < MAX_PROJECTS) {
        if (entry->d_name[0] == '.') continue;

        char folder_path[PROJECT_PATH_LENGTH];
        char project_file[PROJECT_PATH_LENGTH];
        struct stat info;

        snprintf(folder_path, sizeof(folder_path), "%s/%s",
                 PROJECTS_PATH, entry->d_name);
        if (stat(folder_path, &info) != 0 || !S_ISDIR(info.st_mode)) {
            continue;
        }

        snprintf(project_file, sizeof(project_file), "%s/%s.gbsproj",
                 folder_path, entry->d_name);
        if (stat(project_file, &info) != 0 || !S_ISREG(info.st_mode)) {
            continue;
        }

        snprintf(projects[project_count].folder,
                 sizeof(projects[project_count].folder), "%s", entry->d_name);
        snprintf(projects[project_count].project_file,
                 sizeof(projects[project_count].project_file), "%s",
                 project_file);
        project_count++;
    }
    closedir(directory);
    qsort(projects, project_count, sizeof(ProjectEntry), compare_projects);
    if (selected_project >= project_count) {
        selected_project = project_count > 0 ? project_count - 1 : 0;
    }
    return project_count;
}

static void read_json_string(const char *json, const char *key,
                             char *output, size_t output_size) {
    char search[48];
    snprintf(search, sizeof(search), "\"%s\"", key);
    const char *cursor = strstr(json, search);
    if (!cursor) return;
    cursor = strchr(cursor, ':');
    if (!cursor) return;
    cursor++;
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' ||
           *cursor == '\r') cursor++;
    if (*cursor != '"') return;
    cursor++;

    size_t written = 0;
    while (*cursor && *cursor != '"' && written + 1 < output_size) {
        if (*cursor == '\\' && cursor[1]) cursor++;
        output[written++] = *cursor++;
    }
    output[written] = '\0';
}

static int count_files_with_suffix(const char *path, const char *suffix,
                                   int depth) {
    if (depth > 5) return 0;
    DIR *directory = opendir(path);
    if (!directory) return 0;

    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char child_path[PROJECT_PATH_LENGTH];
        struct stat info;
        snprintf(child_path, sizeof(child_path), "%s/%s", path, entry->d_name);
        if (stat(child_path, &info) != 0) continue;
        if (S_ISDIR(info.st_mode)) {
            count += count_files_with_suffix(child_path, suffix, depth + 1);
        } else if (S_ISREG(info.st_mode) &&
                   has_suffix(entry->d_name, suffix)) {
            count++;
        }
    }
    closedir(directory);
    return count;
}

static void inspect_selected_project(PrintConsole *top_console,
                                     PrintConsole *bottom_console) {
    if (project_count == 0) return;

    const ProjectEntry *project = &projects[selected_project];
    char project_path[PROJECT_PATH_LENGTH];
    snprintf(project_path, sizeof(project_path), "%s/%s",
             PROJECTS_PATH, project->folder);
    GbsProject model;
    if (!gbs_project_open(project_path, &model)) {
        browser_message = "Project metadata is invalid or could not be parsed.";
        return;
    }
    size_t sprites = gbs_project_count_type(&model, "sprite");
    size_t backgrounds = gbs_project_count_type(&model, "background");
    size_t scenes = gbs_project_count_type(&model, "scene");
    size_t actors = gbs_project_count_type(&model, "actor");
    size_t triggers = gbs_project_count_type(&model, "trigger");
    size_t scripts = gbs_project_count_type(&model, "script");
    size_t palettes = gbs_project_count_type(&model, "palette");
    size_t music = gbs_project_count_type(&model, "music");
    size_t fonts = gbs_project_count_type(&model, "font");
    size_t tilesets = gbs_project_count_type(&model, "tileset");

    consoleSelect(top_console);
    consoleClear();
    printf("\x1b[1;1HGB STUDIO - PROJECT DETAILS");
    printf("\x1b[3;1HName: %s", model.name);
    printf("\x1b[5;1HAuthor: %s", model.author);
    printf("\x1b[7;1HProject version: %s", model.version);
    printf("\x1b[10;1HResources: %lu", (unsigned long)model.resource_count);
    printf("\x1b[11;1HSprites: %lu  Backgrounds: %lu", (unsigned long)sprites, (unsigned long)backgrounds);
    printf("\x1b[12;1HScenes: %lu  Actors: %lu", (unsigned long)scenes, (unsigned long)actors);
    printf("\x1b[13;1HTriggers: %lu  Scripts: %lu", (unsigned long)triggers, (unsigned long)scripts);
    printf("\x1b[14;1HPalettes: %lu  Music: %lu", (unsigned long)palettes, (unsigned long)music);
    printf("\x1b[15;1HFonts: %lu  Tilesets: %lu", (unsigned long)fonts, (unsigned long)tilesets);
    printf("\x1b[16;1HInvalid resources: %lu%s", (unsigned long)model.invalid_resource_count, model.truncated ? " (index full)" : "");
    printf("\x1b[18;1HProject folder:");
    printf("\x1b[19;1H%s", project_path);

    consoleSelect(bottom_console);
    consoleClear();
    printf("\x1b[1;1HPROJECT METADATA READ");
    printf("\x1b[4;1H%s", project->folder);
    printf("\x1b[7;1HThis confirms the GB Studio project");
    printf("\x1b[8;1Hand its resource folders are readable.");
    printf("\x1b[11;1HThe full editor/renderer is not");
    printf("\x1b[12;1Hconnected to this native screen yet.");
    printf("\x1b[17;1HB: return to project list");
    printf("\x1b[19;1HX: open 16x16 sprite editor");
    printf("\x1b[21;1HY: record sound   L: scenes   R: actors");
    printf("\x1b[22;1HZL: triggers");
    browser_message = "Project metadata inspected.";
}

static void remove_tree(const char *path) {
    DIR *directory = opendir(path);
    if (!directory) {
        remove(path);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char child_path[PROJECT_PATH_LENGTH];
        struct stat info;
        snprintf(child_path, sizeof(child_path), "%s/%s", path, entry->d_name);
        if (stat(child_path, &info) != 0) continue;
        if (S_ISDIR(info.st_mode)) remove_tree(child_path);
        else remove(child_path);
    }
    closedir(directory);
    rmdir(path);
}

static int copy_tree(const char *source, const char *destination) {
    if (mkdir(destination, 0777) != 0 && errno != EEXIST) return 0;
    DIR *directory = opendir(source);
    if (!directory) return 0;

    int ok = 1;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL && ok) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) continue;

        char source_path[PROJECT_PATH_LENGTH];
        char destination_path[PROJECT_PATH_LENGTH];
        struct stat info;
        snprintf(source_path, sizeof(source_path), "%s/%s", source,
                 entry->d_name);
        snprintf(destination_path, sizeof(destination_path), "%s/%s",
                 destination, entry->d_name);
        if (stat(source_path, &info) != 0) {
            ok = 0;
        } else if (S_ISDIR(info.st_mode)) {
            ok = copy_tree(source_path, destination_path);
        } else if (S_ISREG(info.st_mode)) {
            FILE *input = fopen(source_path, "rb");
            FILE *output = fopen(destination_path, "wb");
            if (!input || !output) {
                if (input) fclose(input);
                if (output) fclose(output);
                ok = 0;
                continue;
            }
            unsigned char buffer[4096];
            size_t bytes;
            while ((bytes = fread(buffer, 1, sizeof(buffer), input)) > 0) {
                if (fwrite(buffer, 1, bytes, output) != bytes) {
                    ok = 0;
                    break;
                }
            }
            if (ferror(input)) ok = 0;
            if (fclose(input) != 0) ok = 0;
            if (fclose(output) != 0) ok = 0;
        }
    }
    closedir(directory);
    return ok;
}

static int replace_template_token(char *buffer, size_t capacity,
                                  const char *token, const char *replacement) {
    char *match = strstr(buffer, token);
    if (!match) return 0;

    size_t token_length = strlen(token);
    size_t replacement_length = strlen(replacement);
    size_t current_length = strlen(buffer);
    size_t tail_length = current_length - (size_t)(match - buffer) - token_length;
    if (current_length - token_length + replacement_length + 1 > capacity) {
        return 0;
    }

    memmove(match + replacement_length, match + token_length, tail_length + 1);
    memcpy(match, replacement, replacement_length);
    return 1;
}

static void create_project_from_template(void) {
    char name[PROJECT_NAME_LENGTH] = "";
    static SwkbdState keyboard;
    swkbdInit(&keyboard, SWKBD_TYPE_NORMAL, 2, PROJECT_NAME_LENGTH - 1);
    swkbdSetHintText(&keyboard, "Enter a project name");
    swkbdSetValidation(&keyboard, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (swkbdInputText(&keyboard, name, sizeof(name)) == SWKBD_BUTTON_NONE) {
        browser_message = "Project creation cancelled.";
        return;
    }

    size_t length = strlen(name);
    for (size_t i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (!(isalnum(ch) || ch == ' ' || ch == '-' || ch == '_')) {
            name[i] = '_';
        }
    }
    while (name[0] == ' ') memmove(name, name + 1, strlen(name));
    length = strlen(name);
    while (length > 0 && name[length - 1] == ' ') name[--length] = '\0';
    if (length == 0 || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        browser_message = "Enter a valid project name.";
        return;
    }

    char destination[PROJECT_PATH_LENGTH];
    char temporary[PROJECT_PATH_LENGTH];
    snprintf(destination, sizeof(destination), "%s/%s", PROJECTS_PATH, name);
    snprintf(temporary, sizeof(temporary), "%s/.creating_%s",
             PROJECTS_PATH, name);
    if (access(destination, F_OK) == 0) {
        browser_message = "A project with that name already exists.";
        return;
    }
    if (access(temporary, F_OK) == 0) remove_tree(temporary);

    if (R_FAILED(romfsInit())) {
        browser_message = "Embedded blank project template is unavailable.";
        return;
    }
    int copied = copy_tree("romfs:/templates/blank", temporary);
    romfsExit();
    if (!copied) {
        remove_tree(temporary);
        browser_message = "Could not copy the blank project template.";
        return;
    }

    char metadata_path[PROJECT_PATH_LENGTH];
    char metadata_temp_path[PROJECT_PATH_LENGTH];
    char final_project_file[PROJECT_PATH_LENGTH];
    snprintf(metadata_path, sizeof(metadata_path), "%s/project.gbsproj",
             temporary);
    snprintf(metadata_temp_path, sizeof(metadata_temp_path),
             "%s/project.gbsproj.tmp", temporary);
    snprintf(final_project_file, sizeof(final_project_file), "%s/%s.gbsproj",
             temporary, name);

    FILE *template_file = fopen(metadata_path, "rb");
    if (!template_file) {
        remove_tree(temporary);
        browser_message = "Template project metadata is missing.";
        return;
    }
    char metadata_buffer[4096];
    size_t metadata_bytes = fread(metadata_buffer, 1,
                                  sizeof(metadata_buffer) - 1, template_file);
    int template_ok = !ferror(template_file);
    if (fclose(template_file) != 0) template_ok = 0;
    metadata_buffer[metadata_bytes] = '\0';
    if (metadata_bytes == sizeof(metadata_buffer) - 1) template_ok = 0;

    if (!template_ok ||
        !replace_template_token(metadata_buffer, sizeof(metadata_buffer),
                                "___PROJECT_NAME___", name) ||
        !replace_template_token(metadata_buffer, sizeof(metadata_buffer),
                                "___AUTHOR___", "Nintendo 3DS")) {
        remove_tree(temporary);
        browser_message = "Could not populate the original project template.";
        return;
    }

    FILE *metadata = fopen(metadata_temp_path, "wb");
    if (!metadata) {
        remove_tree(temporary);
        browser_message = "Could not write project metadata.";
        return;
    }
    size_t output_bytes = strlen(metadata_buffer);
    int metadata_ok =
        fwrite(metadata_buffer, 1, output_bytes, metadata) == output_bytes;
    if (fclose(metadata) != 0) metadata_ok = 0;

    if (!metadata_ok || rename(metadata_temp_path, metadata_path) != 0 ||
        rename(metadata_path, final_project_file) != 0 ||
        rename(temporary, destination) != 0) {
        remove_tree(temporary);
        browser_message = "Could not finish creating the project.";
        return;
    }

    scan_projects();
    for (int i = 0; i < project_count; i++) {
        if (strcmp(projects[i].folder, name) == 0) {
            selected_project = i;
            break;
        }
    }
    browser_message = "Blank GB Studio project created on the SD card.";
}

void run_project_browser_mode(PrintConsole *top_console,
                              PrintConsole *bottom_console,
                              int launch_mode) {
    scan_projects();
    bool inspecting = false;

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();

        if (down & KEY_B) {
            if (inspecting) {
                inspecting = false;
            } else {
                break;
            }
        }
        if (inspecting) {
            if (down & KEY_A) {
                inspecting = false;
            }
            if (down & KEY_X) {
                char project_path[PROJECT_PATH_LENGTH];
                snprintf(project_path, sizeof(project_path), "%s/%s",
                         PROJECTS_PATH, projects[selected_project].folder);
                run_sprite_editor(project_path, top_console, bottom_console);
                inspect_selected_project(top_console, bottom_console);
            }
            if (down & KEY_L) {
                char project_path[PROJECT_PATH_LENGTH];
                snprintf(project_path, sizeof(project_path), "%s/%s",
                         PROJECTS_PATH, projects[selected_project].folder);
                run_scene_editor(project_path, top_console, bottom_console);
                inspect_selected_project(top_console, bottom_console);
            }
            if (down & KEY_R) {
                char project_path[PROJECT_PATH_LENGTH];
                snprintf(project_path, sizeof(project_path), "%s/%s",
                         PROJECTS_PATH, projects[selected_project].folder);
                run_entity_editor(project_path, "actor", top_console, bottom_console);
                inspect_selected_project(top_console, bottom_console);
            }
            if (down & KEY_ZL) {
                char project_path[PROJECT_PATH_LENGTH];
                snprintf(project_path, sizeof(project_path), "%s/%s",
                         PROJECTS_PATH, projects[selected_project].folder);
                run_entity_editor(project_path, "trigger", top_console, bottom_console);
                inspect_selected_project(top_console, bottom_console);
            }
            if (down & KEY_Y) {
                char project_path[PROJECT_PATH_LENGTH];
                snprintf(project_path, sizeof(project_path), "%s/%s",
                         PROJECTS_PATH, projects[selected_project].folder);
                run_audio_recorder(project_path, top_console, bottom_console);
                inspect_selected_project(top_console, bottom_console);
            }
        } else {
            if ((down & KEY_UP) && project_count > 0) {
                selected_project =
                    (selected_project + project_count - 1) % project_count;
            }
            if ((down & KEY_DOWN) && project_count > 0) {
                selected_project = (selected_project + 1) % project_count;
            }
            if (down & KEY_X) {
                create_project_from_template();
            }
            if (down & KEY_Y) {
                scan_projects();
                browser_message = "Project list refreshed.";
            }
            if ((down & KEY_A) && project_count > 0) {
                char project_path[PROJECT_PATH_LENGTH];
                snprintf(project_path, sizeof(project_path), "%s/%s",
                         PROJECTS_PATH, projects[selected_project].folder);
                if (launch_mode == 1) {
                    run_sprite_editor(project_path, top_console, bottom_console);
                    browser_message = "Sprite editor closed.";
                } else if (launch_mode == 2) {
                    run_audio_recorder(project_path, top_console, bottom_console);
                    browser_message = "Sound recorder closed.";
                } else if (launch_mode == 3) {
                    run_settings_editor(project_path, top_console, bottom_console);
                    browser_message = "Project settings closed.";
                } else {
                    inspect_selected_project(top_console, bottom_console);
                    inspecting = true;
                }
            }
            if (down & KEY_TOUCH) {
                touchPosition touch;
                hidTouchRead(&touch);
                int page_start =
                    (selected_project / PROJECTS_PER_PAGE) * PROJECTS_PER_PAGE;
                if (touch.py >= 24 && touch.py < 24 + PROJECTS_PER_PAGE * 16) {
                    int row = (touch.py - 24) / 16;
                    int tapped = page_start + row;
                    if (tapped < project_count) {
                        selected_project = tapped;
                        if (launch_mode == 1) {
                            char project_path[PROJECT_PATH_LENGTH];
                            snprintf(project_path, sizeof(project_path), "%s/%s",
                                     PROJECTS_PATH, projects[selected_project].folder);
                            run_sprite_editor(project_path, top_console, bottom_console);
                            browser_message = "Sprite editor closed.";
                        } else if (launch_mode == 2) {
                            char project_path[PROJECT_PATH_LENGTH];
                            snprintf(project_path, sizeof(project_path), "%s/%s",
                                     PROJECTS_PATH, projects[selected_project].folder);
                            run_audio_recorder(project_path, top_console, bottom_console);
                            browser_message = "Sound recorder closed.";
                        } else if (launch_mode == 3) {
                            char project_path[PROJECT_PATH_LENGTH];
                            snprintf(project_path, sizeof(project_path), "%s/%s",
                                     PROJECTS_PATH, projects[selected_project].folder);
                            run_settings_editor(project_path, top_console, bottom_console);
                            browser_message = "Project settings closed.";
                        } else {
                            inspect_selected_project(top_console, bottom_console);
                            inspecting = true;
                        }
                    }
                }
            }
        }

        if (!inspecting) {
            consoleSelect(top_console);
            consoleClear();
            printf("\x1b[1;1HGB STUDIO - PROJECT BROWSER");
            printf("\x1b[3;1HLocation: SD card");
            printf("\x1b[4;1H/3ds/gb-studio/projects");
            if (project_count > 0) {
                const ProjectEntry *selected = &projects[selected_project];
                printf("\x1b[7;1HSelected:");
                printf("\x1b[8;1H%s", selected->folder);
                printf("\x1b[10;1HProject file:");
                printf("\x1b[11;1H%s.gbsproj", selected->folder);
            } else {
                printf("\x1b[7;1HNo projects found.");
                printf("\x1b[9;1HCreate or copy a GB Studio project folder");
                printf("\x1b[10;1Hto the projects directory on the SD card.");
            }

            consoleSelect(bottom_console);
            consoleClear();
            printf("\x1b[1;1HPROJECTS  (%d)", project_count);
            int page_start =
                (selected_project / PROJECTS_PER_PAGE) * PROJECTS_PER_PAGE;
            for (int row = 0; row < PROJECTS_PER_PAGE; row++) {
                int index = page_start + row;
                if (index >= project_count) break;
                printf("\x1b[%d;2H%s %s", 3 + row * 2,
                       index == selected_project ? ">" : " ",
                       projects[index].folder);
            }
            printf("\x1b[21;1H%s", browser_message);
            printf("\x1b[23;1HD-pad: move  A: inspect  X: new project");
            printf("\x1b[24;1HB: back  Y: refresh  Touch: inspect");
        }

        gspWaitForVBlank();
    }
}

void run_project_browser(PrintConsole *top_console,
                         PrintConsole *bottom_console) {
    run_project_browser_mode(top_console, bottom_console, 0);
}

#define _POSIX_C_SOURCE 200809L
#include "../include/chunker.h"
#include <ctype.h>
#include <dirent.h>
#include <fnmatch.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CHUNK_MAX_LINES 45
#define CHUNK_OVERLAP_LINES 8

typedef struct {
    char **patterns;
    size_t count;
    size_t cap;
} IgnoreList;

static void ignore_list_free(IgnoreList *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->patterns[i]);
    }
    free(list->patterns);
    list->patterns = NULL;
    list->count = 0;
    list->cap = 0;
}

static void ignore_list_load(IgnoreList *list, const char *root_dir) {
    memset(list, 0, sizeof(*list));
    char ignore_path[1024];
    int n = snprintf(ignore_path, sizeof(ignore_path), "%s/.kernragignore", root_dir);
    if (n < 0 || (size_t)n >= sizeof(ignore_path)) {
        return;
    }

    FILE *fp = fopen(ignore_path, "r");
    if (!fp) {
        return;
    }

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#') continue;

        size_t len = strlen(p);
        while (len > 0 && (isspace((unsigned char)p[len - 1]) || p[len - 1] == '/')) {
            p[--len] = '\0';
        }
        if (len == 0) continue;

        if (list->count == list->cap) {
            size_t new_cap = list->cap ? list->cap * 2 : 16;
            char **tmp = realloc(list->patterns, new_cap * sizeof(char *));
            if (!tmp) break;
            list->patterns = tmp;
            list->cap = new_cap;
        }
        list->patterns[list->count] = strdup(p);
        if (list->patterns[list->count]) {
            list->count++;
        }
    }
    fclose(fp);
}

static int ignore_list_matches(const IgnoreList *list, const char *rel_path, const char *basename) {
    if (!list || list->count == 0) return 0;
    for (size_t i = 0; i < list->count; i++) {
        const char *pat = list->patterns[i];
        if (strchr(pat, '/')) {
            if (fnmatch(pat, rel_path, FNM_PATHNAME) == 0) {
                return 1;
            }
        } else {
            if (fnmatch(pat, basename, 0) == 0 || fnmatch(pat, rel_path, 0) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

static int is_supported_file(const char *filename) {
    if (strcmp(filename, "Makefile") == 0 ||
        strcmp(filename, "Dockerfile") == 0 ||
        strcmp(filename, "CMakeLists.txt") == 0) {
        return 1;
    }

    const char *ext = strrchr(filename, '.');
    if (!ext) {
        return 0;
    }

    const char *valid_exts[] = {
        ".c", ".h", ".cpp", ".hpp", ".cc", ".S", ".s",
        ".py", ".rs", ".go", ".js", ".ts", ".jsx", ".tsx",
        ".lua", ".sh", ".bash", ".zsh", ".sql",
        ".md", ".txt", ".json", ".yaml", ".yml", ".toml", ".ini", ".conf"
    };

    size_t count = sizeof(valid_exts) / sizeof(valid_exts[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(ext, valid_exts[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_ignored_dir(const char *name) {
    if (name[0] == '.') {
        return 1;
    }

    static const char *ignored_dirs[] = {
        "build", "dist", "target", "node_modules", "__pycache__", "vendor"
    };

    const size_t count = sizeof(ignored_dirs) / sizeof(ignored_dirs[0]);

    for (size_t i = 0; i < count; i++) {
        if (strcmp(name, ignored_dirs[i]) == 0) {
            return 1;
        }
    }

    return 0;
}

int chunker_process_file(const char *filepath, ChunkCallback callback,
                         void *user_data) {
    FILE *fp = fopen(filepath, "r");
    if (!fp) {
        return -1;
    }

    size_t cap = 128;
    size_t line_count = 0;
    char **lines = malloc(cap * sizeof(char *));
    if (!lines) {
        fclose(fp);
        return -1;
    }

    char buffer[2048];
    while (fgets(buffer, sizeof(buffer), fp)) {
        if (line_count == cap) {
            cap *= 2;
            char **tmp = realloc(lines, cap * sizeof(char *));
            if (!tmp) {
                for (size_t i = 0; i < line_count; i++) {
                    free(lines[i]);
                }
                free(lines);
                fclose(fp);
                return -1;
            }
            lines = tmp;
        }
        lines[line_count] = strdup(buffer);
        if (!lines[line_count]) {
            for (size_t i = 0; i < line_count; i++) {
                free(lines[i]);
            }
            free(lines);
            fclose(fp);
            return -1;
        }
        line_count++;
    }

    fclose(fp);

    const size_t window_size = CHUNK_MAX_LINES;
    const size_t overlap = CHUNK_OVERLAP_LINES;
    const size_t step = window_size - overlap;

    for (size_t start = 0; start < line_count; start += step) {
        size_t end = start + window_size;
        if (end > line_count) {
            end = line_count;
        }
        size_t total_len = 0;
        for (size_t i = start; i < end; i++) {
            total_len += strlen(lines[i]);
        }
        char *chunk_text = malloc(total_len + 1);
        if (!chunk_text) {
            break;
        }
        size_t offset = 0;
        for (size_t i = start; i < end; i++) {
            size_t len = strlen(lines[i]);
            memcpy(chunk_text + offset, lines[i], len);
            offset += len;
        }

        chunk_text[offset] = '\0';

        CodeChunk chunk;
        snprintf(chunk.filepath, sizeof(chunk.filepath), "%s", filepath);
        chunk.start_line = (int)(start + 1);
        chunk.end_line = (int)end;
        chunk.content = chunk_text;
        int rc = callback(&chunk, user_data);
        free(chunk_text);

        if (rc != 0 || end == line_count) {
            break;
        }
    }

    for (size_t i = 0; i < line_count; i++) {
        free(lines[i]);
    }
    free(lines);
    return 0;
}

static int scan_dir_recursive(const char *curr_dir, size_t root_len,
                              const IgnoreList *ignores,
                              ChunkCallback callback, void *user_data) {
    DIR *dir = opendir(curr_dir);
    if (!dir) {
        return -1;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        char full_path[1024];
        int written = snprintf(full_path, sizeof(full_path), "%s/%s", curr_dir, entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(full_path)) {
            continue;
        }

        const char *rel_path = full_path + root_len;
        while (*rel_path == '/') rel_path++;

        if (ignore_list_matches(ignores, rel_path, entry->d_name)) {
            continue;
        }

        struct stat st;
        if (lstat(full_path, &st) != 0) {
            continue;
        }

        if (S_ISLNK(st.st_mode)) {
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            if (is_ignored_dir(entry->d_name)) {
                continue;
            }

            if (scan_dir_recursive(full_path, root_len, ignores, callback, user_data) != 0) {
                closedir(dir);
                return -1;
            }
        } else if (S_ISREG(st.st_mode)) {
            if (!is_supported_file(entry->d_name)) {
                continue;
            }

            if (chunker_process_file(full_path, callback, user_data) != 0) {
                closedir(dir);
                return -1;
            }
        }
    }

    closedir(dir);
    return 0;
}

int chunker_scan_dir(const char *root_dir, ChunkCallback callback, void *user_data) {
    if (!root_dir || !callback) {
        return -1;
    }

    IgnoreList ignores;
    ignore_list_load(&ignores, root_dir);

    size_t root_len = strlen(root_dir);
    while (root_len > 1 && root_dir[root_len - 1] == '/') {
        root_len--;
    }

    int rc = scan_dir_recursive(root_dir, root_len, &ignores, callback, user_data);
    ignore_list_free(&ignores);
    return rc;
}

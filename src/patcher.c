#define _POSIX_C_SOURCE 200809L
#include "../include/patcher.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

static void trim_leading_newline(const char **p) {
    if (**p == '\r') {
        (*p)++;
    }
    if (**p == '\n') {
        (*p)++;
    }
}

static void trim_trailing_newline(char *buf, size_t *len) {
    while (*len > 0 && (buf[*len - 1] == '\n' || buf[*len - 1] == '\r')) {
        buf[--(*len)] = '\0';
    }
}

static int has_parent_traversal(const char *path) {
    return strstr(path, "..") != NULL;
}

static int ensure_parent_dirs(const char *filepath) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", filepath);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    return 0;
}

static int apply_single_patch(const char *filepath, const char *search_block,
                              const char *replace_block,
                              PatchBackup *backup_once) {
    if (!filepath || !*filepath || has_parent_traversal(filepath)) {
        return -1;
    }

    FILE *fp = fopen(filepath, "rb");
    if (!fp) {
        return -1;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return -1;
    }
    long fsize = ftell(fp);
    if (fsize < 0) {
        fclose(fp);
        return -1;
    }
    rewind(fp);

    char *content = malloc((size_t)fsize + 1);
    if (!content) {
        fclose(fp);
        return -1;
    }
    size_t nread = fread(content, 1, (size_t)fsize, fp);
    fclose(fp);
    content[nread] = '\0';

    char *match = strstr(content, search_block);
    if (!match) {
        free(content);
        return -2;
    }

    size_t prefix_len = (size_t)(match - content);
    size_t search_len = strlen(search_block);
    size_t replace_len = strlen(replace_block);
    size_t suffix_len = nread - prefix_len - search_len;

    size_t new_size = prefix_len + replace_len + suffix_len;
    char *updated = malloc(new_size + 1);
    if (!updated) {
        free(content);
        return -1;
    }

    memcpy(updated, content, prefix_len);
    memcpy(updated + prefix_len, replace_block, replace_len);
    memcpy(updated + prefix_len + replace_len, match + search_len, suffix_len);
    updated[new_size] = '\0';

    FILE *out = fopen(filepath, "wb");
    if (!out) {
        free(updated);
        free(content);
        return -1;
    }
    size_t nwritten = fwrite(updated, 1, new_size, out);
    fclose(out);
    free(updated);

    if (nwritten != new_size) {
        free(content);
        return -1;
    }

    if (backup_once && !backup_once->valid) {
        snprintf(backup_once->filepath, sizeof(backup_once->filepath), "%s",
                 filepath);
        backup_once->original_content = content;
        backup_once->original_len = nread;
        backup_once->valid = 1;
    } else {
        free(content);
    }

    return 0;
}

static PatchBackup *tx_get_or_add_slot(PatchTransaction *tx,
                                       const char *filepath) {
    if (!tx || !filepath) {
        return NULL;
    }
    for (size_t i = 0; i < tx->count; i++) {
        if (strcmp(tx->items[i].filepath, filepath) == 0) {
            return &tx->items[i];
        }
    }
    if (tx->count == tx->cap) {
        size_t new_cap = tx->cap ? tx->cap * 2 : 8;
        PatchBackup *tmp = realloc(tx->items, new_cap * sizeof(PatchBackup));
        if (!tmp) {
            return NULL;
        }
        tx->items = tmp;
        tx->cap = new_cap;
    }
    PatchBackup *slot = &tx->items[tx->count++];
    memset(slot, 0, sizeof(*slot));
    return slot;
}

void patcher_transaction_free(PatchTransaction *tx) {
    if (!tx) {
        return;
    }
    for (size_t i = 0; i < tx->count; i++) {
        patcher_backup_free(&tx->items[i]);
    }
    free(tx->items);
    tx->items = NULL;
    tx->count = 0;
    tx->cap = 0;
}

int patcher_rollback_transaction(PatchTransaction *tx) {
    if (!tx) {
        return -1;
    }
    int status = 0;
    for (size_t i = tx->count; i > 0; i--) {
        PatchBackup *b = &tx->items[i - 1];
        if (b->valid) {
            if (patcher_undo(b) != 0) {
                status = -1;
            }
        }
    }
    patcher_transaction_free(tx);
    return status;
}

int patcher_apply_transaction(const char *ai_response,
                              const char *fallback_filepath,
                              PatchTransaction *out_tx,
                              int *out_applied_count) {
    if (!ai_response || !out_applied_count) {
        return -1;
    }

    *out_applied_count = 0;

    const char *search_tag = "<<<SEARCH>>>";
    const char *replace_tag = "<<<REPLACE>>>";
    const char *end_tag = "<<<END>>>";

    char current_file[512] = {0};
    if (fallback_filepath && *fallback_filepath) {
        snprintf(current_file, sizeof(current_file), "%s", fallback_filepath);
    }

    PatchTransaction tx;
    memset(&tx, 0, sizeof(tx));

    const char *cursor = ai_response;
    int found_any_block = 0;
    int failed = 0;
    int fail_code = -1;

    while ((cursor = strstr(cursor, search_tag)) != NULL) {
        const char *f_start = strstr(ai_response, "<<<FILE:");
        while (f_start && f_start < cursor) {
            const char *next_f = strstr(f_start + 8, "<<<FILE:");
            if (next_f && next_f < cursor) {
                f_start = next_f;
            } else {
                break;
            }
        }
        if (f_start && f_start < cursor) {
            f_start += 8;
            while (*f_start == ' ' || *f_start == '"' || *f_start == '`') {
                f_start++;
            }
            const char *f_end = strstr(f_start, ">>>");
            if (f_end && f_end < cursor) {
                size_t flen = (size_t)(f_end - f_start);
                while (flen > 0 &&
                       (f_start[flen - 1] == ' ' || f_start[flen - 1] == '"' ||
                        f_start[flen - 1] == '`')) {
                    flen--;
                }
                if (flen > 0 && flen < sizeof(current_file)) {
                    memcpy(current_file, f_start, flen);
                    current_file[flen] = '\0';
                }
            }
        }

        const char *s_body = cursor + strlen(search_tag);
        trim_leading_newline(&s_body);

        const char *r_tag = strstr(s_body, replace_tag);
        if (!r_tag) {
            failed = 1;
            fail_code = -1;
            break;
        }
        size_t slen = (size_t)(r_tag - s_body);
        char *s_buf = malloc(slen + 1);
        if (!s_buf) {
            failed = 1;
            fail_code = -1;
            break;
        }
        memcpy(s_buf, s_body, slen);
        s_buf[slen] = '\0';
        trim_trailing_newline(s_buf, &slen);

        const char *r_body = r_tag + strlen(replace_tag);
        trim_leading_newline(&r_body);

        const char *e_tag = strstr(r_body, end_tag);
        if (!e_tag) {
            e_tag = strstr(r_body, "\n```");
        }
        if (!e_tag) {
            free(s_buf);
            failed = 1;
            fail_code = -1;
            break;
        }

        size_t rlen = (size_t)(e_tag - r_body);
        char *r_buf = malloc(rlen + 1);
        if (!r_buf) {
            free(s_buf);
            failed = 1;
            fail_code = -1;
            break;
        }
        memcpy(r_buf, r_body, rlen);
        r_buf[rlen] = '\0';
        trim_trailing_newline(r_buf, &rlen);

        found_any_block = 1;
        if (slen == 0 || !current_file[0]) {
            free(s_buf);
            free(r_buf);
            failed = 1;
            fail_code = -1;
            break;
        }

        PatchBackup *slot = tx_get_or_add_slot(&tx, current_file);
        if (!slot) {
            free(s_buf);
            free(r_buf);
            failed = 1;
            fail_code = -1;
            break;
        }

        int rc = apply_single_patch(current_file, s_buf, r_buf, slot);
        free(s_buf);
        free(r_buf);

        if (rc != 0) {
            failed = 1;
            fail_code = rc;
            break;
        }

        (*out_applied_count)++;
        cursor = e_tag + 3;
    }

    if (!found_any_block) {
        patcher_transaction_free(&tx);
        return -1;
    }

    if (failed || *out_applied_count == 0) {
        patcher_rollback_transaction(&tx);
        *out_applied_count = 0;
        return fail_code;
    }

    if (out_tx) {
        patcher_transaction_free(out_tx);
        *out_tx = tx;
    } else {
        patcher_transaction_free(&tx);
    }

    return 0;
}

int patcher_apply_all(const char *ai_response, const char *fallback_filepath,
                      PatchBackup *out_backup, char *out_filepath,
                      size_t filepath_size, int *out_applied_count) {
    if (!ai_response || !out_applied_count) {
        return -1;
    }

    *out_applied_count = 0;
    if (out_filepath && filepath_size > 0) {
        out_filepath[0] = '\0';
    }

    const char *search_tag = "<<<SEARCH>>>";
    const char *replace_tag = "<<<REPLACE>>>";
    const char *end_tag = "<<<END>>>";

    char current_file[512] = {0};
    if (fallback_filepath && *fallback_filepath) {
        snprintf(current_file, sizeof(current_file), "%s", fallback_filepath);
    }

    PatchBackup temp_backup;
    memset(&temp_backup, 0, sizeof(temp_backup));

    const char *cursor = ai_response;
    int found_any_block = 0;

    while ((cursor = strstr(cursor, search_tag)) != NULL) {
        const char *f_start = strstr(ai_response, "<<<FILE:");
        while (f_start && f_start < cursor) {
            const char *next_f = strstr(f_start + 8, "<<<FILE:");
            if (next_f && next_f < cursor) {
                f_start = next_f;
            } else {
                break;
            }
        }
        if (f_start && f_start < cursor) {
            f_start += 8;
            while (*f_start == ' ' || *f_start == '"' || *f_start == '`') {
                f_start++;
            }
            const char *f_end = strstr(f_start, ">>>");
            if (f_end && f_end < cursor) {
                size_t flen = (size_t)(f_end - f_start);
                while (flen > 0 &&
                       (f_start[flen - 1] == ' ' || f_start[flen - 1] == '"' ||
                        f_start[flen - 1] == '`')) {
                    flen--;
                }
                if (flen > 0 && flen < sizeof(current_file)) {
                    memcpy(current_file, f_start, flen);
                    current_file[flen] = '\0';
                }
            }
        }

        const char *s_body = cursor + strlen(search_tag);
        trim_leading_newline(&s_body);

        const char *r_tag = strstr(s_body, replace_tag);
        if (!r_tag) {
            break;
        }
        size_t slen = (size_t)(r_tag - s_body);
        char *s_buf = malloc(slen + 1);
        if (!s_buf) {
            break;
        }
        memcpy(s_buf, s_body, slen);
        s_buf[slen] = '\0';
        trim_trailing_newline(s_buf, &slen);

        const char *r_body = r_tag + strlen(replace_tag);
        trim_leading_newline(&r_body);

        const char *e_tag = strstr(r_body, end_tag);
        if (!e_tag) {
            e_tag = strstr(r_body, "\n```");
        }
        if (!e_tag) {
            free(s_buf);
            break;
        }

        size_t rlen = (size_t)(e_tag - r_body);
        char *r_buf = malloc(rlen + 1);
        if (!r_buf) {
            free(s_buf);
            break;
        }
        memcpy(r_buf, r_body, rlen);
        r_buf[rlen] = '\0';
        trim_trailing_newline(r_buf, &rlen);

        found_any_block = 1;
        if (slen > 0 && current_file[0]) {
            if (apply_single_patch(current_file, s_buf, r_buf, &temp_backup) ==
                0) {
                (*out_applied_count)++;
                if (out_filepath && filepath_size > 0 &&
                    out_filepath[0] == '\0') {
                    snprintf(out_filepath, filepath_size, "%s", current_file);
                }
            }
        }

        free(s_buf);
        free(r_buf);
        cursor = e_tag + 3;
    }

    if (!found_any_block) {
        patcher_backup_free(&temp_backup);
        return -1;
    }
    if (*out_applied_count == 0) {
        patcher_backup_free(&temp_backup);
        return -2;
    }

    if (out_backup) {
        patcher_backup_free(out_backup);
        *out_backup = temp_backup;
    } else {
        patcher_backup_free(&temp_backup);
    }

    return 0;
}

int patcher_create_new_file(const char *ai_response,
                            const char *fallback_filepath, char *out_filepath,
                            size_t filepath_size) {
    if (!ai_response) {
        return -1;
    }

    char target[512] = {0};
    if (fallback_filepath && *fallback_filepath) {
        snprintf(target, sizeof(target), "%s", fallback_filepath);
    }

    const char *body = NULL;
    const char *nf = strstr(ai_response, "<<<NEWFILE:");
    if (nf) {
        const char *p = nf + 11;
        while (*p == ' ' || *p == '"' || *p == '`') {
            p++;
        }
        const char *end_hdr = strstr(p, ">>>");
        if (end_hdr) {
            size_t flen = (size_t)(end_hdr - p);
            while (flen > 0 && (p[flen - 1] == ' ' || p[flen - 1] == '"' ||
                                p[flen - 1] == '`')) {
                flen--;
            }
            if (flen > 0 && flen < sizeof(target)) {
                memcpy(target, p, flen);
                target[flen] = '\0';
            }
            body = end_hdr + 3;
        }
    }

    if (!body) {
        const char *fence = strstr(ai_response, "```");
        if (!fence) {
            return -1;
        }
        const char *nl = strchr(fence, '\n');
        if (!nl) {
            return -1;
        }
        body = nl + 1;
    } else {
        trim_leading_newline(&body);
    }

    if (!target[0] || has_parent_traversal(target)) {
        return -1;
    }

    const char *end_tag = strstr(body, "<<<END>>>");
    if (!end_tag) {
        end_tag = strstr(body, "\n```");
    }
    if (!end_tag) {
        return -1;
    }

    size_t content_len = (size_t)(end_tag - body);
    if (ensure_parent_dirs(target) != 0) {
        return -1;
    }

    FILE *exists = fopen(target, "rb");
    if (exists) {
        fclose(exists);
        return -3;
    }

    FILE *fp = fopen(target, "wb");
    if (!fp) {
        return -1;
    }
    size_t written = fwrite(body, 1, content_len, fp);
    int added_nl = 0;
    if (content_len > 0 && body[content_len - 1] != '\n') {
        added_nl = (fwrite("\n", 1, 1, fp) == 1) ? 1 : 0;
    }
    fclose(fp);

    if (written != content_len ||
        (content_len > 0 && body[content_len - 1] != '\n' && !added_nl)) {
        return -1;
    }

    if (out_filepath && filepath_size > 0) {
        snprintf(out_filepath, filepath_size, "%s", target);
    }
    return 0;
}

int patcher_undo(PatchBackup *backup) {
    if (!backup || !backup->valid || !backup->original_content ||
        !backup->filepath[0]) {
        return -1;
    }

    FILE *out = fopen(backup->filepath, "wb");
    if (!out) {
        return -1;
    }
    size_t nwritten =
        fwrite(backup->original_content, 1, backup->original_len, out);
    fclose(out);

    if (nwritten != backup->original_len) {
        return -1;
    }

    patcher_backup_free(backup);
    return 0;
}

void patcher_backup_free(PatchBackup *backup) {
    if (!backup) {
        return;
    }
    free(backup->original_content);
    backup->original_content = NULL;
    backup->original_len = 0;
    backup->filepath[0] = '\0';
    backup->valid = 0;
}

int patcher_run_cmd(const char *cmd, char *out_log, size_t max_len) {
    if (!cmd || !*cmd) {
        return -1;
    }
    if (out_log && max_len > 0) {
        out_log[0] = '\0';
    }

    char full_cmd[1024];
    snprintf(full_cmd, sizeof(full_cmd), "%s 2>&1", cmd);

    FILE *pipe = popen(full_cmd, "r");
    if (!pipe) {
        return -1;
    }

    size_t used = 0;
    char line[512];
    while (fgets(line, sizeof(line), pipe)) {
        if (out_log && max_len > 1 && used + 1 < max_len) {
            size_t l = strlen(line);
            size_t avail = max_len - 1 - used;
            size_t copy = (l < avail) ? l : avail;
            memcpy(out_log + used, line, copy);
            used += copy;
            out_log[used] = '\0';
        }
    }

    int status = pclose(pipe);
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

int patcher_run_build(char *out_log, size_t max_len) {
    return patcher_run_cmd("make", out_log, max_len);
}

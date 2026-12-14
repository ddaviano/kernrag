#ifndef PATCHER_H
#define PATCHER_H

#include <stddef.h>

typedef struct {
    char filepath[512];
    char *search_block;
    char *replace_block;
} CodePatch;

typedef struct {
    char filepath[512];
    char *original_content;
    size_t original_len;
    int valid;
} PatchBackup;

typedef struct {
    PatchBackup *items;
    size_t count;
    size_t cap;
} PatchTransaction;

int patcher_apply_all(const char *ai_response,
                      const char *fallback_filepath,
                      PatchBackup *out_backup,
                      char *out_filepath,
                      size_t filepath_size,
                      int *out_applied_count);
int patcher_apply_transaction(const char *ai_response,
                              const char *fallback_filepath,
                              PatchTransaction *out_tx,
                              int *out_applied_count);
int patcher_rollback_transaction(PatchTransaction *tx);
void patcher_transaction_free(PatchTransaction *tx);
int patcher_create_new_file(const char *ai_response,
                            const char *fallback_filepath,
                            char *out_filepath,
                            size_t filepath_size);
int patcher_undo(PatchBackup *backup);
void patcher_backup_free(PatchBackup *backup);
int patcher_run_cmd(const char *cmd, char *out_log, size_t max_len);
int patcher_run_build(char *out_log, size_t max_len);

#endif

#ifndef DB_H
#define DB_H

#include "chunker.h"
#include <stddef.h>
#include <sqlite3.h>

typedef struct {
    sqlite3 *conn;
    int inserted_count;
} RagDB;

int db_open(RagDB *db, const char *db_path);
void db_close(RagDB *db);
int db_clear(RagDB *db);
int db_count(RagDB *db);
int db_insert_callback(const CodeChunk *chunk, void *user_data);
int db_search(RagDB *db, const char *query, int limit, CodeChunk **out_results, int *out_count);
int db_search_file(RagDB *db, const char *filepath_pattern, int limit, CodeChunk **out_results, int *out_count);
int db_get_fallback(RagDB *db, int limit, CodeChunk **out_results, int *out_count);
int db_list_files(RagDB *db, char *out_buf, size_t max_len);
void db_free_results(CodeChunk *results, int count);

#endif

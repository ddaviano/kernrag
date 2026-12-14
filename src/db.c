#define _POSIX_C_SOURCE 200809L
#include "../include/db.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void sanitize_fts_query(const char *raw, char *out, size_t max_len) {
    size_t w = 0;
    int in_token = 0;
    int first_token = 1;

    for (const char *p = raw; *p && w + 8 < max_len; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '_') {
            if (!in_token) {
                if (!first_token) {
                    memcpy(out + w, " OR ", 4);
                    w += 4;
                }
                in_token = 1;
                first_token = 0;
            }
            out[w++] = (char)c;
        } else {
            in_token = 0;
        }
    }
    out[w] = '\0';
}

int db_open(RagDB *db, const char *db_path) {
    if (!db || !db_path) {
        return -1;
    }
    memset(db, 0, sizeof(*db));

    if (sqlite3_open(db_path, &db->conn) != SQLITE_OK) {
        if (db->conn) {
            sqlite3_close(db->conn);
            db->conn = NULL;
        }
        return -1;
    }

    const char *schema =
        "CREATE TABLE IF NOT EXISTS chunks ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  filepath TEXT NOT NULL,"
        "  start_line INTEGER NOT NULL,"
        "  end_line INTEGER NOT NULL,"
        "  content TEXT NOT NULL"
        ");"
        "CREATE VIRTUAL TABLE IF NOT EXISTS chunks_fts USING fts5("
        "  filepath,"
        "  content,"
        "  content='chunks',"
        "  content_rowid='id'"
        ");"
        "CREATE TRIGGER IF NOT EXISTS chunks_ai AFTER INSERT ON chunks BEGIN"
        "  INSERT INTO chunks_fts(rowid, filepath, content)"
        "  VALUES (new.id, new.filepath, new.content);"
        "END;"
        "CREATE TRIGGER IF NOT EXISTS chunks_ad AFTER DELETE ON chunks BEGIN"
        "  INSERT INTO chunks_fts(chunks_fts, rowid, filepath, content)"
        "  VALUES ('delete', old.id, old.filepath, old.content);"
        "END;";

    char *err = NULL;
    if (sqlite3_exec(db->conn, schema, NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        sqlite3_close(db->conn);
        db->conn = NULL;
        return -1;
    }
    return 0;
}

void db_close(RagDB *db) {
    if (db && db->conn) {
        sqlite3_close(db->conn);
        db->conn = NULL;
    }
}

int db_clear(RagDB *db) {
    if (!db || !db->conn) {
        return -1;
    }
    const char *sql =
        "DELETE FROM chunks;"
        "DELETE FROM sqlite_sequence WHERE name='chunks';"
        "INSERT INTO chunks_fts(chunks_fts) VALUES('rebuild');";
    char *err = NULL;
    if (sqlite3_exec(db->conn, sql, NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        return -1;
    }
    db->inserted_count = 0;
    return 0;
}

int db_count(RagDB *db) {
    if (!db || !db->conn) {
        return -1;
    }
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, "SELECT COUNT(*) FROM chunks;", -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return count;
}

int db_insert_callback(const CodeChunk *chunk, void *user_data) {
    RagDB *db = (RagDB *)user_data;
    if (!db || !db->conn || !chunk) {
        return -1;
    }

    const char *sql =
        "INSERT INTO chunks (filepath, start_line, end_line, content) "
        "VALUES (?, ?, ?, ?);";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_text(stmt, 1, chunk->filepath, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 2, chunk->start_line);
    sqlite3_bind_int(stmt, 3, chunk->end_line);
    sqlite3_bind_text(stmt, 4, chunk->content, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        return -1;
    }

    db->inserted_count++;
    return 0;
}

static int collect_rows(sqlite3_stmt *stmt, int limit, CodeChunk **out_results, int *out_count) {
    CodeChunk *results = calloc((size_t)limit, sizeof(CodeChunk));
    if (!results) {
        return -1;
    }

    int count = 0;
    while (count < limit && sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *fp = sqlite3_column_text(stmt, 0);
        int sline = sqlite3_column_int(stmt, 1);
        int eline = sqlite3_column_int(stmt, 2);
        const unsigned char *cnt = sqlite3_column_text(stmt, 3);

        snprintf(results[count].filepath, sizeof(results[count].filepath), "%s",
                 fp ? (const char *)fp : "");
        results[count].start_line = sline;
        results[count].end_line = eline;
        results[count].content = strdup(cnt ? (const char *)cnt : "");
        if (!results[count].content) {
            db_free_results(results, count);
            return -1;
        }
        count++;
    }

    *out_results = results;
    *out_count = count;
    return 0;
}

int db_search(RagDB *db, const char *query, int limit, CodeChunk **out_results, int *out_count) {
    if (!db || !db->conn || !query || !out_results || !out_count || limit <= 0) {
        return -1;
    }
    *out_results = NULL;
    *out_count = 0;

    char clean_q[512];
    sanitize_fts_query(query, clean_q, sizeof(clean_q));
    if (clean_q[0] == '\0') {
        return 0;
    }

    const char *sql =
        "SELECT c.filepath, c.start_line, c.end_line, c.content "
        "FROM chunks_fts f "
        "JOIN chunks c ON f.rowid = c.id "
        "WHERE chunks_fts MATCH ? "
        "ORDER BY ("
        "  bm25(chunks_fts) "
        "  - (CASE WHEN c.content LIKE '%struct %' OR c.content LIKE '%def %' "
        "         OR c.content LIKE '%fn %' OR c.content LIKE '%func %' "
        "         OR c.content LIKE '%class %' THEN 1.5 ELSE 0.0 END)"
        ") ASC "
        "LIMIT ?;";

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_text(stmt, 1, clean_q, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 2, limit);

    int rc = collect_rows(stmt, limit, out_results, out_count);
    sqlite3_finalize(stmt);
    return rc;
}

int db_search_file(RagDB *db, const char *filepath_pattern, int limit, CodeChunk **out_results, int *out_count) {
    if (!db || !db->conn || !filepath_pattern || !out_results || !out_count || limit <= 0) {
        return -1;
    }
    *out_results = NULL;
    *out_count = 0;

    char like_pat[520];
    snprintf(like_pat, sizeof(like_pat), "%%%s%%", filepath_pattern);

    const char *sql =
        "SELECT filepath, start_line, end_line, content "
        "FROM chunks WHERE filepath LIKE ? "
        "ORDER BY filepath ASC, start_line ASC LIMIT ?;";

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_text(stmt, 1, like_pat, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 2, limit);

    int rc = collect_rows(stmt, limit, out_results, out_count);
    sqlite3_finalize(stmt);
    return rc;
}

int db_get_fallback(RagDB *db, int limit, CodeChunk **out_results, int *out_count) {
    if (!db || !db->conn || !out_results || !out_count || limit <= 0) {
        return -1;
    }
    *out_results = NULL;
    *out_count = 0;

    const char *sql =
        "SELECT filepath, start_line, end_line, content "
        "FROM chunks ORDER BY id ASC LIMIT ?;";

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, limit);

    int rc = collect_rows(stmt, limit, out_results, out_count);
    sqlite3_finalize(stmt);
    return rc;
}

int db_list_files(RagDB *db, char *out_buf, size_t max_len) {
    if (!db || !db->conn || !out_buf || max_len == 0) {
        return -1;
    }
    out_buf[0] = '\0';

    const char *sql =
        "SELECT filepath, COUNT(*) FROM chunks GROUP BY filepath ORDER BY filepath ASC;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    size_t used = 0;
    int file_count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *fp = sqlite3_column_text(stmt, 0);
        int chunks = sqlite3_column_int(stmt, 1);
        if (fp && used + 1 < max_len) {
            int w = snprintf(out_buf + used, max_len - used, "  - %s (%d chunk)\n", fp, chunks);
            if (w > 0) {
                used += (size_t)w;
            }
        }
        file_count++;
    }
    sqlite3_finalize(stmt);
    return file_count;
}

void db_free_results(CodeChunk *results, int count) {
    if (!results) {
        return;
    }
    for (int i = 0; i < count; i++) {
        free(results[i].content);
    }
    free(results);
}

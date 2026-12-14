#define _POSIX_C_SOURCE 200809L
#include "../include/db.h"

#include <stdio.h>
#include <sys/stat.h>

void print_stats(const char *db_path) {
    if (!db_path || !*db_path) {
        printf("Path database tidak valid.\n");
        return;
    }

    struct stat st;
    long kb = 0;
    if (stat(db_path, &st) == 0) {
        kb = (long)(st.st_size / 1024);
    }

    RagDB db;
    if (db_open(&db, db_path) != 0) {
        printf("Gagal membuka database: %s\n", db_path);
        return;
    }

    int total_chunks = db_count(&db);
    printf("Database     : %s\n", db_path);
    printf("Ukuran file  : %ld KB\n", kb);
    printf("Total chunk  : %d\n", total_chunks);

    db_close(&db);
}

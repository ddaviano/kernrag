#define _POSIX_C_SOURCE 200809L
#include "../include/db.h"
#include "../include/tui.h"

#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef KERNRAG_VERSION
#define KERNRAG_VERSION "2.1.0"
#endif

void print_stats(const char *db_path);

static void print_usage(const char *prog) {
    printf("Penggunaan: %s [opsi] [direktori]\n", prog);
    printf("Opsi:\n");
    printf("  -d, --dir <path>    Direktori kode target (default: .)\n");
    printf("  -m, --model <nama>  Model Ollama (default: qwen2.5-coder:7b)\n");
    printf("  -b, --db <path>     Path file SQLite (default: ~/.cache/kernrag/kernrag.db)\n");
    printf("  -r, --reindex       Paksa indeks ulang direktori saat mulai\n");
    printf("  -s, --stats         Tampilkan statistik database lalu keluar\n");
    printf("  -v, --version       Tampilkan versi kernrag lalu keluar\n");
    printf("  -h, --help          Tampilkan bantuan ini\n");
}

static void resolve_default_db_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !*home) {
        snprintf(out, cap, "kernrag.db");
        return;
    }

    char cache_dir[PATH_MAX];
    snprintf(cache_dir, sizeof(cache_dir), "%s/.cache", home);
    mkdir(cache_dir, 0755);

    snprintf(out, cap, "%s/.cache/kernrag", home);
    mkdir(out, 0755);

    snprintf(out, cap, "%s/.cache/kernrag/kernrag.db", home);
}

int main(int argc, char **argv) {
    const char *target_dir = ".";
    const char *model = "qwen2.5-coder:7b";
    char default_db[PATH_MAX];
    resolve_default_db_path(default_db, sizeof(default_db));
    const char *db_path = default_db;
    int force_reindex = 0;
    int show_stats = 0;

    static struct option long_opts[] = {
        {"dir",     required_argument, 0, 'd'},
        {"model",   required_argument, 0, 'm'},
        {"db",      required_argument, 0, 'b'},
        {"reindex", no_argument,       0, 'r'},
        {"stats",   no_argument,       0, 's'},
        {"version", no_argument,       0, 'v'},
        {"help",    no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "d:m:b:rsvh", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'd':
                target_dir = optarg;
                break;
            case 'm':
                model = optarg;
                break;
            case 'b':
                db_path = optarg;
                break;
            case 'r':
                force_reindex = 1;
                break;
            case 's':
                show_stats = 1;
                break;
            case 'v':
                printf("kernrag %s\n", KERNRAG_VERSION);
                return 0;
            case 'h':
                print_usage(argv[0]);
                return 0;
            default:
                print_usage(argv[0]);
                return 1;
        }
    }

    if (optind < argc) {
        target_dir = argv[optind];
    }

    if (show_stats) {
        print_stats(db_path);
        return 0;
    }

    RagDB db;
    if (db_open(&db, db_path) != 0) {
        fprintf(stderr, "Gagal membuka database SQLite: %s\n", db_path);
        return 1;
    }

    int rc = tui_run(&db, target_dir, model, force_reindex);
    db_close(&db);
    return rc;
}

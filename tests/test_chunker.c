#define _POSIX_C_SOURCE 200809L
#include "../include/chunker.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int count;
    int saw_kept;
    int saw_ignored_file;
    int saw_ignored_dir;
} ScanStats;

static int on_chunk(const CodeChunk *chunk, void *user_data) {
    ScanStats *st = (ScanStats *)user_data;
    st->count++;
    if (strstr(chunk->filepath, "kept.c")) st->saw_kept = 1;
    if (strstr(chunk->filepath, "skip_me.c")) st->saw_ignored_file = 1;
    if (strstr(chunk->filepath, "ignored_sub/sub.c")) st->saw_ignored_dir = 1;
    return 0;
}

static void write_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fwrite(content, 1, strlen(content), fp);
    fclose(fp);
}

int main(void) {
    const char *root = "/tmp/kernrag_chunker_test";
    const char *sub = "/tmp/kernrag_chunker_test/ignored_sub";
    unlink("/tmp/kernrag_chunker_test/.kernragignore");
    unlink("/tmp/kernrag_chunker_test/kept.c");
    unlink("/tmp/kernrag_chunker_test/skip_me.c");
    unlink("/tmp/kernrag_chunker_test/ignored_sub/sub.c");
    rmdir(sub);
    rmdir(root);

    assert(mkdir(root, 0755) == 0);
    assert(mkdir(sub, 0755) == 0);

    write_file("/tmp/kernrag_chunker_test/.kernragignore",
               "# komentar\n"
               "skip_*.c\n"
               "ignored_sub/\n");
    write_file("/tmp/kernrag_chunker_test/kept.c", "int kept = 1;\n");
    write_file("/tmp/kernrag_chunker_test/skip_me.c", "int skipped = 1;\n");
    write_file("/tmp/kernrag_chunker_test/ignored_sub/sub.c", "int sub = 1;\n");

    ScanStats st = {0};
    assert(chunker_scan_dir(root, on_chunk, &st) == 0);
    assert(st.saw_kept == 1);
    assert(st.saw_ignored_file == 0);
    assert(st.saw_ignored_dir == 0);

    unlink("/tmp/kernrag_chunker_test/.kernragignore");
    unlink("/tmp/kernrag_chunker_test/kept.c");
    unlink("/tmp/kernrag_chunker_test/skip_me.c");
    unlink("/tmp/kernrag_chunker_test/ignored_sub/sub.c");
    rmdir(sub);
    rmdir(root);

    printf("[PASS] test_chunker: .kernragignore pattern and directory filtering verified.\n");
    return 0;
}

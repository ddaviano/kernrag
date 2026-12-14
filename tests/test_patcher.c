#define _POSIX_C_SOURCE 200809L
#include "../include/patcher.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void write_text_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    size_t len = strlen(text);
    assert(fwrite(text, 1, len, fp) == len);
    fclose(fp);
}

static void assert_file_equals(const char *path, const char *expected) {
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    char buf[512];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    assert(strcmp(buf, expected) == 0);
}

int main(void) {
    char out_path[256];
    const char *safe_file = "/tmp/kernrag_test_newfile.txt";
    const char *fence_file = "/tmp/kernrag_test_fence.txt";
    const char *tx_file_a = "/tmp/kernrag_tx_a.c";
    const char *tx_file_b = "/tmp/kernrag_tx_b.c";
    unlink(safe_file);
    unlink(fence_file);
    unlink(tx_file_a);
    unlink(tx_file_b);

    /* 1. Reject leading path traversal */
    int rc_traversal = patcher_create_new_file(
        "<<<NEWFILE: ../evil_outside.txt>>>\nblocked\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_traversal < 0);

    /* 2. Reject nested/mid-path traversal */
    int rc_nested_traversal = patcher_create_new_file(
        "<<<NEWFILE: /tmp/sub/../../evil_nested.txt>>>\nblocked\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_nested_traversal < 0);

    /* 3. Create new file via NEWFILE marker and <<<END>>> */
    int rc_create = patcher_create_new_file(
        "<<<NEWFILE: /tmp/kernrag_test_newfile.txt>>>\nhello kernrag\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_create == 0);
    assert(strcmp(out_path, safe_file) == 0);

    /* 4. Create new file closing with markdown code fence */
    int rc_fence = patcher_create_new_file(
        "<<<NEWFILE: /tmp/kernrag_test_fence.txt>>>\n```c\nint x = 1;\n```\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_fence == 0);
    assert(strcmp(out_path, fence_file) == 0);

    /* 5. Reject overwriting existing file (-3) */
    int rc_overwrite = patcher_create_new_file(
        "<<<NEWFILE: /tmp/kernrag_test_newfile.txt>>>\noverwrite attempt\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_overwrite == -3);

    /* 6. Multi-file transaction apply & manual rollback */
    write_text_file(tx_file_a, "int a = 1;\n");
    write_text_file(tx_file_b, "int b = 2;\n");

    PatchTransaction tx;
    memset(&tx, 0, sizeof(tx));
    int applied = 0;

    const char *multi_patch =
        "<<<FILE: /tmp/kernrag_tx_a.c>>>\n"
        "<<<SEARCH>>>\n"
        "int a = 1;\n"
        "<<<REPLACE>>>\n"
        "int a = 10;\n"
        "<<<END>>>\n"
        "<<<FILE: /tmp/kernrag_tx_b.c>>>\n"
        "<<<SEARCH>>>\n"
        "int b = 2;\n"
        "<<<REPLACE>>>\n"
        "int b = 20;\n"
        "<<<END>>>\n";

    int rc_tx = patcher_apply_transaction(multi_patch, NULL, &tx, &applied);
    assert(rc_tx == 0);
    assert(applied == 2);
    assert(tx.count == 2);
    assert_file_equals(tx_file_a, "int a = 10;\n");
    assert_file_equals(tx_file_b, "int b = 20;\n");

    assert(patcher_rollback_transaction(&tx) == 0);
    assert_file_equals(tx_file_a, "int a = 1;\n");
    assert_file_equals(tx_file_b, "int b = 2;\n");

    /* 7. Atomic rollback when second file fails to match */
    const char *failing_multi_patch =
        "<<<FILE: /tmp/kernrag_tx_a.c>>>\n"
        "<<<SEARCH>>>\n"
        "int a = 1;\n"
        "<<<REPLACE>>>\n"
        "int a = 99;\n"
        "<<<END>>>\n"
        "<<<FILE: /tmp/kernrag_tx_b.c>>>\n"
        "<<<SEARCH>>>\n"
        "int non_existent = 0;\n"
        "<<<REPLACE>>>\n"
        "int non_existent = 1;\n"
        "<<<END>>>\n";

    int rc_tx_fail = patcher_apply_transaction(failing_multi_patch, NULL, &tx, &applied);
    assert(rc_tx_fail == -2);
    assert(applied == 0);
    assert_file_equals(tx_file_a, "int a = 1;\n");
    assert_file_equals(tx_file_b, "int b = 2;\n");

    unlink(safe_file);
    unlink(fence_file);
    unlink(tx_file_a);
    unlink(tx_file_b);
    printf("[PASS] test_patcher: traversal guards, newfile, and multi-file atomic rollback verified.\n");
    return 0;
}

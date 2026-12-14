#define _POSIX_C_SOURCE 200809L
#include "../include/patcher.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char out_path[256];
    const char *safe_file = "/tmp/kernrag_test_newfile.txt";
    const char *fence_file = "/tmp/kernrag_test_fence.txt";
    unlink(safe_file);
    unlink(fence_file);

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

    unlink(safe_file);
    unlink(fence_file);
    printf("[PASS] test_patcher: traversal guards, END & fence closing, and anti-overwrite verified.\n");
    return 0;
}

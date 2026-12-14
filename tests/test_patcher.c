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
    unlink(safe_file);

    /* 1. Reject path traversal */
    int rc_traversal = patcher_create_new_file(
        "<<<NEWFILE: ../evil_outside.txt>>>\nblocked\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_traversal < 0);

    /* 2. Create new file via NEWFILE marker and END tag */
    int rc_create = patcher_create_new_file(
        "<<<NEWFILE: /tmp/kernrag_test_newfile.txt>>>\nhello kernrag\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_create == 0);
    assert(strcmp(out_path, safe_file) == 0);

    /* 3. Reject overwriting existing file (-3) */
    int rc_overwrite = patcher_create_new_file(
        "<<<NEWFILE: /tmp/kernrag_test_newfile.txt>>>\noverwrite attempt\n<<<END>>>\n",
        NULL,
        out_path,
        sizeof(out_path)
    );
    assert(rc_overwrite == -3);

    unlink(safe_file);
    printf("[PASS] test_patcher: traversal guard, new file creation, and anti-overwrite verified.\n");
    return 0;
}

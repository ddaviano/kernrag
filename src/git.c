#define _POSIX_C_SOURCE 200809L
#include "../include/git.h"
#include "../include/patcher.h"

#include <stdio.h>
#include <string.h>

int git_get_diff(char *out_buf, size_t max_len) {
    int rc = patcher_run_cmd("git diff HEAD", out_buf, max_len);
    if (rc != 0 || out_buf[0] == '\0') {
        rc = patcher_run_cmd("git diff", out_buf, max_len);
    }
    return rc;
}

int git_commit_all(const char *message, char *out_log, size_t max_len) {
    if (!message || !*message) {
        return -1;
    }

    char safe_msg[512];
    size_t w = 0;
    for (const char *p = message; *p && w + 2 < sizeof(safe_msg); p++) {
        if (*p == '"' || *p == '`' || *p == '$') {
            safe_msg[w++] = '\\';
        }
        if (*p == '\n' || *p == '\r') {
            break;
        }
        safe_msg[w++] = *p;
    }
    safe_msg[w] = '\0';

    char cmd[768];
    snprintf(cmd, sizeof(cmd), "git add -A && git commit -m \"%s\"", safe_msg);
    return patcher_run_cmd(cmd, out_log, max_len);
}

#ifndef GIT_H
#define GIT_H

#include <stddef.h>

int git_get_diff(char *out_buf, size_t max_len);
int git_commit_all(const char *message, char *out_log, size_t max_len);

#endif

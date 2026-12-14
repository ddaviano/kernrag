#ifndef WEB_H
#define WEB_H

#include <stddef.h>

int web_fetch_text(const char *url, char *out_buf, size_t max_len);

#endif

#define _POSIX_C_SOURCE 200809L
#include "../include/web.h"

#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} WebBuf;

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    WebBuf *b = (WebBuf *)userdata;
    if (b->len + total + 1 > b->cap) {
        size_t new_cap = b->cap * 2;
        while (new_cap < b->len + total + 1) {
            new_cap *= 2;
        }
        if (new_cap > 262144) {
            new_cap = 262144;
        }
        char *tmp = realloc(b->data, new_cap);
        if (!tmp) {
            return 0;
        }
        b->data = tmp;
        b->cap = new_cap;
    }
    size_t avail = b->cap - 1 - b->len;
    size_t copy = (total < avail) ? total : avail;
    memcpy(b->data + b->len, ptr, copy);
    b->len += copy;
    b->data[b->len] = '\0';
    return total;
}

static void strip_html_to_buf(const char *raw, char *out, size_t max_len) {
    size_t w = 0;
    int in_tag = 0;
    int last_space = 0;

    for (const char *p = raw; *p && w + 1 < max_len; p++) {
        if (*p == '<') {
            in_tag = 1;
            continue;
        }
        if (*p == '>') {
            in_tag = 0;
            if (!last_space && w + 1 < max_len) {
                out[w++] = ' ';
                last_space = 1;
            }
            continue;
        }
        if (in_tag) {
            continue;
        }
        if (*p == '\r') {
            continue;
        }
        if (*p == ' ' || *p == '\t') {
            if (!last_space) {
                out[w++] = ' ';
                last_space = 1;
            }
        } else if (*p == '\n') {
            if (!last_space) {
                out[w++] = '\n';
                last_space = 1;
            }
        } else {
            out[w++] = *p;
            last_space = 0;
        }
    }
    out[w] = '\0';
}

int web_fetch_text(const char *url, char *out_buf, size_t max_len) {
    if (!url || !*url || !out_buf || max_len == 0) {
        return -1;
    }
    out_buf[0] = '\0';

    WebBuf wb;
    wb.cap = 8192;
    wb.len = 0;
    wb.data = malloc(wb.cap);
    if (!wb.data) {
        return -1;
    }
    wb.data[0] = '\0';

    CURL *curl = curl_easy_init();
    if (!curl) {
        free(wb.data);
        return -1;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "kernrag/2.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wb);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || wb.len == 0) {
        free(wb.data);
        return -1;
    }

    strip_html_to_buf(wb.data, out_buf, max_len);
    free(wb.data);
    return 0;
}

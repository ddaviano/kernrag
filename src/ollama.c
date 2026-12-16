#define _POSIX_C_SOURCE 200809L
#include "../include/ollama.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} DynBuf;

typedef struct {
    DynBuf line_buf;
    OllamaStreamCallback on_token;
    void *user_data;
    int aborted;
} StreamCtx;

static int dynbuf_init(DynBuf *b, size_t initial_cap) {
    b->data = malloc(initial_cap);
    if (!b->data) {
        return -1;
    }
    b->data[0] = '\0';
    b->len = 0;
    b->cap = initial_cap;
    return 0;
}

static int dynbuf_append(DynBuf *b, const char *str, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t new_cap = b->cap * 2;
        while (new_cap < b->len + n + 1) {
            new_cap *= 2;
        }
        char *tmp = realloc(b->data, new_cap);
        if (!tmp) {
            return -1;
        }
        b->data = tmp;
        b->cap = new_cap;
    }
    memcpy(b->data + b->len, str, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static int dynbuf_append_json_escaped(DynBuf *b, const char *str) {
    for (const char *p = str; *p; p++) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
            case '"':
                if (dynbuf_append(b, "\\\"", 2) != 0) return -1;
                break;
            case '\\':
                if (dynbuf_append(b, "\\\\", 2) != 0) return -1;
                break;
            case '\n':
                if (dynbuf_append(b, "\\n", 2) != 0) return -1;
                break;
            case '\r':
                if (dynbuf_append(b, "\\r", 2) != 0) return -1;
                break;
            case '\t':
                if (dynbuf_append(b, "\\t", 2) != 0) return -1;
                break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    int w = snprintf(esc, sizeof(esc), "\\u%04x", c);
                    if (dynbuf_append(b, esc, (size_t)w) != 0) return -1;
                } else {
                    if (dynbuf_append(b, (const char *)p, 1) != 0) return -1;
                }
                break;
        }
    }
    return 0;
}

static char *extract_json_response(const char *json) {
    const char *key = "\"response\":\"";
    const char *start = strstr(json, key);
    if (!start) {
        return NULL;
    }
    start += strlen(key);

    DynBuf out;
    if (dynbuf_init(&out, 64) != 0) {
        return NULL;
    }

    for (const char *p = start; *p; p++) {
        if (*p == '\\' && *(p + 1)) {
            p++;
            switch (*p) {
                case 'n':  dynbuf_append(&out, "\n", 1); break;
                case 'r':  dynbuf_append(&out, "\r", 1); break;
                case 't':  dynbuf_append(&out, "\t", 1); break;
                case '"':  dynbuf_append(&out, "\"", 1); break;
                case '\\': dynbuf_append(&out, "\\", 1); break;
                case 'u': {
                    unsigned int cp = 0;
                    if (sscanf(p + 1, "%4x", &cp) == 1) {
                        if (cp < 0x80) {
                            char ch = (char)cp;
                            dynbuf_append(&out, &ch, 1);
                        }
                        p += 4;
                    }
                    break;
                }
                default:   dynbuf_append(&out, p, 1); break;
            }
        } else if (*p == '"') {
            break;
        } else {
            dynbuf_append(&out, p, 1);
        }
    }

    return out.data;
}

static size_t curl_stream_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    StreamCtx *ctx = (StreamCtx *)userdata;

    if (dynbuf_append(&ctx->line_buf, ptr, total) != 0) {
        return 0;
    }

    char *nl;
    while ((nl = strchr(ctx->line_buf.data, '\n')) != NULL) {
        *nl = '\0';
        char *token = extract_json_response(ctx->line_buf.data);
        if (token) {
            int rc = ctx->on_token(token, ctx->user_data);
            free(token);
            if (rc != 0) {
                ctx->aborted = 1;
                return 0;
            }
        }

        size_t consumed = (size_t)(nl - ctx->line_buf.data) + 1;
        size_t rem = ctx->line_buf.len - consumed;
        memmove(ctx->line_buf.data, nl + 1, rem + 1);
        ctx->line_buf.len = rem;
    }

    return total;
}

static int ollama_run_prompt(const char *host,
                             const char *model,
                             const char *sys_intro,
                             const char *question,
                             const ChatTurn *history,
                             int history_count,
                             const CodeChunk *chunks,
                             int chunk_count,
                             OllamaStreamCallback on_token,
                             void *user_data) {
    if (!host || !model || !question || !on_token) {
        return -1;
    }

    DynBuf prompt;
    if (dynbuf_init(&prompt, 2048) != 0) {
        return -1;
    }

    dynbuf_append(&prompt, sys_intro, strlen(sys_intro));

    for (int i = 0; i < chunk_count; i++) {
        char header[640];
        int w = snprintf(header, sizeof(header), "--- File: %s (lines %d-%d) ---\n",
                         chunks[i].filepath, chunks[i].start_line, chunks[i].end_line);
        if (w > 0) {
            dynbuf_append(&prompt, header, (size_t)w);
        }
        dynbuf_append(&prompt, chunks[i].content, strlen(chunks[i].content));
        dynbuf_append(&prompt, "\n\n", 2);
    }

    if (history && history_count > 0) {
        const char *hist_hdr = "=== Previous Conversation History ===\n";
        dynbuf_append(&prompt, hist_hdr, strlen(hist_hdr));
        for (int i = 0; i < history_count; i++) {
            if (history[i].user_msg) {
                dynbuf_append(&prompt, "User: ", 6);
                dynbuf_append(&prompt, history[i].user_msg, strlen(history[i].user_msg));
                dynbuf_append(&prompt, "\n", 1);
            }
            if (history[i].ai_msg) {
                dynbuf_append(&prompt, "Assistant: ", 11);
                dynbuf_append(&prompt, history[i].ai_msg, strlen(history[i].ai_msg));
                dynbuf_append(&prompt, "\n\n", 2);
            }
        }
    }

    const char *inst_hdr = "Instruction: ";
    dynbuf_append(&prompt, inst_hdr, strlen(inst_hdr));
    dynbuf_append(&prompt, question, strlen(question));

    DynBuf payload;
    if (dynbuf_init(&payload, prompt.len + 256) != 0) {
        free(prompt.data);
        return -1;
    }

    dynbuf_append(&payload, "{\"model\":\"", 10);
    dynbuf_append_json_escaped(&payload, model);
    dynbuf_append(&payload, "\",\"prompt\":\"", 12);
    dynbuf_append_json_escaped(&payload, prompt.data);
    dynbuf_append(&payload, "\",\"stream\":true}", 16);
    free(prompt.data);

    char url[512];
    snprintf(url, sizeof(url), "%s/api/generate", host);

    StreamCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    if (dynbuf_init(&ctx.line_buf, 1024) != 0) {
        free(payload.data);
        return -1;
    }
    ctx.on_token = on_token;
    ctx.user_data = user_data;

    CURL *curl = curl_easy_init();
    if (!curl) {
        free(payload.data);
        free(ctx.line_buf.data);
        return -1;
    }

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.data);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_stream_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);

    CURLcode res = curl_easy_perform(curl);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    free(payload.data);
    free(ctx.line_buf.data);

    if (res != CURLE_OK && !ctx.aborted) {
        return -1;
    }
    return 0;
}

static const char *resolve_role_prompt(const char *role) {
    if (role && strcmp(role, "sec") == 0) {
        return
            "You are a Senior Offensive & Defensive Security Researcher (Reverse Engineering, Binary Exploitation, AppSec).\n"
            "Analyze code snippets, disassembly, or command output to identify memory vulnerabilities (buffer overflow, UAF, integer overflow, format string), logic bugs, and sharp technical mitigation steps.\n\n";
    }
    if (role && strcmp(role, "ops") == 0) {
        return
            "You are a Senior Linux Kernel, Systems & DevOps Engineer.\n"
            "Analyze system logs, compilation errors, kernel/systemd/Wayland configurations, and provide root causes along with concrete fix commands.\n\n";
    }
    if (role && strcmp(role, "arch") == 0) {
        return
            "You are a Principal Software Architect & First-Principles Mentor.\n"
            "Explain architecture, memory/data flow, design trade-offs, and implementation steps in a structured and clear manner.\n\n";
    }
    return
        "You are a versatile Senior Systems & Full-Stack Software Engineer (C/C++, Linux Kernel, Python, Rust, Go, JS/TS, Lua, Shell).\n"
        "Answer questions concisely, accurately, and technically based on the code snippets, command output, and conversation history below.\n\n";
}

int ollama_ask_stream(const char *host,
                      const char *model,
                      const char *role,
                      const char *question,
                      const ChatTurn *history,
                      int history_count,
                      const CodeChunk *chunks,
                      int chunk_count,
                      OllamaStreamCallback on_token,
                      void *user_data) {
    const char *sys_intro = resolve_role_prompt(role);
    return ollama_run_prompt(host, model, sys_intro, question, history, history_count,
                             chunks, chunk_count, on_token, user_data);
}

int ollama_fix_stream(const char *host,
                      const char *model,
                      const char *instruction,
                      const ChatTurn *history,
                      int history_count,
                      const CodeChunk *chunks,
                      int chunk_count,
                      OllamaStreamCallback on_token,
                      void *user_data) {
    const char *fix_intro =
        "You are a senior engineer who writes, adds, and fixes source code.\n"
        "You MUST apply the requested changes using the following tag format (WITHOUT ```):\n\n"
        "Example 1 (Modifying existing lines):\n"
        "<<<FILE: src/example.c>>>\n"
        "<<<SEARCH>>>\n"
        "int x = 10;\n"
        "<<<REPLACE>>>\n"
        "int x = 20;\n"
        "<<<END>>>\n\n"
        "Example 2 (Adding a function, comment, or new lines using original anchor lines):\n"
        "<<<FILE: src/example.c>>>\n"
        "<<<SEARCH>>>\n"
        "int main(void) {\n"
        "<<<REPLACE>>>\n"
        "// Main application entry point\n"
        "int main(void) {\n"
        "<<<END>>>\n\n"
        "Strict rules:\n"
        "1. ALWAYS output at least one <<<FILE: ...>>>, <<<SEARCH>>>, <<<REPLACE>>>, and <<<END>>> block.\n"
        "2. When asked to ADD code/functions/comments in multiple places, output separate <<<SEARCH>>>/<<<REPLACE>>> blocks for each location.\n"
        "3. The <<<SEARCH>>> content must be 100% character-for-character identical to the original code snippet below.\n"
        "4. Do not wrap tags with ```.\n\n";
    return ollama_run_prompt(host, model, fix_intro, instruction, history, history_count,
                             chunks, chunk_count, on_token, user_data);
}

int ollama_newfile_stream(const char *host,
                          const char *model,
                          const char *target_filepath,
                          const char *instruction,
                          const ChatTurn *history,
                          int history_count,
                          const CodeChunk *chunks,
                          int chunk_count,
                          OllamaStreamCallback on_token,
                          void *user_data) {
    char new_intro[1024];
    snprintf(new_intro, sizeof(new_intro),
             "You are a senior engineer creating a new source code file from scratch.\n"
             "Use the project context below as a reference for style and dependencies.\n"
             "Output the complete file contents using the EXACT format below (WITHOUT ```):\n\n"
             "<<<NEWFILE: %s>>>\n"
             "full new file contents here\n"
             "<<<END>>>\n\n"
             "Strict rules:\n"
             "1. Write complete, ready-to-compile/execute code with no '...' placeholders.\n"
             "2. Do not wrap the file contents with ```.\n\n",
             target_filepath);
    return ollama_run_prompt(host, model, new_intro, instruction, history, history_count,
                             chunks, chunk_count, on_token, user_data);
}

int ollama_agent_stream(const char *host,
                        const char *model,
                        const char *goal,
                        const ChatTurn *history,
                        int history_count,
                        const CodeChunk *chunks,
                        int chunk_count,
                        OllamaStreamCallback on_token,
                        void *user_data) {
    const char *agent_intro =
        "You are an Autonomous Multi-File Software Engineering Agent.\n"
        "DO NOT use markdown ``` blocks. You MUST write changes only using the EXACT tags as shown below:\n\n"
        "<<<NEWFILE: include/example.h>>>\n"
        "#ifndef EXAMPLE_H\n"
        "#define EXAMPLE_H\n"
        "#define VERSION \"1.0\"\n"
        "#endif\n"
        "<<<END>>>\n\n"
        "<<<FILE: src/main.c>>>\n"
        "<<<SEARCH>>>\n"
        "#include <stdio.h>\n"
        "<<<REPLACE>>>\n"
        "#include <stdio.h>\n"
        "#include \"../include/example.h\"\n"
        "<<<END>>>\n\n"
        "<<<RUN: make>>>\n\n"
        "Strict rules:\n"
        "1. The <<<SEARCH>>> content must be 100% character-for-character identical to the original code below.\n"
        "2. Do not wrap code with ```.\n\n";
    return ollama_run_prompt(host, model, agent_intro, goal, history, history_count,
                             chunks, chunk_count, on_token, user_data);
}

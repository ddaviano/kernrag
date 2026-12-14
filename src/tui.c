#define _POSIX_C_SOURCE 200809L
#include "../include/tui.h"
#include "../include/chunker.h"
#include "../include/git.h"
#include "../include/ollama.h"
#include "../include/patcher.h"
#include "../include/web.h"

#include <ctype.h>
#include <locale.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_HISTORY_TURNS 6
#define MAX_CMD_HISTORY 32

typedef struct {
    char *text;
    size_t len;
    size_t cap;
} ChatLog;

typedef struct {
    WINDOW *chat_win;
    WINDOW *ctx_win;
    WINDOW *input_win;
    ChatLog log;
    ChatLog last_ai_reply;
    ChatTurn history[MAX_HISTORY_TURNS];
    int history_count;
    char cmd_hist[MAX_CMD_HISTORY][512];
    int cmd_hist_count;
    int cmd_hist_pos;
    PatchTransaction tx;
    CodeChunk *chunks;
    int chunk_count;
    int selected_chunk;
    int chat_scroll;
    int ctx_scroll;
    char repo_dir[256];
    char model[128];
    char role[32];
    int total_indexed;
    int abort_stream;
    int capture_reply;
} TuiState;

static void chat_init(ChatLog *c) {
    c->cap = 4096;
    c->len = 0;
    c->text = malloc(c->cap);
    if (c->text) {
        c->text[0] = '\0';
    }
}

static void chat_clear_buf(ChatLog *c) {
    if (c->text) {
        c->len = 0;
        c->text[0] = '\0';
    }
}

static void chat_append(ChatLog *c, const char *s) {
    if (!c->text || !s) {
        return;
    }
    size_t n = strlen(s);
    if (c->len + n + 1 > c->cap) {
        while (c->len + n + 1 > c->cap) {
            c->cap *= 2;
        }
        char *tmp = realloc(c->text, c->cap);
        if (!tmp) {
            return;
        }
        c->text = tmp;
    }
    memcpy(c->text + c->len, s, n);
    c->len += n;
    c->text[c->len] = '\0';
}

static void cmd_history_push(TuiState *st, const char *cmd) {
    if (!cmd || !*cmd) {
        return;
    }
    if (st->cmd_hist_count > 0 &&
        strcmp(st->cmd_hist[st->cmd_hist_count - 1], cmd) == 0) {
        st->cmd_hist_pos = st->cmd_hist_count;
        return;
    }
    if (st->cmd_hist_count == MAX_CMD_HISTORY) {
        memmove(st->cmd_hist[0], st->cmd_hist[1],
                (MAX_CMD_HISTORY - 1) * sizeof(st->cmd_hist[0]));
        st->cmd_hist_count--;
    }
    snprintf(st->cmd_hist[st->cmd_hist_count], sizeof(st->cmd_hist[0]), "%s", cmd);
    st->cmd_hist_count++;
    st->cmd_hist_pos = st->cmd_hist_count;
}

static void history_push(TuiState *st, const char *user_msg, const char *ai_msg) {
    if (!user_msg || !ai_msg || !*ai_msg) {
        return;
    }
    if (st->history_count == MAX_HISTORY_TURNS) {
        free(st->history[0].user_msg);
        free(st->history[0].ai_msg);
        memmove(&st->history[0], &st->history[1],
                (MAX_HISTORY_TURNS - 1) * sizeof(ChatTurn));
        st->history_count--;
    }
    st->history[st->history_count].user_msg = strdup(user_msg);
    st->history[st->history_count].ai_msg = strdup(ai_msg);
    st->history_count++;
}

static void history_clear(TuiState *st) {
    for (int i = 0; i < st->history_count; i++) {
        free(st->history[i].user_msg);
        free(st->history[i].ai_msg);
        st->history[i].user_msg = NULL;
        st->history[i].ai_msg = NULL;
    }
    st->history_count = 0;
}

static char *format_numbered_code(const char *code, int start_line) {
    if (!code) {
        return strdup("");
    }
    size_t len = strlen(code);
    char *out = malloc(len * 2 + 256);
    if (!out) {
        return strdup(code);
    }

    size_t pos = 0;
    int line_no = start_line;
    const char *p = code;

    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t seg_len = nl ? (size_t)(nl - p + 1) : strlen(p);
        int w = snprintf(out + pos, 32, "%4d | ", line_no++);
        if (w > 0) {
            pos += (size_t)w;
        }
        memcpy(out + pos, p, seg_len);
        pos += seg_len;
        p += seg_len;
    }
    out[pos] = '\0';
    return out;
}

static int compute_wrap_step(const char *p, int inner_w, int word_wrap) {
    int count = 0;
    int last_space = -1;
    while (p[count] && p[count] != '\n' && count < inner_w) {
        if (word_wrap && p[count] == ' ') {
            last_space = count;
        }
        count++;
    }
    if (p[count] == '\n') {
        return count + 1;
    }
    if (p[count] == '\0') {
        return count;
    }
    if (word_wrap && last_space > 0) {
        return last_space + 1;
    }
    return count;
}

static int count_wrapped_lines(const char *text, int inner_w, int word_wrap) {
    if (!text || !*text || inner_w <= 1) {
        return 0;
    }
    int total_lines = 0;
    const char *p = text;
    while (*p) {
        int step = compute_wrap_step(p, inner_w, word_wrap);
        if (step <= 0) {
            break;
        }
        total_lines++;
        p += step;
    }
    return total_lines;
}

static int is_code_keyword(const char *tok, size_t len) {
    static const char *kw[] = {
        "int", "char", "void", "size_t", "const", "static", "struct", "typedef",
        "return", "if", "else", "while", "for", "switch", "case", "break", "continue",
        "def", "class", "import", "from", "fn", "let", "mut", "pub", "func"
    };
    size_t n = sizeof(kw) / sizeof(kw[0]);
    for (size_t i = 0; i < n; i++) {
        if (strlen(kw[i]) == len && strncmp(tok, kw[i], len) == 0) {
            return 1;
        }
    }
    return 0;
}

static void render_code_line_highlighted(WINDOW *win, int draw_y, int inner_w, const char *line, int print_len) {
    int draw_x = 1;
    int in_string = 0;
    int in_comment = 0;

    for (int i = 0; i < print_len && draw_x <= inner_w; i++) {
        if (i < 7) {
            wattron(win, COLOR_PAIR(4));
            mvwaddch(win, draw_y, draw_x++, (unsigned char)line[i]);
            wattroff(win, COLOR_PAIR(4));
            continue;
        }

        if (!in_string && !in_comment &&
            ((line[i] == '/' && i + 1 < print_len && line[i + 1] == '/') || line[i] == '#')) {
            in_comment = 1;
        }

        if (in_comment) {
            wattron(win, COLOR_PAIR(4));
            mvwaddch(win, draw_y, draw_x++, (unsigned char)line[i]);
            wattroff(win, COLOR_PAIR(4));
            continue;
        }

        if (line[i] == '"' && (i == 0 || line[i - 1] != '\\')) {
            wattron(win, COLOR_PAIR(5));
            mvwaddch(win, draw_y, draw_x++, '"');
            wattroff(win, COLOR_PAIR(5));
            in_string = !in_string;
            continue;
        }

        if (in_string) {
            wattron(win, COLOR_PAIR(5));
            mvwaddch(win, draw_y, draw_x++, (unsigned char)line[i]);
            wattroff(win, COLOR_PAIR(5));
            continue;
        }

        if (line[i] == '\t') {
            int spaces = 4 - ((draw_x - 1) % 4);
            for (int s = 0; s < spaces && draw_x <= inner_w; s++) {
                mvwaddch(win, draw_y, draw_x++, ' ');
            }
            continue;
        }

        if (isalpha((unsigned char)line[i]) || line[i] == '_') {
            int start = i;
            while (i < print_len && (isalnum((unsigned char)line[i]) || line[i] == '_')) {
                i++;
            }
            size_t tok_len = (size_t)(i - start);
            int kw = is_code_keyword(line + start, tok_len);
            if (kw) {
                wattron(win, COLOR_PAIR(3) | A_BOLD);
            }
            for (int k = start; k < i && draw_x <= inner_w; k++) {
                mvwaddch(win, draw_y, draw_x++, (unsigned char)line[k]);
            }
            if (kw) {
                wattroff(win, COLOR_PAIR(3) | A_BOLD);
            }
            i--;
        } else {
            mvwaddch(win, draw_y, draw_x++, (unsigned char)line[i]);
        }
    }
}

static void draw_text_panel(WINDOW *win, const char *text, int *scroll_offset, int word_wrap, int highlight_code) {
    int max_y, max_x;
    getmaxyx(win, max_y, max_x);
    int inner_w = max_x - 2;
    int inner_h = max_y - 2;
    if (inner_w <= 1 || inner_h <= 1 || !text || !*text) {
        return;
    }

    int total_lines = count_wrapped_lines(text, inner_w, word_wrap);
    int max_scroll = total_lines - inner_h;
    if (max_scroll < 0) {
        max_scroll = 0;
    }
    if (*scroll_offset > max_scroll) {
        *scroll_offset = max_scroll;
    }
    if (*scroll_offset < 0) {
        *scroll_offset = 0;
    }

    int start_line = total_lines - inner_h - *scroll_offset;
    if (start_line < 0) {
        start_line = 0;
    }

    int cur_line = 0;
    int draw_y = 1;
    const char *p = text;

    while (*p && draw_y <= inner_h) {
        int step = compute_wrap_step(p, inner_w, word_wrap);
        if (step <= 0) {
            break;
        }

        if (cur_line >= start_line) {
            int print_len = step;
            while (print_len > 0 && (p[print_len - 1] == '\n' || p[print_len - 1] == '\r')) {
                print_len--;
            }
            if (highlight_code) {
                render_code_line_highlighted(win, draw_y, inner_w, p, print_len);
            } else {
                int draw_x = 1;
                for (int i = 0; i < print_len && draw_x <= inner_w; i++) {
                    if (p[i] == '\t') {
                        int spaces = 4 - ((draw_x - 1) % 4);
                        for (int s = 0; s < spaces && draw_x <= inner_w; s++) {
                            mvwaddch(win, draw_y, draw_x++, ' ');
                        }
                    } else {
                        mvwaddch(win, draw_y, draw_x++, (unsigned char)p[i]);
                    }
                }
            }
            draw_y++;
        }

        cur_line++;
        p += step;
    }
}

static void render_ui(TuiState *st, const char *input_buf, const char *status_msg) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    if (rows < 10 || cols < 40) {
        clear();
        mvprintw(0, 0, "Perbesar ukuran jendela terminal...");
        refresh();
        return;
    }

    int header_h = 1;
    int input_h = 3;
    int footer_h = 1;
    int main_h = rows - header_h - input_h - footer_h;
    int left_w = (cols * 58) / 100;
    int right_w = cols - left_w;

    wresize(st->chat_win, main_h, left_w);
    mvwin(st->chat_win, header_h, 0);

    wresize(st->ctx_win, main_h, right_w);
    mvwin(st->ctx_win, header_h, left_w);

    wresize(st->input_win, input_h, cols);
    mvwin(st->input_win, header_h + main_h, 0);

    attron(COLOR_PAIR(1) | A_BOLD);
    mvhline(0, 0, ' ', cols);
    mvprintw(0, 1, "KERNRAG v2.0 | Role: %s | Chunks: %d | Mem: %d/%d | Model: %s",
             st->role, st->total_indexed, st->history_count, MAX_HISTORY_TURNS, st->model);
    attroff(COLOR_PAIR(1) | A_BOLD);

    werase(st->chat_win);
    wattron(st->chat_win, COLOR_PAIR(3));
    box(st->chat_win, 0, 0);
    mvwprintw(st->chat_win, 0, 2, " Chat & Autonomous Agent ");
    wattroff(st->chat_win, COLOR_PAIR(3));
    draw_text_panel(st->chat_win, st->log.text, &st->chat_scroll, 1, 0);

    werase(st->ctx_win);
    wattron(st->ctx_win, COLOR_PAIR(2));
    box(st->ctx_win, 0, 0);
    if (st->chunk_count > 0) {
        CodeChunk *cur = &st->chunks[st->selected_chunk];
        mvwprintw(st->ctx_win, 0, 2, " Konteks [%d/%d]: %s:%d-%d ",
                  st->selected_chunk + 1, st->chunk_count,
                  cur->filepath, cur->start_line, cur->end_line);
        wattroff(st->ctx_win, COLOR_PAIR(2));
        char *numbered = format_numbered_code(cur->content, cur->start_line);
        draw_text_panel(st->ctx_win, numbered, &st->ctx_scroll, 0, 1);
        free(numbered);
    } else {
        mvwprintw(st->ctx_win, 0, 2, " Konteks Kode (0 chunk) ");
        wattroff(st->ctx_win, COLOR_PAIR(2));
        mvwprintw(st->ctx_win, 2, 2, "/agent <tugas> | /new <file> <desc> | /add | /fix");
        mvwprintw(st->ctx_win, 3, 2, "/diff | /commit | /fetch <url> | /export | /run");
    }

    werase(st->input_win);
    wattron(st->input_win, COLOR_PAIR(3));
    box(st->input_win, 0, 0);
    mvwprintw(st->input_win, 0, 2, " Prompt (/agent, /new, /add, /fix, /diff, /commit, /fetch, /export, /run) ");
    wattroff(st->input_win, COLOR_PAIR(3));
    mvwprintw(st->input_win, 1, 2, "> %s", input_buf);

    attron(COLOR_PAIR(2));
    mvhline(rows - 1, 0, ' ', cols);
    mvprintw(rows - 1, 1, "%s", status_msg);
    attroff(COLOR_PAIR(2));

    refresh();
    wrefresh(st->chat_win);
    wrefresh(st->ctx_win);
    wrefresh(st->input_win);
    move(header_h + main_h + 1, 4 + (int)strlen(input_buf));
}

static int tui_stream_token_cb(const char *token, void *user_data) {
    TuiState *st = (TuiState *)user_data;
    chat_append(&st->log, token);
    if (st->capture_reply) {
        chat_append(&st->last_ai_reply, token);
    }
    st->chat_scroll = 0;
    render_ui(st, "", "[Streaming...] Tekan Esc untuk batal");

    nodelay(stdscr, TRUE);
    int ch = getch();
    nodelay(stdscr, FALSE);
    if (ch == 27) {
        st->abort_stream = 1;
        return -1;
    }
    return 0;
}

static void reset_context_chunks(TuiState *st) {
    db_free_results(st->chunks, st->chunk_count);
    st->chunks = NULL;
    st->chunk_count = 0;
    st->selected_chunk = 0;
    st->ctx_scroll = 0;
}

static void run_index(TuiState *st, RagDB *db, const char *dir) {
    const char *target = (dir && *dir) ? dir : st->repo_dir;

    if (db_clear(db) != 0) {
        chat_append(&st->log, "[Error] Gagal membersihkan database.\n\n");
        return;
    }
    sqlite3_exec(db->conn, "BEGIN TRANSACTION;", NULL, NULL, NULL);
    if (chunker_scan_dir(target, db_insert_callback, db) != 0) {
        sqlite3_exec(db->conn, "ROLLBACK;", NULL, NULL, NULL);
        chat_append(&st->log, "[Error] Gagal memindai direktori.\n\n");
        return;
    }
    sqlite3_exec(db->conn, "COMMIT;", NULL, NULL, NULL);

    if (target != st->repo_dir) {
        snprintf(st->repo_dir, sizeof(st->repo_dir), "%s", target);
    }
    st->total_indexed = db->inserted_count;

    char msg[512];
    snprintf(msg, sizeof(msg), "[Sistem] Berhasil mengindeks %d chunk dari '%s'.\n\n",
             st->total_indexed, st->repo_dir);
    chat_append(&st->log, msg);
}

static void open_in_neovim(TuiState *st, RagDB *db) {
    if (st->chunk_count <= 0) {
        chat_append(&st->log, "[Editor] Belum ada file aktif di panel konteks.\n\n");
        return;
    }
    CodeChunk *cur = &st->chunks[st->selected_chunk];
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "nvim +%d \"%s\"", cur->start_line, cur->filepath);

    def_prog_mode();
    endwin();
    int rc = system(cmd);
    (void)rc;
    reset_prog_mode();
    refresh();

    run_index(st, db, st->repo_dir);
    char saved_path[512];
    snprintf(saved_path, sizeof(saved_path), "%s", cur->filepath);
    reset_context_chunks(st);
    db_search_file(db, saved_path, 10, &st->chunks, &st->chunk_count);
}

static void handle_export_command(TuiState *st, const char *arg) {
    char filename[256];
    while (*arg == ' ') {
        arg++;
    }
    if (*arg) {
        snprintf(filename, sizeof(filename), "%s", arg);
    } else {
        time_t now = time(NULL);
        struct tm *tm_info = localtime(&now);
        strftime(filename, sizeof(filename), "kernrag_session_%Y%m%d_%H%M%S.md", tm_info);
    }

    FILE *fp = fopen(filename, "w");
    if (!fp) {
        chat_append(&st->log, "[Export Gagal] Tidak dapat membuat file sesi.\n\n");
        return;
    }
    fprintf(fp, "# KernRAG Session Log\n\n```\n%s\n```\n", st->log.text ? st->log.text : "");
    fclose(fp);

    char msg[512];
    snprintf(msg, sizeof(msg), "[Export] Log sesi tersimpan ke '%s'.\n\n", filename);
    chat_append(&st->log, msg);
}

static void handle_fetch_command(TuiState *st, const char *url) {
    while (*url == ' ') {
        url++;
    }
    if (!*url) {
        chat_append(&st->log, "[Fetch] Format: /fetch https://contoh.com/docs\n\n");
        return;
    }

    render_ui(st, "", "Mengunduh konten halaman web...");
    char *web_text = malloc(16384);
    if (!web_text) {
        return;
    }

    if (web_fetch_text(url, web_text, 16384) == 0) {
        char info[512];
        snprintf(info, sizeof(info),
                 "[Fetch] Berhasil mengambil %zu karakter dari '%s' dan menyimpannya ke memori chat.\n\n",
                 strlen(web_text), url);
        chat_append(&st->log, info);

        char user_rec[640];
        snprintf(user_rec, sizeof(user_rec), "Referensi dokumentasi dari URL: %s", url);
        history_push(st, user_rec, web_text);
    } else {
        chat_append(&st->log, "[Fetch Gagal] Tidak dapat mengambil konten URL tersebut.\n\n");
    }
    free(web_text);
}

static void handle_commit_command(TuiState *st) {
    char diff_buf[8192];
    git_get_diff(diff_buf, sizeof(diff_buf));
    if (diff_buf[0] == '\0') {
        chat_append(&st->log, "[Git] Tidak ada perubahan file untuk di-commit.\n\n");
        return;
    }

    chat_clear_buf(&st->last_ai_reply);
    st->capture_reply = 1;
    st->abort_stream = 0;

    chat_append(&st->log, "AI   > ");
    render_ui(st, "", "Membuat pesan commit dari git diff...");

    const char *prompt =
        "Berdasarkan riwayat git diff sebelumnya, buat 1 baris pesan commit konvensional "
        "(contoh: feat: tambah modul web fetcher) tanpa penjelasan tambahan dan tanpa tanda kutip.";
    history_push(st, "Output git diff saat ini:", diff_buf);

    ollama_ask_stream("http://localhost:11434", st->model, "dev", prompt,
                      st->history, st->history_count,
                      NULL, 0, tui_stream_token_cb, st);
    st->capture_reply = 0;
    chat_append(&st->log, "\n\n");

    char confirm[640];
    snprintf(confirm, sizeof(confirm),
             "[Git Commit] Eksekusi commit dengan pesan di atas? Tekan [y] untuk commit, [n] untuk batal");
    render_ui(st, "", confirm);

    int ans = getch();
    if (ans == 'y' || ans == 'Y') {
        char git_log[2048];
        if (git_commit_all(st->last_ai_reply.text, git_log, sizeof(git_log)) == 0) {
            chat_append(&st->log, "[Git] Commit berhasil:\n");
            chat_append(&st->log, git_log);
            chat_append(&st->log, "\n");
        } else {
            chat_append(&st->log, "[Git Gagal]\n");
            chat_append(&st->log, git_log);
            chat_append(&st->log, "\n");
        }
    } else {
        chat_append(&st->log, "[Git] Commit dibatalkan.\n\n");
    }
}

static void handle_agent_command(TuiState *st, RagDB *db, const char *goal) {
    chat_append(&st->log, "Agent> ");
    chat_append(&st->log, goal);
    chat_append(&st->log, "\n\n");

    reset_context_chunks(st);
    db_search(db, goal, 6, &st->chunks, &st->chunk_count);
    if (st->chunk_count == 0) {
        db_get_fallback(db, 6, &st->chunks, &st->chunk_count);
    }

    chat_clear_buf(&st->last_ai_reply);
    st->capture_reply = 1;
    st->abort_stream = 0;

    chat_append(&st->log, "AI   > ");
    render_ui(st, "", "Agent menyusun rencana & eksekusi multi-file...");

    int rc = ollama_agent_stream("http://localhost:11434", st->model, goal,
                                 st->history, st->history_count,
                                 st->chunks, st->chunk_count, tui_stream_token_cb, st);
    st->capture_reply = 0;

    if (st->abort_stream || rc != 0) {
        chat_append(&st->log, "\n[Agent] Dihentikan.\n\n");
        return;
    }
    chat_append(&st->log, "\n\n");

    render_ui(st, "", "[Agent] Terapkan seluruh aksi (file baru, patch, perintah) di atas? [y/N]");
    int ans = getch();
    if (ans != 'y' && ans != 'Y') {
        chat_append(&st->log, "[Agent] Eksekusi dibatalkan.\n\n");
        return;
    }

    int actions = 0;
    const char *nf_cursor = st->last_ai_reply.text;
    while ((nf_cursor = strstr(nf_cursor, "<<<NEWFILE:")) != NULL) {
        char created[512] = {0};
        if (patcher_create_new_file(nf_cursor, NULL, created, sizeof(created)) == 0) {
            char msg[640];
            snprintf(msg, sizeof(msg), "[Agent] File baru dibuat: %s\n", created);
            chat_append(&st->log, msg);
            actions++;
        }
        nf_cursor += 11;
    }

    if (strstr(st->last_ai_reply.text, "<<<SEARCH>>>")) {
        int count = 0;
        if (patcher_apply_transaction(st->last_ai_reply.text, NULL, &st->tx, &count) == 0) {
            char msg[640];
            snprintf(msg, sizeof(msg), "[Agent] Menerapkan %d blok patch kode.\n", count);
            chat_append(&st->log, msg);
            actions += count;
        }
    }

    const char *run_tag = strstr(st->last_ai_reply.text, "<<<RUN:");
    if (run_tag) {
        run_tag += 7;
        while (*run_tag == ' ') run_tag++;
        const char *run_end = strstr(run_tag, ">>>");
        if (run_end) {
            char cmd[512];
            size_t clen = (size_t)(run_end - run_tag);
            if (clen > 0 && clen < sizeof(cmd)) {
                memcpy(cmd, run_tag, clen);
                cmd[clen] = '\0';
                char out_log[4096];
                int crc = patcher_run_cmd(cmd, out_log, sizeof(out_log));
                char msg[640];
                snprintf(msg, sizeof(msg), "[Agent Run] $ %s (Exit: %d)\n", cmd, crc);
                chat_append(&st->log, msg);
                chat_append(&st->log, out_log);
                chat_append(&st->log, "\n");
                actions++;

                if (crc != 0) {
                    chat_append(&st->log, "[Agent Self-Heal] Memperbaiki error otomatis...\n\n");
                    run_index(st, db, st->repo_dir);
                    reset_context_chunks(st);
                    db_search(db, out_log, 6, &st->chunks, &st->chunk_count);
                    if (st->chunk_count == 0) {
                        db_get_fallback(db, 6, &st->chunks, &st->chunk_count);
                    }

                    char heal_prompt[4800];
                    snprintf(heal_prompt, sizeof(heal_prompt),
                             "Perintah '%s' gagal dengan error berikut:\n%s\n"
                             "Perbaiki error tersebut pada file terkait.", cmd, out_log);

                    chat_clear_buf(&st->last_ai_reply);
                    st->capture_reply = 1;
                    chat_append(&st->log, "AI   > ");
                    render_ui(st, "", "Agent self-healing...");
                    ollama_fix_stream("http://localhost:11434", st->model, heal_prompt,
                                      st->history, st->history_count,
                                      st->chunks, st->chunk_count, tui_stream_token_cb, st);
                    st->capture_reply = 0;
                    chat_append(&st->log, "\n\n");

                    char healed_file[512] = {0};
                    int heal_count = 0;
                    if (patcher_apply_all(st->last_ai_reply.text, NULL, NULL,
                                          healed_file, sizeof(healed_file), &heal_count) == 0) {
                        char verify_log[4096];
                        int vrc = patcher_run_cmd(cmd, verify_log, sizeof(verify_log));
                        char vmsg[640];
                        snprintf(vmsg, sizeof(vmsg), "[Agent Self-Heal] Re-run '%s' -> Exit: %d\n\n", cmd, vrc);
                        chat_append(&st->log, vmsg);
                    }
                }
            }
        }
    }

    if (actions > 0) {
        run_index(st, db, st->repo_dir);
        history_push(st, goal, st->last_ai_reply.text);
    } else {
        chat_append(&st->log, "[Agent] Tidak ada blok aksi valid yang dieksekusi.\n\n");
    }
}

static void handle_newfile_command(TuiState *st, RagDB *db, const char *arg) {
    while (*arg == ' ') {
        arg++;
    }
    const char *space = strchr(arg, ' ');
    if (!space) {
        chat_append(&st->log, "[Sistem] Format: /new <path/file.ext> <deskripsi isi file>\n\n");
        return;
    }

    char target_path[512];
    size_t plen = (size_t)(space - arg);
    if (plen == 0 || plen >= sizeof(target_path)) {
        return;
    }
    memcpy(target_path, arg, plen);
    target_path[plen] = '\0';

    const char *instruction = space + 1;
    while (*instruction == ' ') {
        instruction++;
    }
    if (!*instruction) {
        chat_append(&st->log, "[Sistem] Sertakan deskripsi file setelah path.\n\n");
        return;
    }

    char header[768];
    snprintf(header, sizeof(header), "New  > %s (%s)\n\n", target_path, instruction);
    chat_append(&st->log, header);

    if (st->chunk_count == 0) {
        db_get_fallback(db, 4, &st->chunks, &st->chunk_count);
    }

    chat_clear_buf(&st->last_ai_reply);
    st->capture_reply = 1;
    st->abort_stream = 0;

    chat_append(&st->log, "AI   > ");
    render_ui(st, "", "Membuat file baru...");

    int rc = ollama_newfile_stream("http://localhost:11434", st->model, target_path, instruction,
                                   st->history, st->history_count,
                                   st->chunks, st->chunk_count, tui_stream_token_cb, st);
    st->capture_reply = 0;

    if (st->abort_stream || rc != 0) {
        chat_append(&st->log, "\n[New] Dibatalkan atau gagal.\n\n");
        return;
    }
    chat_append(&st->log, "\n\n");

    char confirm_status[640];
    snprintf(confirm_status, sizeof(confirm_status),
             "[Konfirmasi] Simpan file baru '%s'? Tekan [y] untuk simpan, [n] untuk batal",
             target_path);
    render_ui(st, "", confirm_status);

    int ans = getch();
    if (ans == 'y' || ans == 'Y') {
        char created_path[512] = {0};
        if (patcher_create_new_file(st->last_ai_reply.text, target_path,
                                    created_path, sizeof(created_path)) == 0) {
            char ok_msg[640];
            snprintf(ok_msg, sizeof(ok_msg),
                     "[New] File baru '%s' berhasil dibuat dan diindeks.\n\n", created_path);
            chat_append(&st->log, ok_msg);
            run_index(st, db, st->repo_dir);
            reset_context_chunks(st);
            db_search_file(db, created_path, 10, &st->chunks, &st->chunk_count);
            history_push(st, instruction, st->last_ai_reply.text);
        } else {
            chat_append(&st->log, "[New Gagal] Format blok file dari AI tidak valid atau gagal ditulis.\n\n");
        }
    } else {
        chat_append(&st->log, "[New] Pembuatan file dibatalkan.\n\n");
    }
}

static void handle_fix_command(TuiState *st, RagDB *db, const char *instruction) {
    chat_append(&st->log, "Edit > ");
    chat_append(&st->log, instruction);
    chat_append(&st->log, "\n\n");

    if (st->chunk_count == 0) {
        db_search(db, instruction, 5, &st->chunks, &st->chunk_count);
        if (st->chunk_count == 0) {
            db_get_fallback(db, 6, &st->chunks, &st->chunk_count);
        }
    }

    chat_clear_buf(&st->last_ai_reply);
    st->capture_reply = 1;
    st->abort_stream = 0;

    chat_append(&st->log, "AI   > ");
    render_ui(st, "", "Menyusun perubahan kode...");

    int rc = ollama_fix_stream("http://localhost:11434", st->model, instruction,
                               st->history, st->history_count,
                               st->chunks, st->chunk_count, tui_stream_token_cb, st);
    st->capture_reply = 0;

    if (st->abort_stream || rc != 0) {
        chat_append(&st->log, "\n[Edit] Dibatalkan atau gagal.\n\n");
        return;
    }
    chat_append(&st->log, "\n\n");

    if (!strstr(st->last_ai_reply.text, "<<<SEARCH>>>") ||
        !strstr(st->last_ai_reply.text, "<<<REPLACE>>>")) {
        chat_append(&st->log, "[Patch] AI tidak menghasilkan blok <<<SEARCH>>>/<<<REPLACE>>>.\n\n");
        return;
    }

    const char *active_file = (st->chunk_count > 0) ? st->chunks[st->selected_chunk].filepath : NULL;
    char confirm_status[640];
    snprintf(confirm_status, sizeof(confirm_status),
             "[Konfirmasi] Terapkan patch ke '%s'? Tekan [y] untuk simpan, [n] untuk batal",
             active_file ? active_file : "file target");
    render_ui(st, "", confirm_status);

    int ans = getch();
    if (ans == 'y' || ans == 'Y') {
        char patched_file[512] = {0};
        if (active_file) snprintf(patched_file, sizeof(patched_file), "%s", active_file);
        int applied_count = 0;
        int apply_rc = patcher_apply_transaction(st->last_ai_reply.text, active_file,
                                                 &st->tx, &applied_count);
        if (apply_rc == 0) {
            if (!patched_file[0] && st->tx.count > 0) {
                snprintf(patched_file, sizeof(patched_file), "%s", st->tx.items[0].filepath);
            }
            char ok_msg[640];
            snprintf(ok_msg, sizeof(ok_msg),
                     "[Patch] Berhasil menerapkan %d blok perubahan lintas %zu file (gunakan /undo untuk revert atomik).\n\n",
                     applied_count, st->tx.count);
            chat_append(&st->log, ok_msg);
            run_index(st, db, st->repo_dir);
            reset_context_chunks(st);
            db_search_file(db, patched_file, 10, &st->chunks, &st->chunk_count);

            render_ui(st, "", "Menjalankan 'make' untuk verifikasi kompilasi...");
            char build_log[4096];
            int build_rc = patcher_run_build(build_log, sizeof(build_log));
            if (build_rc == 0) {
                chat_append(&st->log, "[Build] Kompilasi 'make' berhasil bersih (0 error).\n\n");
                history_push(st, instruction, st->last_ai_reply.text);
            } else {
                chat_append(&st->log, "[Build Gagal] Error kompilasi terdeteksi:\n");
                chat_append(&st->log, build_log);
                chat_append(&st->log, "\n[Self-Heal] Mengirim error kompilasi ke AI...\n\n");

                char heal_prompt[4600];
                snprintf(heal_prompt, sizeof(heal_prompt),
                         "Perubahan sebelumnya menyebabkan error kompilasi berikut:\n%s\n"
                         "Perbaiki error kompilasi tersebut pada file target.", build_log);

                chat_clear_buf(&st->last_ai_reply);
                st->capture_reply = 1;
                chat_append(&st->log, "AI   > ");
                render_ui(st, "", "Self-healing error kompilasi...");
                ollama_fix_stream("http://localhost:11434", st->model, heal_prompt,
                                  st->history, st->history_count,
                                  st->chunks, st->chunk_count, tui_stream_token_cb, st);
                st->capture_reply = 0;
                chat_append(&st->log, "\n\n");

                int heal_count = 0;
                if (patcher_apply_all(st->last_ai_reply.text, patched_file,
                                      NULL, patched_file, sizeof(patched_file), &heal_count) == 0) {
                    chat_append(&st->log, "[Self-Heal] Patch perbaikan diterapkan.\n\n");
                    run_index(st, db, st->repo_dir);
                    reset_context_chunks(st);
                    db_search_file(db, patched_file, 10, &st->chunks, &st->chunk_count);
                }
            }
        } else if (apply_rc == -2) {
            chat_append(&st->log, "[Patch Gagal] Blok SEARCH tidak cocok persis dengan isi file di disk.\n\n");
        } else {
            chat_append(&st->log, "[Patch Gagal] Tidak dapat membaca blok patch.\n\n");
        }
    } else {
        chat_append(&st->log, "[Patch] Perubahan dibatalkan.\n\n");
    }
}

int tui_run(RagDB *db, const char *initial_dir, const char *default_model, int force_reindex) {
    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(1);

    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    mouseinterval(0);

    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(1, COLOR_BLACK, COLOR_CYAN);
        init_pair(2, COLOR_WHITE, -1);
        init_pair(3, COLOR_CYAN, -1);
        init_pair(4, COLOR_YELLOW, -1);
        init_pair(5, COLOR_GREEN, -1);
    }

    TuiState st;
    memset(&st, 0, sizeof(st));
    chat_init(&st.log);
    chat_init(&st.last_ai_reply);
    snprintf(st.repo_dir, sizeof(st.repo_dir), "%s", (initial_dir && *initial_dir) ? initial_dir : ".");
    snprintf(st.model, sizeof(st.model), "%s", (default_model && *default_model) ? default_model : "qwen2.5-coder:7b");
    snprintf(st.role, sizeof(st.role), "dev");

    st.chat_win = newwin(10, 40, 1, 0);
    st.ctx_win = newwin(10, 40, 1, 40);
    st.input_win = newwin(3, 80, 11, 0);

    int existing = db_count(db);
    if (force_reindex || existing <= 0) {
        run_index(&st, db, st.repo_dir);
    } else {
        st.total_indexed = existing;
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "[Sistem] KernRAG v2.0 siap (%d chunk | Role: %s). Ketik /agent, /new, /diff, /commit, /fetch, atau /export.\n\n",
                 st.total_indexed, st.role);
        chat_append(&st.log, msg);
    }

    char input[512] = {0};
    size_t input_len = 0;
    const char *default_status = "[Enter] Kirim | [Tab] Chunk | [Ctrl+E] Neovim | [Up/Down] Histori | [/agent] Otonom";

    while (1) {
        render_ui(&st, input, default_status);
        int ch = getch();

        if (ch == KEY_RESIZE) {
            continue;
        } else if (ch == 5) {
            open_in_neovim(&st, db);
        } else if (ch == KEY_UP) {
            if (st.cmd_hist_pos > 0) {
                st.cmd_hist_pos--;
                snprintf(input, sizeof(input), "%s", st.cmd_hist[st.cmd_hist_pos]);
                input_len = strlen(input);
            }
        } else if (ch == KEY_DOWN) {
            if (st.cmd_hist_pos + 1 < st.cmd_hist_count) {
                st.cmd_hist_pos++;
                snprintf(input, sizeof(input), "%s", st.cmd_hist[st.cmd_hist_pos]);
                input_len = strlen(input);
            } else {
                st.cmd_hist_pos = st.cmd_hist_count;
                input[0] = '\0';
                input_len = 0;
            }
        } else if (ch == KEY_MOUSE) {
            MEVENT me;
            if (getmouse(&me) == OK) {
                int rows, cols;
                getmaxyx(stdscr, rows, cols);
                (void)rows;
                int left_w = (cols * 58) / 100;
                int in_ctx = (me.x >= left_w);

                if (me.bstate & BUTTON4_PRESSED) {
                    if (in_ctx) {
                        st.ctx_scroll += 3;
                    } else {
                        st.chat_scroll += 3;
                    }
                } else if (me.bstate & BUTTON5_PRESSED) {
                    if (in_ctx) {
                        st.ctx_scroll = (st.ctx_scroll >= 3) ? st.ctx_scroll - 3 : 0;
                    } else {
                        st.chat_scroll = (st.chat_scroll >= 3) ? st.chat_scroll - 3 : 0;
                    }
                } else if ((me.bstate & BUTTON1_CLICKED) && in_ctx && st.chunk_count > 0) {
                    st.selected_chunk = (st.selected_chunk + 1) % st.chunk_count;
                    st.ctx_scroll = 0;
                }
            }
        } else if (ch == '\t') {
            if (st.chunk_count > 0) {
                st.selected_chunk = (st.selected_chunk + 1) % st.chunk_count;
                st.ctx_scroll = 0;
            }
        } else if (ch == KEY_PPAGE) {
            st.chat_scroll += 5;
        } else if (ch == KEY_NPAGE) {
            st.chat_scroll = (st.chat_scroll >= 5) ? st.chat_scroll - 5 : 0;
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (input_len > 0) {
                input[--input_len] = '\0';
            }
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            while (input_len > 0 && input[input_len - 1] == ' ') {
                input[--input_len] = '\0';
            }
            if (input_len == 0) {
                continue;
            }
            cmd_history_push(&st, input);

            if (strcmp(input, "/quit") == 0 || strcmp(input, "/exit") == 0) {
                break;
            } else if (strcmp(input, "/clear") == 0) {
                st.log.len = 0;
                st.log.text[0] = '\0';
                st.chat_scroll = 0;
                history_clear(&st);
            } else if (strcmp(input, "/edit") == 0) {
                open_in_neovim(&st, db);
            } else if (strcmp(input, "/diff") == 0) {
                char diff_buf[8192];
                git_get_diff(diff_buf, sizeof(diff_buf));
                if (diff_buf[0]) {
                    chat_append(&st.log, "[Git Diff]\n");
                    chat_append(&st.log, diff_buf);
                    chat_append(&st.log, "\n");
                    history_push(&st, "Tampilkan git diff", diff_buf);
                } else {
                    chat_append(&st.log, "[Git Diff] Working tree bersih.\n\n");
                }
            } else if (strcmp(input, "/commit") == 0) {
                handle_commit_command(&st);
            } else if (strncmp(input, "/export", 7) == 0 && (input[7] == '\0' || input[7] == ' ')) {
                handle_export_command(&st, input + 7);
            } else if (strncmp(input, "/fetch ", 7) == 0) {
                handle_fetch_command(&st, input + 7);
            } else if (strncmp(input, "/agent ", 7) == 0) {
                const char *goal = input + 7;
                while (*goal == ' ') goal++;
                if (*goal) {
                    handle_agent_command(&st, db, goal);
                }
            } else if (strcmp(input, "/undo") == 0) {
                size_t file_count = st.tx.count;
                char restored_path[512] = {0};
                if (file_count > 0) {
                    snprintf(restored_path, sizeof(restored_path), "%s", st.tx.items[0].filepath);
                }
                if (file_count > 0 && patcher_rollback_transaction(&st.tx) == 0) {
                    char msg[640];
                    snprintf(msg, sizeof(msg), "[Undo] %zu file dikembalikan secara atomik ke kondisi sebelum patch.\n\n",
                             file_count);
                    chat_append(&st.log, msg);
                    run_index(&st, db, st.repo_dir);
                    reset_context_chunks(&st);
                    if (restored_path[0]) {
                        db_search_file(db, restored_path, 10, &st.chunks, &st.chunk_count);
                    }
                } else {
                    chat_append(&st.log, "[Undo] Tidak ada transaksi patch sebelumnya yang bisa dikembalikan.\n\n");
                }
            } else if (strcmp(input, "/files") == 0) {
                char files_buf[4096];
                int count = db_list_files(db, files_buf, sizeof(files_buf));
                if (count >= 0) {
                    char header[128];
                    snprintf(header, sizeof(header), "[Files] Total %d file terindeks:\n", count);
                    chat_append(&st.log, header);
                    chat_append(&st.log, files_buf);
                    chat_append(&st.log, "\n");
                }
            } else if (strncmp(input, "/role ", 6) == 0) {
                const char *r = input + 6;
                while (*r == ' ') r++;
                if (strcmp(r, "dev") == 0 || strcmp(r, "sec") == 0 ||
                    strcmp(r, "ops") == 0 || strcmp(r, "arch") == 0) {
                    snprintf(st.role, sizeof(st.role), "%s", r);
                    char info[256];
                    snprintf(info, sizeof(info), "[Sistem] Persona aktif diubah ke: %s\n\n", st.role);
                    chat_append(&st.log, info);
                } else {
                    chat_append(&st.log, "[Sistem] Pilihan role: dev, sec, ops, arch\n\n");
                }
            } else if (strncmp(input, "/run ", 5) == 0) {
                const char *cmd = input + 5;
                while (*cmd == ' ') cmd++;
                if (*cmd) {
                    char hdr[640];
                    snprintf(hdr, sizeof(hdr), "Run  > $ %s\n", cmd);
                    chat_append(&st.log, hdr);
                    render_ui(&st, "", "Menjalankan perintah shell...");

                    char out_log[4096];
                    int exit_code = patcher_run_cmd(cmd, out_log, sizeof(out_log));
                    chat_append(&st.log, out_log);

                    char foot[128];
                    snprintf(foot, sizeof(foot), "[Exit Code: %d]\n\n", exit_code);
                    chat_append(&st.log, foot);

                    char user_rec[640];
                    snprintf(user_rec, sizeof(user_rec), "Jalankan perintah: %s", cmd);
                    history_push(&st, user_rec, out_log);
                }
            } else if (strncmp(input, "/new ", 5) == 0) {
                handle_newfile_command(&st, db, input + 5);
            } else if (strcmp(input, "/stats") == 0) {
                char info[512];
                snprintf(info, sizeof(info),
                         "[Stats] Direktori: %s | Role: %s | Chunk: %d | Memori: %d/%d | Model: %s\n\n",
                         st.repo_dir, st.role, st.total_indexed, st.history_count, MAX_HISTORY_TURNS, st.model);
                chat_append(&st.log, info);
            } else if (strncmp(input, "/index", 6) == 0 && (input[6] == '\0' || input[6] == ' ')) {
                const char *arg = input + 6;
                while (*arg == ' ') arg++;
                run_index(&st, db, (*arg) ? arg : st.repo_dir);
            } else if (strncmp(input, "/model ", 7) == 0) {
                const char *m = input + 7;
                while (*m == ' ') m++;
                if (*m) {
                    snprintf(st.model, sizeof(st.model), "%s", m);
                    char info[256];
                    snprintf(info, sizeof(info), "[Sistem] Model diubah ke: %s\n\n", st.model);
                    chat_append(&st.log, info);
                }
            } else if (strncmp(input, "/search ", 8) == 0) {
                const char *q = input + 8;
                while (*q == ' ') q++;
                reset_context_chunks(&st);
                if (*q && db_search(db, q, 6, &st.chunks, &st.chunk_count) == 0) {
                    char info[256];
                    snprintf(info, sizeof(info), "[Search] Ditemukan %d chunk untuk '%s' (tekan Tab untuk pindah).\n\n",
                             st.chunk_count, q);
                    chat_append(&st.log, info);
                }
            } else if (strncmp(input, "/file ", 6) == 0) {
                const char *f = input + 6;
                while (*f == ' ') f++;
                reset_context_chunks(&st);
                if (*f && db_search_file(db, f, 10, &st.chunks, &st.chunk_count) == 0) {
                    char info[256];
                    snprintf(info, sizeof(info), "[File] Memuat %d chunk yang cocok dengan '%s'.\n\n",
                             st.chunk_count, f);
                    chat_append(&st.log, info);
                }
            } else if (strncmp(input, "/fix ", 5) == 0 || strncmp(input, "/add ", 5) == 0) {
                const char *inst = input + 5;
                while (*inst == ' ') inst++;
                if (*inst) {
                    handle_fix_command(&st, db, inst);
                }
            } else if (input[0] == '/') {
                chat_append(&st.log, "[Sistem] Perintah: /agent, /new, /add, /fix, /undo, /diff, /commit, /fetch, /export, /run, /role, /files, /file, /edit, /quit.\n\n");
            } else {
                chat_append(&st.log, "Anda > ");
                chat_append(&st.log, input);
                chat_append(&st.log, "\n\n");

                reset_context_chunks(&st);
                db_search(db, input, 5, &st.chunks, &st.chunk_count);

                if (st.chunk_count == 0) {
                    db_get_fallback(db, 6, &st.chunks, &st.chunk_count);
                }

                chat_clear_buf(&st.last_ai_reply);
                st.capture_reply = 1;
                chat_append(&st.log, "AI   > ");
                st.abort_stream = 0;
                render_ui(&st, "", "Menghubungi Ollama...");

                int rc = ollama_ask_stream("http://localhost:11434", st.model, st.role, input,
                                           st.history, st.history_count,
                                           st.chunks, st.chunk_count, tui_stream_token_cb, &st);
                st.capture_reply = 0;
                if (st.abort_stream) {
                    chat_append(&st.log, "\n[Dibatalkan oleh pengguna]\n\n");
                } else if (rc != 0) {
                    chat_append(&st.log, "\n[Error] Gagal terhubung ke Ollama (pastikan 'ollama serve' aktif).\n\n");
                } else {
                    chat_append(&st.log, "\n\n");
                    history_push(&st, input, st.last_ai_reply.text);
                }
            }

            input[0] = '\0';
            input_len = 0;
            st.chat_scroll = 0;
        } else if (isprint((unsigned char)ch) && input_len + 1 < sizeof(input)) {
            input[input_len++] = (char)ch;
            input[input_len] = '\0';
        }
    }

    reset_context_chunks(&st);
    history_clear(&st);
    patcher_transaction_free(&st.tx);
    free(st.log.text);
    free(st.last_ai_reply.text);
    delwin(st.chat_win);
    delwin(st.ctx_win);
    delwin(st.input_win);
    endwin();
    return 0;
}

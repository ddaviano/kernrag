#ifndef OLLAMA_H
#define OLLAMA_H

#include "chunker.h"

typedef int (*OllamaStreamCallback)(const char *token, void *user_data);

typedef struct {
    char *user_msg;
    char *ai_msg;
} ChatTurn;

int ollama_ask_stream(const char *host,
                      const char *model,
                      const char *role,
                      const char *question,
                      const ChatTurn *history,
                      int history_count,
                      const CodeChunk *chunks,
                      int chunk_count,
                      OllamaStreamCallback on_token,
                      void *user_data);

int ollama_fix_stream(const char *host,
                      const char *model,
                      const char *instruction,
                      const ChatTurn *history,
                      int history_count,
                      const CodeChunk *chunks,
                      int chunk_count,
                      OllamaStreamCallback on_token,
                      void *user_data);

int ollama_newfile_stream(const char *host,
                          const char *model,
                          const char *target_filepath,
                          const char *instruction,
                          const ChatTurn *history,
                          int history_count,
                          const CodeChunk *chunks,
                          int chunk_count,
                          OllamaStreamCallback on_token,
                          void *user_data);

int ollama_agent_stream(const char *host,
                        const char *model,
                        const char *goal,
                        const ChatTurn *history,
                        int history_count,
                        const CodeChunk *chunks,
                        int chunk_count,
                        OllamaStreamCallback on_token,
                        void *user_data);

#endif

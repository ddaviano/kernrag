#ifndef CHUNKER_H
#define CHUNKER_H

#include <stddef.h>

typedef struct {
  char filepath[512];
  int start_line;
  int end_line;
  char *content;
} CodeChunk;

typedef int (*ChunkCallback)(const CodeChunk *chunk, void *user_data);
int chunker_process_file(const char *filepath, ChunkCallback callback, void *user_data);
int chunker_scan_dir(const char *root_dir, ChunkCallback callback, void *user_data);
#endif // !CHUNKER_H

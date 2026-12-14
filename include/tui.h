#ifndef TUI_H
#define TUI_H

#include "db.h"

int tui_run(RagDB *db, const char *initial_dir, const char *default_model, int force_reindex);

#endif

# kernrag v2.0

A terminal-based software engineering and coding agent (TUI) written in C11, combining a local **SQLite3 + FTS5 (BM25)** code index, an **NCurses** interface, and local **Ollama** models (default: `qwen2.5-coder:7b`).

## Key Features

* **Multi-Language Code Indexing & SQLite FTS5**: Indexes code chunks (`chunker`) across multiple languages (C, C++, Python, Rust, Go, JS/TS, Lua, Shell, SQL, Markdown, YAML, TOML, etc.) into SQLite3 with FTS5 full-text search, `bm25` ranking, definition prioritization (`struct`, `def`, `fn`, `func`, `class`), and database statistics (`-s` / `--stats`).
* **Autonomous Multi-File Agent & Self-Healing (`/agent`)**: Plans multi-step actions, creates new files (`<<<NEWFILE: ...>>>` with overwrite protection and path traversal checks), applies multi-block patches (`<<<SEARCH>>>` / `<<<REPLACE>>>`), executes shell commands (`<<<RUN: ...>>>`), and automatically attempts to fix build or runtime errors when commands fail.
* **Patching, Backup & Undo Workflow (`/fix`, `/new`, `/undo`)**: Applies targeted code changes with backup support and `/undo` rollback for the last applied patch.
* **NCurses TUI & Editor Integration**: Features syntax highlighting (keywords, strings, comments), original line numbers, mouse wheel scrolling, command history, Neovim integration (`Ctrl+E` / `/edit`), and Markdown session export (`/export`).
* **Personas, Web Fetch & Git Integration (`/role`, `/fetch`, `/diff`, `/commit`, `/run`)**: Switches system personas (`dev`, `sec`, `ops`, `arch`), fetches web pages (`/fetch`), runs shell commands (`/run`), inspects `git diff` (`/diff`), and generates conventional commits (`/commit`).

## Architecture & Module Layout

    kernrag/
    ├── include/          # Public C11 headers (chunker, db, git, ollama, patcher, tui, version, web)
    ├── src/
    │   ├── main.c        # CLI entry point, getopt_long parsing, and lifecycle orchestration
    │   ├── chunker.c     # Multi-language directory walker and line-aware code splitter
    │   ├── db.c          # SQLite3 + FTS5 external-content indexing and BM25 query engine
    │   ├── ollama.c      # libcurl NDJSON streaming client, ring-buffer memory, and prompts
    │   ├── patcher.c     # Multi-block SEARCH/REPLACE parser, NEWFILE guardrails, and /undo
    │   ├── tui.c         # NCurses split-pane UI, syntax highlighter, and agent loop
    │   ├── git.c         # Unified diff viewer and conventional commit generator
    │   ├── web.c         # libcurl HTML-to-text web fetcher
    │   └── stats.c       # Database file size and indexed chunk reporter
    ├── tests/
    │   └── test_patcher.c
    └── Makefile

## Safety & Guardrails

* **Anti-Overwrite & Path Traversal Protection**: `<<<NEWFILE: ...>>>` checks whether the destination file already exists before writing and rejects relative parent traversal (`..`).
* **Interactive Confirmation**: Patch application, autonomous agent actions, and Git commits prompt for explicit `[y/N]` confirmation before modifying the workspace.
* **Sanitizer-Ready Build**: Default `Makefile` flags include `-Wall -Wextra -Wpedantic -fsanitize=address,undefined` to catch memory errors and undefined behavior early during development.

## Dependencies & Build

Make sure the following packages are installed on your Linux system:
* C11 compiler (`gcc`), `make`
* `sqlite3` (headers and library)
* `libcurl`
* `ncursesw`
* **Ollama** running at `http://localhost:11434` (with a model such as `qwen2.5-coder:7b`)

Compile:
    make clean && make

## CLI Usage

    Usage: ./build/kernrag [options] [directory]
    Options:
      -d, --dir <path>    Target source directory (default: .)
      -m, --model <name>  Ollama model name (default: qwen2.5-coder:7b)
      -b, --db <path>     SQLite database file path (default: ~/.cache/kernrag/kernrag.db)
      -r, --reindex       Force directory reindex on startup
      -s, --stats         Print database statistics and exit
      -v, --version       Print kernrag version and exit
      -h, --help          Show this help message

Examples:
    ./build/kernrag -v
    ./build/kernrag -s
    ./build/kernrag -r .

## In-TUI Commands

* `/agent <goal>` — Autonomous multi-file agent mode with execution and self-healing
* `/fix <instruction>` — Context-aware code patching via RAG
* `/new <path & instruction>` — Safe new file creation
* `/file <pattern>` — Load code chunks matching a filename into the context pane
* `/role <dev|sec|ops|arch>` — Switch active system persona
* `/run <command>` — Execute a shell command
* `/fetch <url>` — Fetch plain text from a web URL
* `/diff` and `/commit` — Inspect Git diff and create a conventional commit
* `/export` — Export the current session log to a `.md` file
* `/undo` — Revert the last applied patch
* `Ctrl+E` / `/edit` — Open the active file/context in Neovim

## Troubleshooting

* **Ollama Connection Errors**: Verify the local server is running (`ollama serve` or `systemctl status ollama`) and that the target model is pulled (`ollama pull qwen2.5-coder:7b`).
* **Git Repository Scope**: Ensure `.git` is initialized inside the `kernrag` directory (`git rev-parse --show-toplevel`) rather than a parent workspace directory so `/diff` and `/commit` only track `kernrag` files.
* **Stale Index Results**: Run `./build/kernrag -r .` to rebuild the SQLite FTS5 index after major refactoring, or inspect current metrics with `./build/kernrag -s`.

## License

MIT License.

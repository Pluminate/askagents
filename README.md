# pluminate-ai

Pluminate's AI window, in your terminal. It manages the AI CLIs already installed on your computer (`claude`,
`codex`, `agy` and `opencode`) with your own setup and instructions, adds routing, review and verification, and
shares the IDE's settings and sessions. A session runs in one process at a time.

```sh
pluminate-ai                                       # chat in the current folder (/new, /exit, /help)
pluminate-ai "fix the failing parser test"         # chat, starting with a prompt
pluminate-ai -c                                    # chat in the latest session (or: resume <id>)
pluminate-ai -p "explain this repo"                # one task, then exit (also: run)
pluminate-ai sessions                              # --all for every project
```

In chat, `/resume`, `/new`, `/clear`, `/cli`, `/model`, `/effort`, `/status`, `/agents`, `/options` and `/exit` are available
(`/help` lists them). On a terminal, chat keeps an input box at the bottom: you can type while an agent
works (Enter queues the message), Ctrl-J or Alt-Enter adds a line, ↑↓ recalls earlier prompts, Tab
completes a command, and Esc or Ctrl-C stops a run. `/options` (or Ctrl-O) switches review, verify, worktree, auto-compact and the
instruction presets for the session: click a box, or press Space on it. `/model`, `/cli`,
`/effort`, `/resume` and `/options` open a list: ↑↓ to move, type to filter, Enter to select. A new session shows the agents above the box, as the IDE does: green `●` is on, `○` is off, `✗` is not installed,
red is cooling down; click one to switch it (the IDE shares this setting). `/agents` brings the
strip back later and Esc hides it. The mouse is only taken while the strip or a list is showing,
so selecting and scrolling are otherwise the terminal's own. Without the box, `/options <id> on|off` does the same. Replies are formatted; piped output stays plain. `NO_COLOR` turns colours off.

`-C` picks the project; `--cli`, `--model`, `--effort`, `--review` and `--verify` apply to the sessions used.

`--json` prints one JSON object per line. Exit codes: 0 done, 1 failed, 2 usage, 3 session busy,
4 review findings or incomplete verification, 130 stopped. Without a terminal, pass `--yes` if Pluminate AI is set to
ask before running a route. It is not yet bundled, signed or licence-gated in releases.

## Build

Needs CMake 3.21+, Ninja and Qt 6 (macOS or Linux).

```sh
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"
cmake --build build && ctest --test-dir build --output-on-failure
```

`pluminate-pro`, the IDE edition, builds the engine and its tests from this repository, checked out next to it
as `../pluminate-ai`.

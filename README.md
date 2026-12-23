# pluminate-harness

The AI harness from a terminal. It runs the `claude`, `codex`, `agy` and `opencode` CLIs, adding routing, review and verification, and shares the IDE's settings and sessions. A session runs in one process at a time.

```sh
pluminate-harness                                  # chat in the current folder (/new, /exit, /help)
pluminate-harness "fix the failing parser test"    # chat, starting with a prompt
pluminate-harness -c                               # chat in the latest session (or: resume <id>)
pluminate-harness -p "explain this repo"           # one task, then exit (also: run)
pluminate-harness sessions                         # --all for every project
```

In chat, `/resume`, `/new`, `/clear`, `/cli`, `/model`, `/effort`, `/status`, `/options` and `/exit` are available
(`/help` lists them). On a terminal, chat keeps an input box at the bottom: you can type while an agent
works (Enter queues the message), Ctrl-J or Alt-Enter adds a line, ↑↓ recalls earlier prompts, Tab
completes a command, and Esc or Ctrl-C stops a run. `/options` (or Ctrl-O) switches review, verify, worktree, auto-compact and the
instruction presets for the session: click a box, or press Space on it. `/model`, `/cli`,
`/effort`, `/resume` and `/options` open a list: ↑↓ to move, type to filter, Enter to select. The mouse also works in these lists, and only there, so selecting and scrolling stay
the terminal's own. Without the box, `/options <id> on|off` does the same. Replies are formatted; piped output stays plain. `NO_COLOR` turns colours off.

`-C` picks the project; `--cli`, `--model`, `--effort`, `--review` and `--verify` apply to the sessions used.

`--json` prints one JSON object per line. Exit codes: 0 done, 1 failed, 2 usage, 3 session busy,
4 review findings or incomplete verification, 130 stopped. Without a terminal, pass `--yes` if the harness is set to
ask before running a route. It is not yet bundled, signed or licence-gated in releases.

## Build

Needs CMake 3.21+, Ninja and Qt 6 (macOS or Linux).

```sh
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"
cmake --build build && ctest --test-dir build --output-on-failure
```

`pluminate-pro`, the IDE edition, uses this repository as a git submodule and builds only the engine
and its tests. To ship an engine change there, push it here, then update the submodule in the IDE.

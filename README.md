# pluminate-harness

The AI harness from a terminal. It runs the `claude`, `codex`, `agy` and `opencode` CLIs, adding routing, review and verification, and shares the IDE's settings and sessions. A session runs in one process at a time.

```sh
pluminate-harness                                  # chat in the current folder (/new, /exit, /help)
pluminate-harness "fix the failing parser test"    # chat, starting with a prompt
pluminate-harness -c                               # chat in the latest session (or: resume <id>)
pluminate-harness -p "explain this repo"           # one task, then exit (also: run)
pluminate-harness sessions                         # --all for every project
```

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

In the Pluminate monorepo this folder is a git subtree; `tools/sync-harness.sh` there moves changes
between the two. Building the IDE edition puts the command in `pluminate-pro/build/pluminate-harness`.

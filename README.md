# AskAgents

One chat for all your AI coding agents, with diffs, Git worktrees and a rich UI in CoderTerm.

**Agents run with no permission checks.** Every run, reviews and planning included, skips the agent CLI's approval
prompts and sandbox, and askagents does not check tool calls itself. An agent can run any command and change or delete
any file your user can, including when a file or web page it reads tells it to.

![The changed file unfolded as a diff in the right pane](docs/screenshots/diff.png)

![A chat: the agent edits a file, the change is listed and verified](docs/screenshots/chat.png)

![The options list: review, verify, worktree and instruction presets](docs/screenshots/options.png)

In [CoderTerm](https://github.com/Pluminate/coderterm) the chat is drawn with real widgets: a session list, messages,
diffs you can unfold, agent and model menus and a text box. This needs a CoderTerm build newer than 1.1.2. Other
terminals get the view above, and `/coderterm` opens the chat in CoderTerm when it is installed.

Commands, keys and features are in [docs/USAGE.md](docs/USAGE.md).

## Install

Each script builds `askagents` from source and installs it for your user. It checks what the build needs and asks
before installing anything that is missing, then offers the agent CLIs you do not have. Run it again to update.

macOS:

```sh
curl -fsSL https://raw.githubusercontent.com/Pluminate/askagents/main/install-macos.sh | bash
```

Ubuntu (22.04 or later):

```sh
wget -qO- https://raw.githubusercontent.com/Pluminate/askagents/main/install-ubuntu.sh | bash
```

Windows x64, in PowerShell (the interactive chat has not been tried on Windows yet):

```powershell
irm https://raw.githubusercontent.com/Pluminate/askagents/main/install.ps1 | iex
```

To answer yes to what the build needs, add `-s -- --yes` after `bash` (PowerShell: set `$env:PL_YES = "1"` first).
`--all` (`$env:PL_ALL = "1"`) also installs the agent CLIs and optional tools. Each agent CLI needs its own login. On
Windows an agent must be a real `.exe`: script launchers such as the `.cmd` files npm creates are refused.

The source is kept in `~/.local/src/askagents` (Windows: `%LOCALAPPDATA%\askagents-src`), and the program in
`~/.local/lib/askagents` with an `askagents` command in `~/.local/bin` (Windows:
`%LOCALAPPDATA%\Programs\askagents`). From a clone, run `./install-macos.sh`, `./install-ubuntu.sh` or
`powershell -ExecutionPolicy Bypass -File install.ps1` to build that checkout instead.

## Build

For development. Needs CMake 3.21+, Ninja and Qt 6.2+.

```sh
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"   # no prefix path on Ubuntu
cmake --build build && ctest --test-dir build --output-on-failure
```

`pluminate-pro`, the IDE edition, builds the engine and its tests from this repository, checked out next to it
as `../pluminate-ai` (`git clone https://github.com/Pluminate/askagents.git pluminate-ai`).

## Moving from the old name

See the [migration guide](https://github.com/Pluminate/coderterm/blob/main/MIGRATION.md).

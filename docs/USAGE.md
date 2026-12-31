# Using askagents

**Agents run with no permission checks.** Every run, reviews and planning included, skips the agent CLI's approval
prompts and sandbox, and askagents does not check tool calls itself. An agent can run any command and change or delete
any file your user can, including when a file or web page it reads tells it to.

Pluminate's AI window, in your terminal. It manages the AI CLIs already installed on your computer (`claude`,
`codex`, `agy` and `opencode`) with your own setup and instructions, adds routing, review and verification, and
shares the IDE's settings and sessions. A session runs in one process at a time.

```sh
askagents                                      # chat in the current folder (/new, /exit, /help)
askagents "fix the failing parser test"        # chat, starting with a prompt
askagents -c                                   # chat in the latest session (or: resume <id>)
askagents -p "explain this repo"               # one task, then exit (also: run)
askagents sessions                             # --all for every project
```

In chat, `/resume`, `/new`, `/clear`, `/review`, `/steps`, `/cli`, `/model`, `/effort`, `/status`, `/agents`, `/memory`, `/options`, `/settings` and `/exit` are available
(`/help` lists them). On a terminal, chat keeps an input box at the bottom: you can type while an agent
works (Enter queues the message; `/` commands run at once, and the options, agent, model, effort or budget they change hold from the next message), Ctrl-J or Alt-Enter adds a line, ↑↓ recalls earlier prompts, Tab
completes a command, and Esc or Ctrl-C stops a run. `/options` (or Ctrl-O) switches review, verify, worktree, auto-compact and the
instruction presets for the session: click a box, or press Space on it. `/model`, `/cli`,
`/effort`, `/resume` and `/options` open a list: ↑↓ to move, type to filter, Enter to select. The agents stay above the box: green `●` is on, `○` is off, `✗` is not installed,
red is cooling down. Click one to switch it (the IDE shares this setting). Drag over any text on screen, double-click a word or triple-click a line, to select it, and press Cmd-C (macOS)
or Ctrl-C to copy. Seeing Cmd-C needs the terminal app to have Accessibility permission (System Settings, Privacy & Security, Accessibility); restart the terminal after granting it. Until then selecting copies by itself, so Cmd-V pastes it straight away. The same permission lets Cmd-Left/Right in the input box work without a beep. Over SSH, inside tmux or screen, these Cmd keys do not apply: it is Ctrl-C only there. With nothing selected Ctrl-C stops a run, as ever.
The chat has the terminal to itself: scroll with the wheel or Shift-PgUp and Shift-PgDn, and Esc goes back to the latest. On the way
out the conversation is left in the terminal. Without the box, `/options <id> on|off` does the same. Replies are formatted; piped output stays plain. `NO_COLOR` turns colours off.

Add your own option with `/options add <name> <instructions>`, for example
`/options add changelog Note every fix in CHANGELOG.md.` Its instructions go with each prompt while it is on. A new one is on in
new sessions; `/options <name> off` skips it for one, and `/options remove <name>` deletes it. The IDE shows the same ones.

The pane on the left lists the open sessions of the project: click one to switch to it, `×` to close it, or `+ new`. A terminal
under 72 columns has no room for it, and shows them as tabs above the agents. `/close` closes the current one from the keyboard. Closing only removes the tab (in the IDE too); `/resume`
brings the session back. Each shows its own conversation, and only sessions of the folder you are in are listed.
In a git repository, `Commit` and `Push` buttons sit at the bottom of the pane (if the terminal is tall enough) and run in the
background without sending a prompt to the chat. `Commit` stages your changes, generates a commit message and commits; `Push`
pushes the current branch, pulling first if the remote rejects it and using an agent to resolve any merge conflicts before
pushing. If an agent is already working in the same folder, the click waits for it to finish.
After a restart, earlier sessions are under History until you open them again.
New sessions get a title of at most 20 characters; a longer one slides through its row. Each session keeps one context, whichever agents you switch between.

Tabs work side by side: switch away while an agent works (or `/new`) and it carries on, so another tab can run its own.
A spinner marks a working tab, `?` one waiting for your answer and `●` one that finished while you were elsewhere. The terminal's bell rings, with a desktop
notification where the terminal supports it, when another tab finishes or needs an answer, or when a run of over ten
seconds in this one finishes. Agents in the
same folder can edit the same files, so turn on `worktree` in `/options` when both will write.

Attach images by dropping or pasting image files, with Ctrl-V for the one on the clipboard, with `/image <file>`, or with
`--image <file>` on the command line. Each shows in the box as `[Image #1]`; delete that to leave it out. A prompt with
images goes to an agent whose model can see them. If you chose the agent yourself, or none that is on can see, the text in
the images is read on this computer (macOS Vision, or `tesseract` elsewhere) and sent instead.

Press Ctrl-R in the input box to start recording from your microphone. Then Enter ends the recording and sends what you
said, after anything already typed in the box; Ctrl-R ends it and leaves the text in the box, to check before you send
it. Esc or Ctrl-C cancels voice input; switching tabs or leaving cancels it too. `/voice` shows whether voice input can
work, what is missing if not, and these keys.

On macOS there is nothing to install: it records and transcribes with the system's own speech recognition, on this Mac
only (`pluminate-voice`, built beside `askagents`). The first use asks to allow the microphone and speech recognition
for your terminal app. It listens for one language, the system's; set `PL_AI_VOICE_LOCALE` for another,
such as `ar-SA`.

Elsewhere, and on macOS when its recognition cannot be used or `PL_AI_WHISPER_MODEL` is set, transcription is
whisper.cpp's. You need whisper.cpp's `whisper-cli` on PATH (`brew install whisper.cpp` on macOS; a release binary or a
build from whisper.cpp elsewhere) and the model, saved in the application data directory (`models/ggml-base.bin`) or
pointed to by `PL_AI_WHISPER_MODEL`. Outside macOS you also need SoX (`sudo apt install sox libsox-fmt-all` on Linux,
where `arecord` from `alsa-utils` works instead). `/voice` says what is missing, and offers to download the base
model (about 148 MB) when only that is absent. Audio never leaves this computer.

Speech recognition mishears technical words, so what was heard is then checked by the cheap model that also writes tab
titles, which gets the text, what is typed in the box and the last few messages of the session, before it is written or sent.
The audio is not sent. Set `PL_AI_VOICE_CORRECT=off` to keep the words as they were heard.

Ctrl-R works only when voice input can: otherwise it does nothing.

The chat is used on macOS and Linux. It has Windows code too, but the interactive chat and voice input have not been
tried on Windows yet.

The agents' thinking is shown as they work, where they report it (AGY does not); `/thinking off` hides it. This setting is
shared with the IDE. Files an agent changed are listed after its reply, and `/diff` shows the changes: each file against the
last commit, so edits of your own that are not committed are in there too. While another tab, or another askagents, is working in the same folder,
only what an agent wrote with its edit tools is listed, not what it changed through shell commands. Every turn ends with a line saying how it went:
`✓ Done`, `▲` finished with something open, `■ Stopped` or `✗ Failed`.

On a wide terminal (130 columns or more beside the session list) a pane opens on the right once there is something to
browse. **Changes** lists the changed files; click one to unfold its diff. **Media** lists the images and videos you
attached and those the agents looked at, made or named, such as screenshots taken to check their work; click one to open
it in your system's viewer. The wheel scrolls the pane (and the session list, when it does not fit), `×` hides it, and `/diff` or `/media` brings it back. A middle
click in this pane, the session list or the conversation starts autoscroll there: move the pointer above or below the `◆`, faster the further you go, and click again
or press Esc to stop. It follows the macOS **Natural scrolling** setting: off, the view moves towards the pointer as in
a browser; on, the content does. `PL_AI_NATURAL_SCROLL=0` or `1` overrides it. On a narrower terminal both commands list in the chat.

The line under the box has the folder, branch, agent and model, permission mode, and the session's tokens, where
the agent reports them. The top of the session list shows the lines added and removed since the last commit (git
repos only, untracked files not counted) next to a button that opens Pluminate; a terminal under 72 columns has no
session list, so shows neither. Beside each agent is how often it ran in this session and its tokens; `/usage` splits that by model.

A request with several parts is split into steps. "Review the changes, then commit and push" is split as it is worded; for a
larger one an agent first looks at the project and works out the steps, what each needs and which files it touches. The list
stays above the box with what is running, on which agent and for how long. Steps run side by side (up to three) only if they
just read, or if the files they touch are known and differ; commits, reviews and builds run alone. Commits, and steps the
planner calls simple, go to the cheapest agent that is on, in the order and with the models of `/budget saver`; if it fails, the usual
agent takes over. After `/cli` or `/model` every step uses your choice. A commit waits for the review and verification of what was changed, and
is held if they find something ("commit anyway" does it regardless); git is asked whether a commit or push really happened.
Nothing is committed unless you ask. `/steps off` runs every request in one piece. The IDE does not split requests yet.

`/budget` chooses how much to spend: `saver` (opencode → agy → codex → claude, small models), `balanced` or `quality`
(claude → codex → agy → opencode, large models). The first agent in the order that is installed, on and not rate-limited
does the work, and reviews and checks follow the same level. `/cli`, `/model` and `/effort` still win, and `/budget off`
goes back to routing by task difficulty. Change a level with `/budget saver order opencode,agy` or
`/budget saver model claude haiku` (`default` leaves the model to the CLI). The setting is shared with the IDE.

`-C` picks the project; `--cli`, `--model`, `--effort`, `--review` and `--verify` apply to the sessions used.

`--json` prints one JSON object per line. Exit codes: 0 done, 1 failed, 2 usage, 3 session busy,
4 review findings or incomplete verification, 130 stopped. Prompts run straight away. If you set AskAgents to
ask before running a route (`ai/harness/orchestratorMode` = `suggest` in its settings), pass `--yes` when there is no
terminal. It is not yet bundled, signed or licence-gated in releases.

## In CoderTerm

Run `askagents` in a CoderTerm pane and the chat opens as a native view over it; the **✕** button (which asks first) or `/exit`
returns to the shell. Enter sends, Shift-Enter adds a line, Esc stops a run, `/` lists commands, and images can be
dropped or pasted onto the box. `--tui` keeps the drawn view. So do tmux, screen and ssh, and a CoderTerm too old to
offer the native one.

Not in the native view yet: `/memory`, `/voice`, `/media` and `/thinking` (use `--tui`), and other
projects' panes of the drawn view. In other terminals, `/coderterm` opens the chat in an installed CoderTerm;
`PL_AI_CODERTERM_TIP=off` hides the line that says so.

When a session is about a pull request (its title or a message names one, such as "PR 2877", or the branch has one open),
the header shows its title, state, checks and review, and on GitHub how many comments bots and
people have written; click it to open it. The host comes from the git remote and is read
with its own command line, which must be installed and signed in: `gh` (GitHub), `glab` (GitLab) or `az` (Azure DevOps).
It is read again after each run and push, and every 10 minutes.
Bitbucket has none: set `PL_BITBUCKET_TOKEN` (and `PL_BITBUCKET_EMAIL` for an account's API token).

The view talks to `askagents` over a local socket that only your user can open, whose name and token CoderTerm gives
each pane's shell (`cli/NativeChat.h` lists the messages).

The view also has:

- **Settings** (⚙, or `/settings`): font and appearance (CoderTerm's own settings), splitting into steps, memory
  suggestions, which agents are used, and the budget. These are kept between sessions and shared with the IDE.
- **Pull, Commit, Push** in a Git repository. Pull and Push run as in the drawn chat; Commit opens CoderTerm's commit
  dialog. In a narrow view the three sit under one **Git** button.
- **Options** you tick are what new sessions start with, in this view and in the drawn chat. **Add option…** saves an
  instruction of your own, the same as `/options add`; **Remove option** drops it.
- A **side pane** (◫) with the session's changed files and their diffs, shared media, and activity.
- Runs of tool calls fold into one line; click it to read them.

## Memory

The engine can remember how you like to work and give it to every agent, on all four CLIs.

- `/memory add <text>` saves something for all projects; `/memory add --project <text>` for this one.
- `/memory update` reads your messages in this session and suggests additions, changes and removals. Nothing is saved
  until `/memory keep <numbers|all>`; `/memory drop` discards them. Agent and tool output is not read.
- The same suggestions are queued by themselves when a session tab is closed or compacted after at least three new
  messages. `/memory auto off` stops that.
- `/memory` lists what is saved and what is waiting; `/memory edit <n> <text>` and `/memory forget <n>` change it.

The entries are plain markdown files in the app data folder (`ai/memory`), outside the repository, limited to
2000 characters for all projects and 2000 per project. They are sent with execute, fix, plan and review prompts.
Suggestions use the summarizer; if you configured its HTTP endpoint, your messages are sent there.

## Claude skills

Skills and commands from `.claude/skills` and `.claude/commands` (in the project and in `~/.claude`), and from installed,
enabled Claude Code plugins (as `/plugin:skill`), work with every agent. Run one with `/name args` or pick it with
`/skills`. `$ARGUMENTS`, `$ARGUMENTS[N]`, `$N` (from 0), named arguments and `${CLAUDE_SKILL_DIR}` are filled in.

Skills synced from claude.ai are found too, under their plain names (Claude Code prefixes them `anthropic-skills:`).

Not covered: plugins synced from claude.ai, custom paths declared in a plugin's manifest, shell injection (`` !`command` ``), and the
`allowed-tools`, `model` and `context` frontmatter.

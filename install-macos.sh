#!/bin/bash
# Builds plumcode from source on macOS and installs it for the current user.
#
#   curl -fsSL https://raw.githubusercontent.com/Pluminate/plumcode/main/install-macos.sh | bash
#
# Options (after `bash -s --` when piped):
#   -y, --yes   install what the build needs without asking
#   --all       also install the missing agent CLIs and optional tools without asking
# Run from a checkout, it builds that checkout; otherwise it clones (or updates) one.

set -euo pipefail

REPO_URL="https://github.com/Pluminate/plumcode.git"
SRC_DIR="${PL_SRC_DIR:-$HOME/.local/src/plumcode}"
LIB_DIR="$HOME/.local/lib/plumcode"
BIN_DIR="$HOME/.local/bin"
YES="${PL_YES:-0}"
ALL="${PL_ALL:-0}"

say() { printf '\n==> %s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*" >&2; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }
has_tty() { { true </dev/tty; } 2>/dev/null; }

# ask QUESTION DEFAULT(y|n). Piped into bash, stdin is this script, so ask the terminal.
ask() {
  if [ "$ALL" = 1 ]; then return 0; fi
  if [ "$YES" = 1 ]; then [ "$2" = y ]; return; fi
  if ! has_tty; then
    warn "no terminal to ask: $1 (re-run with --yes)"
    return 1
  fi
  local hint="[y/N]" reply=""
  [ "$2" = y ] && hint="[Y/n]"
  printf '%s %s ' "$1" "$hint" >/dev/tty
  read -r reply </dev/tty || return 1
  case "${reply:-$2}" in [Yy]*) return 0 ;; *) return 1 ;; esac
}

check_tools() {
  if ! xcode-select -p >/dev/null 2>&1; then
    ask "Xcode Command Line Tools (compiler, git) are missing. Do you want to install them?" y ||
      die "the Command Line Tools are required"
    xcode-select --install || true
    die "finish the installer window that just opened, then run this script again"
  fi

  local brew=""
  if have brew; then brew="$(command -v brew)"
  elif [ -x /opt/homebrew/bin/brew ]; then brew=/opt/homebrew/bin/brew
  elif [ -x /usr/local/bin/brew ]; then brew=/usr/local/bin/brew
  fi
  if [ -z "$brew" ]; then
    ask "Homebrew is missing. Do you want to install it?" y || die "Homebrew is required (https://brew.sh)"
    local setup
    setup="$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
    if has_tty; then /bin/bash -c "$setup" </dev/tty
    else NONINTERACTIVE=1 /bin/bash -c "$setup"
    fi
    if [ -x /opt/homebrew/bin/brew ]; then brew=/opt/homebrew/bin/brew; else brew=/usr/local/bin/brew; fi
  fi
  eval "$("$brew" shellenv)"

  local missing=""
  have cmake || missing="$missing cmake"
  have ninja || missing="$missing ninja"
  brew --prefix --installed qtbase >/dev/null 2>&1 || missing="$missing qtbase"
  if [ -n "$missing" ]; then
    ask "Missing:$missing. Do you want to install them with Homebrew?" y || die "required:$missing"
    # shellcheck disable=SC2086
    brew install $missing </dev/null
  fi
}

get_source() {
  local here=""
  # Empty when piped into bash.
  if [ -f "${BASH_SOURCE[0]:-}" ]; then here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; fi
  if [ -n "$here" ] && [ -f "$here/cli/main.cpp" ]; then
    SRC_DIR="$here"
  elif [ -d "$SRC_DIR/.git" ]; then
    say "Updating $SRC_DIR"
    git -C "$SRC_DIR" pull --ff-only
  else
    say "Cloning into $SRC_DIR"
    git clone "$REPO_URL" "$SRC_DIR"
  fi
}

build_and_install() {
  local build="$SRC_DIR/build-install"
  say "Building"
  cmake -S "$SRC_DIR" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$(brew --prefix qtbase)"
  cmake --build "$build" --target plumcode

  say "Installing into $LIB_DIR"
  mkdir -p "$LIB_DIR/scripts" "$BIN_DIR"
  local f
  # Move into place: overwriting a signed program that has run gets it killed on its next start.
  for f in plumcode pluminate-voice; do
    cp "$build/$f" "$LIB_DIR/$f.new"
    mv -f "$LIB_DIR/$f.new" "$LIB_DIR/$f"
  done
  cp "$SRC_DIR/scripts/verify_ui.py" "$LIB_DIR/scripts/"
  # The old name keeps working: PlumTerm and people's scripts start the program by it.
  ln -sfn plumcode "$LIB_DIR/pluminate-ai"
  local name
  for name in plumcode pluminate-ai; do
    # Moved into place: writing through an existing symlink would overwrite what it points to.
    printf '#!/bin/sh\nexec "%s" "$@"\n' "$LIB_DIR/plumcode" >"$BIN_DIR/$name.new"
    chmod +x "$BIN_DIR/$name.new"
    mv -f "$BIN_DIR/$name.new" "$BIN_DIR/$name"
  done
  "$BIN_DIR/plumcode" --help >/dev/null || die "the installed program does not start"
  rm -rf "$HOME/.local/lib/pluminate-ai" # installed under the old name
}

# offer NAME COMMAND INSTALL-COMMAND DEFAULT
offer() {
  have "$2" && return 0
  ask "$1 is not installed. Do you want to install it?" "$4" || return 0
  bash -o pipefail -c "$3" </dev/null || warn "could not install $1; to retry: $3"
}

offer_extras() {
  say "Agent CLIs (plumcode needs at least one, each with its own login)"
  offer "Claude Code (claude)" claude "curl -fsSL https://claude.ai/install.sh | bash" n
  offer "Codex (codex)" codex "curl -fsSL https://chatgpt.com/codex/install.sh | sh" n
  offer "Antigravity (agy)" agy "curl -fsSL https://antigravity.google/cli/install.sh | bash" n
  offer "OpenCode (opencode)" opencode "curl -fsSL https://opencode.ai/v2/install | bash" n
}

add_to_path() {
  case ":$PATH:" in *":$BIN_DIR:"*) return 0 ;; esac
  local rc="$HOME/.zshrc"
  case "${SHELL:-}" in */bash) rc="$HOME/.bash_profile" ;; esac
  local line='export PATH="$HOME/.local/bin:$PATH"'
  if grep -qxF "$line" "$rc" 2>/dev/null; then
    say "Open a new terminal before running plumcode."
    return 0
  fi
  if ask "$BIN_DIR is not on your PATH. Do you want to add it to $rc?" y; then
    printf '\n%s\n' "$line" >>"$rc"
    say "Added. Open a new terminal before running plumcode."
  else
    warn "add $BIN_DIR to your PATH yourself"
  fi
}

main() {
  while [ $# -gt 0 ]; do
    case "$1" in
      -y | --yes) YES=1 ;;
      --all) ALL=1 ;;
      -h | --help) echo "usage: install-macos.sh [--yes] [--all]"; return 0 ;;
      *) die "unknown option: $1" ;;
    esac
    shift
  done
  [ "$(uname -s)" = Darwin ] || die "this script is for macOS"

  local user_path="$PATH"
  check_tools
  get_source
  build_and_install
  PATH="$user_path"
  # So that a CLI installed earlier into ~/.local/bin is not offered again.
  PATH="$PATH:$BIN_DIR" offer_extras
  add_to_path

  local found
  found="$(command -v plumcode || true)"
  if [ -n "$found" ] && [ "$found" != "$BIN_DIR/plumcode" ]; then
    warn "another plumcode comes first on your PATH: $found (Homebrew: brew uninstall pluminate-ai)"
  fi
  say "Installed. Run: plumcode"
}

main "$@"

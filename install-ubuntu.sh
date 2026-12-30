#!/bin/bash
# Builds plumcode from source on Ubuntu (22.04 or later) and installs it for the current user.
#
#   wget -qO- https://raw.githubusercontent.com/Pluminate/plumcode/main/install-ubuntu.sh | bash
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
SUDO=""
APT_UPDATED=0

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

installed() { [ "$(dpkg-query -W -f='${Status}' "$1" 2>/dev/null)" = "install ok installed" ]; }

apt_install() {
  if [ "$APT_UPDATED" = 0 ]; then
    $SUDO apt-get update </dev/null || return 1
    APT_UPDATED=1
  fi
  $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y "$@" </dev/null
}

check_tools() {
  local missing="" p
  for p in ca-certificates curl git build-essential cmake ninja-build qt6-base-dev libedit-dev python3; do
    installed "$p" || missing="$missing $p"
  done
  [ -n "$missing" ] || return 0
  ask "Missing:$missing. Do you want to install them with apt?" y || die "required:$missing"
  # shellcheck disable=SC2086
  apt_install $missing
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
  cmake -S "$SRC_DIR" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "$build" --target plumcode

  say "Installing into $LIB_DIR"
  mkdir -p "$LIB_DIR/scripts" "$BIN_DIR"
  # Move into place: a running program cannot be overwritten.
  cp "$build/plumcode" "$LIB_DIR/plumcode.new"
  mv -f "$LIB_DIR/plumcode.new" "$LIB_DIR/plumcode"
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
  install_whisper || warn "voice input is not set up: could not fetch whisper.cpp"
}

# whisper.cpp writes down what is said, on this computer. Without it everything but voice works.
install_whisper() {
  local arch sum tmp
  case "$(uname -m)" in
    x86_64) arch=x64 sum=a6199027fe5b4239c84171d2bca4c0ff44ec86a515494d5a39b237b212d429bd ;;
    aarch64 | arm64) arch=arm64 sum=da2e86ac058e1db0281167355428665b82c0d92e4506d186a3894bec55ceefef ;;
    *) return 1 ;;
  esac
  tmp="$(mktemp -d)" || return 1
  curl -fsSL -o "$tmp/whisper.tar.gz" \
    "https://github.com/ggml-org/whisper.cpp/releases/download/b5907/whisper-bin-ubuntu-$arch.tar.gz" &&
    echo "$sum  $tmp/whisper.tar.gz" | sha256sum -c --quiet - &&
    tar -xzf "$tmp/whisper.tar.gz" -C "$tmp" &&
    rm -rf "$LIB_DIR/whisper" && mkdir -p "$LIB_DIR/whisper" &&
    cp -P "$tmp/whisper-bin-ubuntu-$arch"/whisper-cli "$tmp/whisper-bin-ubuntu-$arch"/lib*.so* "$LIB_DIR/whisper/" &&
    "$LIB_DIR/whisper/whisper-cli" --help >/dev/null 2>&1
  local status=$?
  rm -rf "$tmp"
  return $status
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

  say "Optional: voice input and reading text in screenshots"
  local missing="" p
  for p in sox libsox-fmt-all alsa-utils tesseract-ocr; do installed "$p" || missing="$missing $p"; done
  if [ -n "$missing" ] && ask "Do you want to install$missing?" n; then
    # shellcheck disable=SC2086
    apt_install $missing || warn "could not install$missing"
  fi
  # Recording needs one of these two.
  have sox || have arecord || echo "Voice input needs sox or alsa-utils: sudo apt install sox libsox-fmt-all"
}

add_to_path() {
  case ":$PATH:" in *":$BIN_DIR:"*) return 0 ;; esac
  local line='export PATH="$HOME/.local/bin:$PATH"'
  if grep -qxF "$line" "$HOME/.bashrc" 2>/dev/null; then
    say "Open a new terminal before running plumcode."
    return 0
  fi
  if ask "$BIN_DIR is not on your PATH. Do you want to add it to ~/.bashrc?" y; then
    printf '\n%s\n' "$line" >>"$HOME/.bashrc"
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
      -h | --help) echo "usage: install-ubuntu.sh [--yes] [--all]"; return 0 ;;
      *) die "unknown option: $1" ;;
    esac
    shift
  done
  have apt-get || die "this script is for Ubuntu (apt-get not found)"
  local version
  version="$(. /etc/os-release && [ "${ID:-}" = ubuntu ] && echo "${VERSION_ID:-}" || true)"
  if [ -n "$version" ] && [ "${version%%.*}" -lt 22 ]; then
    die "Ubuntu $version has no Qt 6 packages; 22.04 or later is needed"
  fi
  if [ "$(id -u)" != 0 ]; then
    have sudo || die "sudo is needed to install packages"
    SUDO=sudo
  fi

  check_tools
  get_source
  build_and_install
  # So that a CLI installed earlier into ~/.local/bin is not offered again.
  PATH="$PATH:$BIN_DIR" offer_extras
  add_to_path
  say "Installed. Run: plumcode"
}

main "$@"

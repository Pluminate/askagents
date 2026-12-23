#!/usr/bin/env python3
"""Drives the chat's input box in a pseudo-terminal and checks what is on screen.

Usage: composer_test.py <pluminate-ai> [--show]. Everything lives in a temporary folder, with a fake agy.
"""
import fcntl, os, pty, re, select, shutil, signal, struct, sys, tempfile, termios, time, unicodedata

BINARY = os.path.abspath(sys.argv[1])
SHOW = "--show" in sys.argv

FAKE_AGY = r'''#!/bin/sh
say() { printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$1"; }
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
models*) printf 'alpha-1\nbeta-2\n'; exit 0 ;;
*'output ONLY the title'*) say "Fake Title" ;;
*'codebase scout'*) sleep 1; say "file.txt" ;;
*SLOW*) say 'still thinking'; sleep 60 ;;
*) sleep 1; say 'The answer has **two** par'; sleep 2; say 'ts.\n\nAll done.' ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
'''


class Screen:
    """Just enough of a terminal for what the box writes."""

    def __init__(self, cols):
        self.cols, self.rows, self.r, self.c = cols, [[]], 0, 0

    def feed(self, text):
        for token in re.findall(r"\x1b\[[0-9;?]*[A-Za-z]|\r|\n|[^\x1b\r\n]", text):
            if token == "\r":
                self.c = 0
            elif token == "\n":
                self.r += 1
                while len(self.rows) <= self.r:
                    self.rows.append([])
            elif token.startswith("\x1b"):
                n, op = token[2:-1], token[-1]
                if op == "A":
                    self.r = max(0, self.r - int(n or 1))
                elif op == "C":
                    self.c += int(n or 1)
                elif op == "J" and n == "2":
                    self.rows, self.r, self.c = [[]], 0, 0
                elif op == "J":
                    del self.rows[self.r][self.c:]
                    del self.rows[self.r + 1:]
                elif op == "K":
                    self.rows[self.r] = []
            else:
                width = 2 if unicodedata.east_asian_width(token) in "WF" else 1
                if self.c + width > self.cols:
                    self.c = 0
                    self.feed("\n")
                row = self.rows[self.r]
                row.extend(" " * (self.c - len(row)))
                row[self.c:self.c + width] = [token] + [""] * (width - 1)
                self.c += width

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.rows)


class Chat:
    def __init__(self, work, cols=80):
        env = {"HOME": work + "/home", "CFFIXED_USER_HOME": work + "/home", "SHELL": "/bin/sh",
               "PATH": work + "/bin:/usr/bin:/bin", "TERM": "xterm-256color", "LANG": "en_US.UTF-8",
               "PL_HARNESS_SESSION_DIR": work + "/sessions", "PL_SETTINGS_DIR": work + "/settings"}
        self.screen, self.raw, self.stty = Screen(cols), b"", work + "/stty"
        if os.path.exists(self.stty):
            os.unlink(self.stty)
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            # The shell outlives the chat to report how it left the terminal.
            script = 'trap "" INT TERM; "$0" -C "$1" --cli agy; stty -a > "$2"'
            os.execve("/bin/sh", ["sh", "-c", script, BINARY, work + "/proj", self.stty], env)
        self.resize(cols)

    def resize(self, cols, rows=40):
        self.screen.cols = cols
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def pump(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if select.select([self.fd], [], [], 0.05)[0]:
                try:
                    chunk = os.read(self.fd, 65536)
                except OSError:
                    return False
                if not chunk:
                    return False
                self.raw += chunk
                done = self.raw.decode("utf-8", "ignore")
                self.screen = Screen(self.screen.cols)
                self.screen.feed(done)
        return True

    def send(self, data, wait=0.4):
        os.write(self.fd, data.encode() if isinstance(data, str) else data)
        self.pump(wait)

    def expect(self, pattern, seconds=30):
        end = time.time() + seconds
        while time.time() < end:
            if re.search(pattern, self.screen.text()):
                if SHOW:
                    print(f"----- {pattern}\n{self.screen.text()}")
                return self.screen.text()
            self.pump(0.1)
        fail(f"never saw {pattern!r}:\n{self.screen.text()}")

    def leave(self, data="\x04"):
        if data:
            os.write(self.fd, data.encode())
        for _ in range(100):
            if not self.pump(0.1) or os.path.exists(self.stty) and os.path.getsize(self.stty):
                break
        self.pump(0.3)
        state = open(self.stty).read() if os.path.exists(self.stty) else ""
        if not re.search(r"(^|\s)icanon", state) or not re.search(r"(^|\s)echo(\s|$)", state):
            fail("the terminal was not restored:\n" + state)
        os.waitpid(self.pid, 0)


def fail(message):
    print("FAIL:", message)
    sys.exit(1)


def child_of_chat(chat):
    for line in os.popen("ps -axo pid=,ppid=,command=").read().splitlines():
        pid, parent, command = line.split(None, 2)
        if int(parent) == chat.pid and "pluminate-ai" in command:
            return int(pid)
    fail("the chat process was not found")


def click(chat, label, row=None):
    """Left-clicks the row showing label, answering the cursor question as a terminal would."""
    rows = chat.screen.text().split("\n")
    if row is None:
        row = next((i for i, line in enumerate(rows) if label in line), None)
    if row is None:
        fail(f"no row to click for {label!r}:\n{chat.screen.text()}")
    chat.raw_before = len(chat.raw)
    chat.send(f"\x1b[<0;5;{row + 1}M\x1b[<0;5;{row + 1}m", 0.3)
    if b"\x1b[6n" not in chat.raw[chat.raw_before:]:
        fail("the click did not ask where the cursor is")
    chat.send(f"\x1b[{chat.screen.r + 1};{chat.screen.c + 1}R")
    return row


def mouse_on(chat):
    return chat.raw.rfind(b"\x1b[?1000h") > chat.raw.rfind(b"\x1b[?1000l")


def click_word(chat, word):
    """Left-clicks word where it is on screen."""
    rows = chat.screen.text().split("\n")
    row = next((i for i, line in enumerate(rows) if word in line), None)
    if row is None:
        fail(f"nothing to click for {word!r}:\n{chat.screen.text()}")
    column = rows[row].index(word) + 1
    chat.send(f"\x1b[<0;{column};{row + 1}M", 0.3)
    chat.send(f"\x1b[{chat.screen.r + 1};{chat.screen.c + 1}R")


def agents(work):
    chat = Chat(work)
    chat.expect(r"● AGY[^\n]*\n╭")
    if not mouse_on(chat):
        fail("the agents cannot be clicked")
    click_word(chat, "● AGY")
    chat.expect(r"○ AGY")
    chat.expect(r"agent auto")  # --cli agy gives way once AGY is off
    chat.send("/cli agy\r")
    chat.expect(r"AGY is off")
    chat.send("hi\r")
    chat.expect(r"Every agent is off")
    click_word(chat, "○ AGY")
    chat.expect(r"● AGY")
    chat.send("\x1b")
    if mouse_on(chat) or "● AGY" in chat.screen.text():
        fail("Esc left the agents and the mouse")
    chat.send("/agents\r")
    chat.expect(r"● AGY[^\n]*\n╭")
    chat.leave()
    if mouse_on(chat):
        fail("the mouse stayed taken after leaving")


def options(work):
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.expect(r"● AGY")
    chat.send("\x1b")  # hides the agents
    if mouse_on(chat) or "● AGY" in chat.screen.text():
        fail("Esc left the agents and the mouse")
    before = sorted(os.listdir(work + "/sessions"))
    chat.send("\x0f")  # Ctrl-O
    chat.expect(r"Options for this session")
    chat.expect(r"\[ \] SOLID")
    if not mouse_on(chat):
        fail("the list did not ask for the mouse")
    row = click(chat, "Strict Scope")  # low enough that a centred list would scroll
    chat.expect(r"❯ \[x\] Strict Scope")
    click(chat, "Strict Scope", row)
    chat.expect(r"❯ \[ \] Strict Scope")
    chat.expect(r"\[ \] Plan Before Editing")
    click(chat, "SOLID")
    chat.expect(r"❯ \[x\] SOLID")
    click(chat, "Always Add Unit Tests")
    chat.expect(r"❯ \[x\] Always")
    click(chat, "Always Add Unit Tests")
    chat.expect(r"❯ \[ \] Always")
    chat.expect(r"\[x\] SOLID")
    click(chat, "Options for this session")  # not a row of the list
    chat.expect(r"❯ \[ \] Always")
    chat.send("verify")
    chat.expect(r"1 of 2")
    click(chat, "Verify UI")
    chat.expect(r"❯ \[x\] Verify UI")
    chat.send(" ")  # Space toggles back
    chat.expect(r"❯ \[ \] Verify UI")
    chat.send("\x1b[A ")
    chat.expect(r"❯ \[x\] Verify Output")
    chat.send("\x1b")
    chat.expect(r"│ > Ask anything")
    if mouse_on(chat):
        fail("the mouse stayed taken after the list closed")
    if sorted(os.listdir(work + "/sessions")) != before:
        fail("choosing options added a session")

    chat.send("hi\r", 0.2)
    chat.expect(r"│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("n")
    chat.expect(r"│ > Ask anything")
    saved = ""
    for root, _, names in os.walk(work + "/sessions"):
        for name in names:
            if name.endswith(".json"):
                saved += open(os.path.join(root, name)).read()
    for pattern in (r'"verifyEnabled": ?true', r'"solid"'):
        if not re.search(pattern, saved):
            fail(f"the session did not keep {pattern}:\n{saved}")
    chat.send("\x0f")
    chat.expect(r"\[x\] SOLID")
    os.kill(child_of_chat(chat), signal.SIGTERM)  # leaving with the list still open
    chat.leave(data="")
    if mouse_on(chat):
        fail("the mouse stayed taken after leaving")


def main():
    work = tempfile.mkdtemp()
    for name in ("home", "bin", "proj", "sessions", "settings/Pluminate"):
        os.makedirs(f"{work}/{name}")
    with open(work + "/bin/agy", "w") as f:
        f.write(FAKE_AGY)
    os.chmod(work + "/bin/agy", 0o755)
    with open(work + "/home/.profile", "w") as f:
        f.write(f'PATH="{work}/bin:$PATH"\n')
    with open(work + "/settings/Pluminate/Pluminate.ini", "w") as f:
        f.write("[ai]\nharness\\orchestratorMode=suggest\n")
    open(work + "/proj/file.txt", "w").write("one\n")

    chat = Chat(work)
    chat.expect(r"╭─+╮\n│ > Ask anything")
    chat.send("/")
    chat.expect(r"❯ /resume")
    chat.send("stat\r")
    chat.expect(r"session  starts with your next prompt")

    # Lists: arrows, filtering and Esc.
    chat.send("/effort\r")
    chat.expect(r"│ Effort: +│\n╰─+╯\n❯ auto")
    chat.send("\x1b[B\x1b[B\x1b[B\r")
    chat.expect(r"effort high\n[^\n]*● AGY[^\n]*\n╭")
    chat.send("/model\r", 1)  # --cli agy is already chosen
    chat.expect(r"│ Model: ")
    chat.send("bet")
    chat.expect(r"│ Model: bet +│\n╰─+╯\n❯ beta-2  agy\n +1 of 1")
    chat.send("\r")
    chat.expect(r"model beta-2 · effort high\n[^\n]*● AGY[^\n]*\n╭")
    chat.send("/cli\r")
    chat.expect(r"❯ agy")
    chat.send("\x1b")
    chat.expect(r"│ > Ask anything")
    chat.send("/model auto\r")
    chat.send("/effort auto\r")

    # Typing carries on while the route is worked out; the question keeps the draft.
    chat.send("explain this\r", 0.2)
    chat.send("half a thought", 0.1)
    chat.expect(r"│ Run with AGY\? \[Y/n\]")
    chat.send("y", 0.3)  # too soon after typing to count as an answer
    chat.expect(r"│ Run with AGY\? \[Y/n\]")
    chat.pump(0.8)
    chat.send("y")
    chat.expect(r"Working with AGY… +\d+s · Esc to stop\n╭")
    chat.expect(r"│ > half a thoughty")
    chat.expect(r"The answer has \*?\*?two")  # the unfinished line shows while it streams

    chat.send("\x15and then this\r")
    chat.expect(r"queued: and then this")
    os.kill(child_of_chat(chat), signal.SIGWINCH)  # a resize must not stop the run
    chat.expect(r"All done\.")
    chat.expect(r"> and then this")
    chat.expect(r"│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("n")
    chat.expect(r"│ > Ask anything")

    chat.send("\x1b[200~first line\r\nsecond 🎉 line\x1b[201~")
    chat.expect(r"│ > first line +│\n│   second 🎉 line +│\n╰")
    chat.send("\x03")
    chat.expect(r"│ > Ask anything")
    chat.send("x" * 300 + "END", 1)
    chat.expect(r"END +│\n╰")
    chat.send("\x15")
    chat.send("\x1b[A")  # history
    chat.expect(r"│ > and then this")
    chat.send("\x15")

    chat.send("SLOW please\r", 0.2)
    chat.expect(r"│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("\r")
    chat.expect(r"Working with AGY")
    chat.send("\x1b", 1)
    chat.expect(r"Stopping…")
    chat.expect(r"│ > Ask anything")
    if re.search(r"Working with AGY…[^\n]*\n╭", chat.screen.text()):
        fail("the working line stayed after Esc")
    chat.leave()

    agents(work)
    options(work)

    chat = Chat(work, cols=100)
    chat.expect(r"│ > Ask anything")
    os.kill(child_of_chat(chat), signal.SIGTERM)
    chat.leave(data="")

    shutil.rmtree(work, ignore_errors=True)
    print("PASS")


if __name__ == "__main__":
    main()

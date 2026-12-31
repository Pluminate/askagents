#!/usr/bin/env python3
"""Drives the chat's input box in a pseudo-terminal and checks what is on screen.

Usage: composer_test.py <askagents> [--show]. Everything lives in a temporary folder, with a fake agy, and
for voice input a fake sox and whisper-cli, so no microphone or speech model is needed.
"""
import codecs
import fcntl, json, os, pty, re, select, shutil, signal, struct, sys, tempfile, termios, time, unicodedata

BINARY = os.path.abspath(sys.argv[1])
SHOW = "--show" in sys.argv

FAKE_AGY = r'''#!/bin/sh
say() { printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$1"; }
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
models*) printf 'alpha-1\nbeta-2\n'; exit 0 ;;
*'output ONLY the title'*) say "Explain The Whole Of The Project Structure" ;;
*'Output ONLY the suggested message'*) say "Run the tests" ;;
*'codebase scout'*) sleep 1; say "file.txt" ;;
*SLOW*) say 'still thinking'; sleep 60 ;;
*) sleep 1; say 'The answer has **two** par'; sleep 2; say 'ts.\n\nAll done.' ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
'''


class Marked(str):
    """A character shown in reverse, as what is selected is."""


class Screen:
    """Just enough of a terminal for what the chat writes: a screen of its own, and the one it came from."""

    def __init__(self, cols, high):
        self.cols, self.high, self.r, self.c, self.reverse = cols, high, 0, 0, False
        self.rows, self.normal, self.rest = [[] for _ in range(high)], None, ""
        self.stale = False  # resized, and not yet drawn anew

    def resize(self, cols, high):
        self.cols, self.high, self.stale = cols, high, True
        self.rows = (self.rows + [[] for _ in range(high)])[:high]

    def feed(self, text):
        text = self.rest + text
        cut = re.search(r"\x1b(\[[0-9;?>]*|\][^\x07]*)?$", text)  # the rest is still on its way
        self.rest, text = (cut.group(), text[:cut.start()]) if cut else ("", text)
        text = re.sub(r"\x1b\][^\x07]*\x07", "", text)
        for token in re.findall(r"\x1b\[[0-9;?>]*[A-Za-z]|\r|\n|[^\x1b\r\n\x07]", text):
            # Resized and not yet drawn anew: what was drawn for the size before is overwritten anyway.
            if self.stale and self.normal is not None and not token.endswith("J") and "?1049" not in token:
                continue
            if token == "\r":
                self.c = 0
            elif token == "\n":
                self.r, self.c = self.r + 1, 0
                while len(self.rows) <= self.r:
                    self.rows.append([])
            elif token.startswith("\x1b"):
                n, op = token[2:-1], token[-1]
                if op == "m":
                    self.reverse = n == "7"
                elif op == "H":
                    self.r, self.c = [int(x) - 1 for x in n.split(";")] if n else (0, 0)
                    if self.r >= self.high or self.c >= self.cols:
                        fail(f"wrote at {n}, outside of {self.high};{self.cols}")
                elif op == "J":
                    self.rows, self.stale = [[] for _ in range(self.high)], False
                elif op == "K":
                    del self.rows[self.r][self.c:]
                elif n == "?1049" and op == "h":
                    self.normal, self.rows = self.rows, [[] for _ in range(self.high)]
                elif n == "?1049" and self.normal is not None:
                    self.rows, self.normal, self.r, self.c = self.normal, None, 0, 0
            else:
                width = 2 if unicodedata.east_asian_width(token) in "WF" else 1
                if self.c + width > self.cols:
                    if self.normal is not None:
                        fail(f"row {self.r + 1} is too wide:\n{''.join(self.rows[self.r])}{token}")
                    self.feed("\n")
                row = self.rows[self.r]
                row.extend(" " * (self.c - len(row)))
                row[self.c:self.c + width] = [Marked(token) if self.reverse else token] + [""] * (width - 1)
                self.c += width

    def left(self):
        """How wide the pane is: up to the edge that runs all the way down."""
        if self.normal is not None:
            for at in (23, 26):
                if all(len(row) > at and row[at] == "│" for row in self.rows):
                    return at + 2  # the edge and the blank cell after it
        return 0

    def right(self):
        """Where the edge of the pane on the right is, if there is one."""
        for at in range(self.left() + 80, self.cols):
            if self.normal is not None and all(len(row) > at and row[at] == "│" for row in self.rows):
                return at
        return None

    def marked(self):
        return "".join(cell for row in self.rows for cell in row if isinstance(cell, Marked))

    def text(self):
        """The conversation and the box."""
        left = self.left()
        right = self.right()
        return "\n".join("".join(row[left:right]).rstrip() for row in self.rows).rstrip()

    def side(self):
        """The pane on the right, without its edge."""
        right = self.right()
        return "" if right is None else "\n".join("".join(row[right + 2:]).rstrip() for row in self.rows).rstrip()

    def pane(self):
        """The session list, without the header above it."""
        return "\n".join(self.whole_pane().split("\n")[self.pane_top():])

    def pane_top(self):
        """How many rows the header takes."""
        rows = self.whole_pane().split("\n")
        if len(rows) > 2 and "✻" in rows[0]:
            if rows[1].startswith("─"):
                return 2
            if rows[2].startswith("─"):
                return 3
        return 0

    def whole_pane(self):
        return "\n".join("".join(row[:max(0, self.left() - 2)]).rstrip() for row in self.rows).rstrip()


class Chat:
    def __init__(self, work, cols=80, extra="", high=150, pane=True, more=None):
        env = {"HOME": work + "/home", "CFFIXED_USER_HOME": work + "/home", "SHELL": "/bin/sh",
               "PATH": work + "/bin:/usr/bin:/bin", "TERM": "xterm-256color", "LANG": "en_US.UTF-8",
               "PL_AI_SESSION_DIR": work + "/sessions", "PL_AI_MEMORY_DIR": work + "/memory",
               "PL_AI_NATURAL_SCROLL": "0",
               "PL_AI_CODERTERM_TIP": "off",
               "PL_AI_SPEECH_HELPER": "off",  # never the real microphone or a permission prompt
               "PL_AI_VOICE_CORRECT": "off",
               "PL_AI_KEY_TAP": "off",  # nor the real keyboard, or a notice that it cannot be tapped
               "STY": "test",  # as in screen: no Cmd keys, so selecting does not copy whatever this machine permits
               "PL_SETTINGS_DIR": work + "/settings", **(more or {})}
        cols += 0 if not pane else 28 if cols >= 63 else 25  # cols are the conversation's
        self.screen, self.raw, self.stty = Screen(cols, high), b"", work + "/stty"
        self.decoder = codecs.getincrementaldecoder("utf-8")("ignore")
        if os.path.exists(self.stty):
            os.unlink(self.stty)
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            # The shell outlives the chat to report how it left the terminal.
            script = 'trap "" INT TERM; "$0" -C "$1" --cli agy ' + extra + '; echo $? > "$2.code"; stty -a > "$2"'
            os.execve("/bin/sh", ["sh", "-c", script, BINARY, work + "/proj", self.stty], env)
        self.resize(cols, high)

    def resize(self, cols, high):
        self.screen.resize(cols, high)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", high, cols, 0, 0))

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
                self.screen.feed(self.decoder.decode(chunk))
        return True

    def send(self, data, wait=0.4):
        os.write(self.fd, data.encode() if isinstance(data, str) else data)
        self.pump(wait)

    def expect(self, pattern, seconds=30, where="text"):
        end = time.time() + seconds
        while time.time() < end:
            shown = getattr(self.screen, where)()
            if re.search(pattern, shown):
                if SHOW:
                    print(f"----- {pattern}\n{shown}")
                return shown
            self.pump(0.1)
        fail(f"never saw {pattern!r} in the {where}:\n{self.screen.pane()}\n-----\n{self.screen.text()}")

    def expect_pane(self, pattern, seconds=30):
        return self.expect(pattern, seconds, "pane")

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
        if int(parent) == chat.pid and "askagents" in command:
            return int(pid)
    fail("the chat process was not found")


def copied_text(chat, work, key="\x03"):
    """Ctrl-C (or the given key) copies what is selected; selecting alone must not."""
    chat.expect(r"characters? selected · (?:Cmd|Ctrl)-C copies")
    if os.path.exists(work + "/copied"):
        fail("selecting copied by itself")
    chat.send(key, 0.1)
    chat.expect(r"  Copied \d+ character")
    if chat.screen.marked():
        fail("it stayed marked after copying")
    for _ in range(50):  # until the tool has written it
        if os.path.exists(work + "/copied") and os.path.getsize(work + "/copied"):
            chat.pump(0.2)
            text = open(work + "/copied").read()
            os.unlink(work + "/copied")
            return text
        chat.pump(0.1)
    fail(f"nothing was copied:\n{chat.screen.text()}")


def press(chat, column, row, slip=0, wait=0.4):
    """A click at a cell counted from 1, by a hand that may move while it does."""
    chat.send(f"\x1b[<0;{column};{row}M", 0.05)
    if slip:
        chat.send(f"\x1b[<32;{column + slip};{row}M", 0.02)
    chat.send(f"\x1b[<0;{column + slip};{row}m", wait)


def click(chat, label, row=None):
    """Left-clicks the start of the row showing label."""
    if row is None:
        row = next((i for i, line in enumerate(chat.screen.text().split("\n")) if label in line), None)
    if row is None:
        fail(f"no row to click for {label!r}:\n{chat.screen.text()}")
    press(chat, chat.screen.left() + 5, row + 1)
    return row


def mouse_on(chat):
    return chat.raw.rfind(b"\x1b[?1002h") > chat.raw.rfind(b"\x1b[?1002l")


def find(chat, word):
    """The cell and row, from 1, of a word on screen; the lowest."""
    left, rows = chat.screen.left(), chat.screen.text().split("\n")
    row = max((i for i, line in enumerate(rows) if word in line), default=None)
    if row is None:
        fail(f"{word!r} is not on screen:\n{chat.screen.text()}")
    return left + rows[row].index(word) + 1, row + 1


SPINNER = "[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]"


def click_word(chat, word, slip=0):
    press(chat, *find(chat, word), slip)


def click_pane(chat, word, slip=0, on=None):
    """Clicks a word in the pane, or `on` in its row."""
    rows = chat.screen.pane().split("\n")
    row = next((i for i, line in enumerate(rows) if word in line), None)
    if row is None:
        fail(f"nothing to click for {word!r}:\n{chat.screen.pane()}")
    press(chat, rows[row].index(on or word) + 1, chat.screen.pane_top() + row + 1, slip)


def drag(chat, start, end):
    """Selects from the start of one text to the end of another, both on screen."""
    (column, row), (to, last) = find(chat, start), find(chat, end)
    to += len(end) - 1
    chat.send(f"\x1b[<0;{column};{row}M", 0.1)
    chat.send(f"\x1b[<32;{column + 1};{row}M\x1b[<32;{to};{last}M")
    marked = chat.screen.marked()
    chat.send(f"\x1b[<0;{to};{last}m")
    return marked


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
    if not mouse_on(chat):
        fail("Esc switched clicking off")
    chat.send("/agents\r")
    chat.expect(r"\[x\] agy\n")
    chat.send("hi\r")
    chat.expect(r"Run with AGY\?")
    chat.pump(0.8)  # an answer typed straight away does not count
    chat.send("y")
    chat.expect(r"All done\.")
    chat.expect(r"● AGY[^\n]*\n╭")
    chat.pump(2)  # agents cannot be clicked until the run has settled
    if not mouse_on(chat):
        fail("the agents cannot be clicked after the first message")
    click_word(chat, "● AGY")
    chat.expect(r"○ AGY")
    click_word(chat, "○ AGY")
    chat.expect(r"● AGY")
    chat.leave()
    if mouse_on(chat):
        fail("the mouse stayed taken after leaving")


def open_tabs(chat, ids):
    """A new run has no tabs, so open these sessions and leave none of them current."""
    chat.expect(r"│ > Ask anything")
    for sid in ids:
        chat.send(f"/resume {sid}\r", 0.3)
    click_pane(chat, "New")


def tabs(work):
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    chat = Chat(work)
    chat.expect(r"● AGY")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯$")
    chat.send("hi\r")
    chat.expect(r"Run with AGY\?")
    chat.pump(0.8)
    chat.send("y")
    chat.expect(r"All done\.")
    chat.expect_pane(r"▸  \S[^\n]* ×$")
    click_pane(chat, "New")
    chat.expect(r"next prompt starts a new session")
    if "▸" in chat.screen.pane():
        fail("a session is current after New")
    click_pane(chat, "×")
    chat.expect(r"Closed: ")
    if "×" in chat.screen.pane():
        fail("the closed session stayed")
    chat.leave()

    # A narrow terminal has no room for a pane, and gets a row of tabs.
    chat = Chat(work, cols=70, pane=False)
    chat.expect(r"● AGY")
    if chat.screen.left() or "New" in chat.screen.text():
        fail("a pane, or tabs without a session, in a narrow terminal")
    chat.send("hi\r")
    chat.expect(r"Run with AGY\?")
    chat.pump(0.8)
    chat.send("y")
    chat.expect(r"All done\.")
    chat.expect(r"✓ Done in")
    chat.expect(r"▸ [^\n]*× +New[^\n]*\n[^\n]*● AGY[^\n]*\n╭")
    click_word(chat, "New")
    chat.expect(r"next prompt starts a new session")
    chat.resize(100, 40)  # and it gets the pane when there is room
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯\n   \S[^\n]* ×\n\n ▸ History \(1\)$")
    click_pane(chat, "History")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯\n   \S[^\n]* ×\n\n ▾ History \(1\)\n\n \S")
    click_pane(chat, "History")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯\n   \S[^\n]* ×\n\n ▸ History \(1\)$")
    if "New" in chat.screen.text():
        fail("tabs next to the pane")
    chat.resize(70, 40)
    chat.expect(r"× +New")
    click_word(chat, "×")
    chat.expect(r"Closed: ")
    chat.leave()


def parallel(work):
    """A run carries on behind another tab, which can run its own."""
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    chat = Chat(work)
    chat.expect(r"● AGY")

    def run(prompt):
        chat.send(prompt + "\r")
        chat.expect(r"│ Run with AGY\?")
        chat.pump(0.8)
        chat.send("y")

    run("explain this")
    chat.expect_pane(r"▸" + SPINNER + " ")
    click_pane(chat, "New")
    chat.expect(r"next prompt starts a new session")
    chat.expect_pane(SPINNER + r" [^\n]*×")
    chat.expect(r"has finished", 30)
    if b"\x1b]9;askagents: " not in chat.raw:
        fail("no alert when the other tab finished")
    chat.expect_pane(r" ● ")
    run("SLOW one")
    chat.expect(r"still thinking")
    click_pane(chat, "●")
    chat.expect(r"All done\.")  # what was missed
    chat.expect_pane(SPINNER + r" [^\n]*×")
    chat.send("\x04")
    chat.expect(r"still working in other tabs")
    click_pane(chat, re.search(SPINNER, chat.screen.pane()).group())  # the one still working
    chat.expect(r"Esc to stop")
    chat.send("\x1b", 1)
    chat.expect(r"Stopping…")
    chat.leave()


def pages(work):
    """Each tab has the screen to itself, and only this folder's sessions have one."""
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    os.makedirs(work + "/other", exist_ok=True)
    index = []
    for sid, title, folder in (("s-long", "A Title Much Too Long For Any Tab", "proj"), ("s-other", "Elsewhere", "other")):
        summary = {"id": sid, "title": title, "projectPath": f"{work}/{folder}", "createdMs": 1000, "updatedMs": 1000,
                   "isOpenTab": True, "turnCount": 2}
        index.append(summary)
        turns = [{"id": "t1", "role": "user", "text": "<scoped_images>\nx\n</scoped_images>\n\nold question"},
                 {"id": "t2", "role": "assistant", "text": "old **answer**"}]
        timeline = [{"id": "u1", "kind": "user", "title": "You", "body": "old question"},
                    {"id": "a1", "kind": "assistant", "title": "AGY", "body": "old **answer**"}]
        with open(f"{work}/sessions/{sid}.json", "w") as f:
            json.dump({**summary, "turns": turns, "timeline": timeline}, f)
    with open(work + "/sessions/index.json", "w") as f:
        json.dump(index, f)

    chat = Chat(work, extra="-c")
    chat.expect(r"> old question\n(?:[^\n]*\n)*old answer")
    chat.leave()

    def other_session():  # by its row, as its title is sliding
        row = next(i for i, line in enumerate(chat.screen.pane().split("\n")) if "×" in line and "Explain" not in line)
        press(chat, 6, chat.screen.pane_top() + row + 1)

    chat = Chat(work)
    chat.expect(r"● AGY")
    # What was open when leaving is history now, until it is opened again.
    chat.expect_pane(r"▸ History \(1\)$")
    if "×" in chat.screen.pane():
        fail("a tab came back after restarting")
    click_pane(chat, "History")
    click_pane(chat, "A Title")
    chat.expect(r"old answer")
    click_pane(chat, "New")
    chat.expect_pane(r"   A Title Much Too Lon ×")  # 20 characters
    chat.expect_pane(r"Long For Any Tab ×")  # it slid to its end
    if "Elsewhere" in chat.screen.pane():
        fail("another folder's session has a tab")
    chat.send("explain this whole project to me\r")
    chat.expect(r"│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("y")
    chat.expect_pane(r"▸" + SPINNER + r" Explain The Whole +×")  # cut to whole words, with no "Of The"
    chat.expect(r"The answer has")
    chat.send("/thinking on\r", 0.2)  # a command does not cut the reply in two
    other_session()
    chat.expect(r"> old question\n(?:[^\n]*\n)*old answer")
    shown = chat.screen.text()
    for word in ("Resumed", "scoped_images", "explain this whole", "The answer has"):
        if word in shown:
            fail(f"{word!r} is on another tab's page:\n{shown}")
    chat.expect_pane(r"● Explain")
    click_pane(chat, "● Explain")
    chat.expect(r"All done\.")
    chat.pump(0.5)
    for _ in range(2):  # and the same again after another round
        shown = chat.screen.text()
        if "old question" in shown or "Resumed" in shown:
            fail(f"the tabs are mixed up:\n{shown}")
        for word in ("> explain this whole project to me", "The answer has two parts.", "All done."):
            if shown.count(word) != 1:
                fail(f"{word!r} is there {shown.count(word)} times:\n{shown}")
        other_session()
        chat.expect(r"> old question")
        chat.pump(0.3)
        if "All done." in chat.screen.text():
            fail(f"a reply followed into another tab:\n{chat.screen.text()}")
        click_pane(chat, "Explain The Whole")
        chat.expect(r"All done\.")
        chat.pump(0.5)
    chat.send("/resume\r")
    chat.expect(r"1 of 2 ")
    chat.send("\x1b")
    chat.leave()


FAKE_OPENCODE = r'''#!/bin/sh
work=$(dirname "$0")/..
case "$*" in
models*) echo opencode/blind; exit 0 ;;
api*) echo '{"data":[{"id":"big-pickle","providerID":"opencode","capabilities":{"input":["text"]},"variants":[]},
    {"id":"live","providerID":"opencode","capabilities":{"input":["text","image"]},"variants":[{"id":"low"}]}]}'; exit 0 ;;
esac
say() { printf '{"type":"%s","part":{"text":"%s"}}\n' "$1" "$2"; }
case "$*" in *'output ONLY the title'*) say text "Fake Title"; exit 0 ;; *'codebase scout'*) say text file.txt; exit 0 ;; esac
printf '%s\n' "$*" > "$work/prompt.opencode"
case "$*" in *"plain words"*) ;; *MUTE*) exit 0 ;; esac # the context holds earlier prompts
say reasoning '**Weighing** the options\nPicking one\nGoing ahead'
sleep 1
case "$*" in *EDIT*) printf 'two\n' >> file.txt; printf 'new\n' > other.txt; git add -N other.txt
    echo '{"type":"tool_use","part":{"tool":"edit","state":{"status":"completed","input":{"filePath":"file.txt"}}}}' ;; esac
say text 'Blind reply.'
echo '{"type":"step_finish","part":{"reason":"stop","cost":0.25,"tokens":{"input":1200,"output":34,"reasoning":0,"cache":{"read":0,"write":0}}}}'
'''


def extras(work):
    """Images, for agents that see and those that do not; thinking, changes and usage."""
    with open(work + "/bin/opencode", "w") as f:
        f.write(FAKE_OPENCODE)
    os.chmod(work + "/bin/opencode", 0o755)
    with open(work + "/bin/agy", "w") as f:
        f.write(FAKE_AGY.replace("*) sleep 1; say 'The", """*) printf '%s\\n' "$*" > "$(dirname "$0")/../prompt.agy"; sleep 1; say 'The"""))
    os.system(f"cd '{work}/proj' && git init -q -b trunk && git add . && git -c user.name=T -c user.email=t@example.com commit -qm one")
    shot = work + "/my shot.png"
    shutil.copy(os.path.join(os.path.dirname(os.path.abspath(__file__)), "shot.png"), shot)

    def go(chat, answer):
        chat.send("\r")
        chat.expect(r"│ Run with " + answer)
        chat.pump(0.8)
        chat.send("y")

    chat = Chat(work, cols=110)
    chat.expect(r"╰─+╯\n  proj │ trunk │ AGY │ full auto\n")
    chat.send("/cli auto\r")
    chat.send("/budget saver\r")  # OpenCode first, with a model that is not listed as seeing
    chat.expect(r"saver \(in use\)")
    chat.send(f"\x1b[200~{shot.replace(' ', chr(92) + ' ')}\x1b[201~")  # as a terminal pastes a dropped file
    chat.expect(r"│ > \[Image #1\] +│")
    chat.send("what is this")
    go(chat, "AGY")
    chat.expect(r"All done\.")
    prompt = open(work + "/prompt.agy").read()
    if "<scoped_images>" not in prompt or shot not in prompt or "[Image: my shot.png] what is this" not in prompt:
        fail("the image did not reach the agent that sees:\n" + prompt)
    chat.expect(r"● AGY ×1 12 ")

    # The only one chosen cannot see.
    chat.send("/new\r")
    chat.send("/cli opencode\r")
    chat.expect(r"agent OpenCode")
    chat.send(f"/image {shot}\r")
    chat.expect(r"│ > \[Image #2\] +│")
    chat.send("and EDIT this")
    go(chat, "OpenCode")
    chat.expect(r"OpenCode cannot see images with opencode/big-pickle · read them with local OCR\n  my shot\.png: ")
    chat.expect(r"✻ Thinking\n  Weighing the options\n  Picking one\n  Going ahead\n\n")
    chat.expect(r"Blind reply\.")
    prompt = open(work + "/prompt.opencode").read()
    if "<scoped_images>" in prompt or "<screenshot_ocr_text>" not in prompt:
        fail("the blind agent was sent the image:\n" + prompt)
    if sys.platform == "darwin" and "PLUM 4827" not in prompt:
        fail("the text in the image was not read:\n" + prompt)
    chat.expect(r"\n\n⏺ Edit file\.txt\n\nBlind reply\.\n\n◆ Changes")
    chat.expect(r"\n\n✓ Done in \d+s · 2 files changed · ↑1\.2k ↓34\n")
    chat.expect(r"Changes · 2 files [^\n]*\n(?:  [^\n]*\n)*  ▸ file\.txt  \+1 −0")
    chat.expect(r"● OpenCode ×1 1\.2k")
    chat.expect(r"╯\n  proj │ trunk │ OpenCode opencode/big-pickle │ full auto │ ↑1\.2k ↓34\n")
    chat.expect(r"^ ✻ Open in Pluminate\n\n trunk +\+2 -0\n─", where="whole_pane")
    chat.pump(1)
    # Clicking a changed file expands its diff in place; clicking it again collapses it.
    click_word(chat, "file.txt")
    chat.expect(r"  ▾ file\.txt  \+1 −0\n    @@ [^\n]*\n     one\n    \+two\n")
    click_word(chat, "file.txt")
    chat.expect(r"  ▸ file\.txt  \+1 −0\n")
    if "    +two" in chat.screen.text():
        fail("the diff did not collapse:\n" + chat.screen.text())
    chat.send("/diff\r")
    chat.expect(r"│ Changes: [^\n]*\n[^\n]*\n❯ all  2 files")
    chat.send("file.txt")
    chat.expect(r"1 of 1")
    chat.send("\r")
    chat.expect(r"\nfile\.txt  \+1 −0\n@@ [^\n]*\n one\n\+two\n")
    chat.send("/diff nothing\r")
    chat.expect(r"No changed file matches 'nothing'")
    chat.send("/usage\r")
    chat.expect(r"This session\n  OpenCode +opencode/big-pickle +1 run +↑1\.2k ↓34  \$0\.25\nToday[^\n]*\n  OpenCode[^\n]*\n  AGY +\S+ +1 run ")

    # OpenCode's own list says that this one sees.
    chat.send("/model opencode/live\r")
    chat.expect(r"model opencode/live")
    chat.send(f"/image {shot}\r")
    chat.send("look")
    go(chat, "OpenCode")
    chat.expect(r"look\n(?:[^\n]*\n)*✓ Done")
    if "<scoped_images>" not in open(work + "/prompt.opencode").read():
        fail("a model that sees was not sent the image")
    chat.send("/model auto\r")
    chat.expect(r"model auto · effort auto\n\n")

    # An agent that says and does nothing has not done anything.
    chat.send("MUTE")
    go(chat, "OpenCode")
    chat.expect(r"▲ Ended after \d+s without an answer")

    # Deleting the placeholder leaves the image out, and thinking can be hidden.
    thoughts = chat.screen.text().count("✻ Thinking")
    chat.send("/thinking off\r")
    chat.expect(r"thinking off")
    chat.send(f"\x1b[200~'{shot}'\x1b[201~")
    chat.expect(r"│ > \[Image #4\] +│")
    chat.send("\x15plain words")
    go(chat, "OpenCode")
    chat.expect(r"plain words\n(?:[^\n]*\n)*Blind reply\.")
    if "ocr_text" in open(work + "/prompt.opencode").read().split("plain words")[-1]:
        fail("a deleted image was sent")
    if chat.screen.text().count("✻ Thinking") != thoughts:
        fail("thinking was shown after it was switched off")
    chat.send("\x1b[200~/no/such.png\x1b[201~")  # not a file: left as it is
    chat.expect(r"│ > /no/such\.png +│")
    chat.send("\x15")
    chat.pump(1)
    chat.leave()


def options(work):
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.expect(r"● AGY")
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
    if not mouse_on(chat):
        fail("the tabs cannot be clicked after the list closed")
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


def during(work):
    """Commands do not wait for a run, and what they change holds from the next message."""
    def saved():
        text = ""
        for root, _, names in os.walk(work + "/sessions"):
            text += "".join(open(os.path.join(root, n)).read() for n in names if n.endswith(".json") and n != "index.json")
        return text

    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.send("SLOW please\r")
    chat.expect(r"│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("y")
    chat.expect(r"Working with AGY")
    chat.send("/options\r")
    chat.expect(r"Options for this session · from the next message")
    click(chat, "SOLID")
    chat.expect(r"❯ \[x\] SOLID")
    chat.send("\x03")  # closes the list, not the run
    chat.expect(r"│ > Type to queue a message, or / for commands")
    chat.send("/options review on\r")
    chat.expect(r"review on · from the next message")
    chat.send("/effort high\r")
    chat.expect(r"effort high · from the next message")
    chat.send("/budget saver\r")
    chat.expect(r"budget saver · agent AGY · model auto · effort high · from the next message")
    chat.send("/model\r")
    chat.expect(r"❯ auto[^\n]*\n[^\n]*beta-2|beta-2")
    chat.send("bet\r")
    chat.expect(r"model beta-2 · effort high · from the next message")
    chat.send("/status\r")
    chat.expect(r"  session  \S")
    chat.send("/nonsense\r")
    chat.expect(r"Unknown command /nonsense")
    if "queued:" in chat.screen.text():
        fail("a command was queued")
    if not re.search(r"Working with AGY", chat.screen.text()):
        fail("a command ended the run")
    now = saved()
    if '"solid"' in now or re.search(r'"reviewEnabled": ?true', now) or "beta-2" in now:
        fail("a change reached the run under way:\n" + now)

    # It is still there after a look at another session.
    chat.send("/clear\r")
    chat.expect(r"/help for commands")
    chat.expect(r"│ > Ask anything")
    title = next(line for line in chat.screen.pane().split("\n") if "×" in line)
    press(chat, 6, chat.screen.whole_pane().split("\n").index(title) + 1)
    chat.expect(r"Working with AGY")
    chat.expect(r"model beta-2 · effort high")
    chat.send("/options\r")
    chat.expect(r"\[x\] SOLID")
    chat.send("\x1b", 1)
    chat.send("/exit\r")
    chat.expect(r"An agent is still working")
    chat.send("\x1b", 1)
    chat.expect(r"■ Stopped")
    chat.expect(r"│ > Ask anything")
    now = saved()
    for pattern in (r'"solid"', r'"reviewEnabled": ?true', r'beta-2'):
        if not re.search(pattern, now):
            fail(f"after the run the session did not get {pattern}:\n{now}")
    chat.send("hi\r")
    chat.expect(r"│ Run with AGY · beta-2\?")
    chat.pump(0.8)
    chat.send("n")
    chat.expect(r"│ > Ask anything")

    chat.send("SLOW again\r")
    chat.expect(r"│ Run with AGY")
    chat.pump(0.8)
    chat.send("y")
    chat.expect(r"Working with AGY")
    chat.send("/exit\r")
    chat.expect(r"An agent is still working[^\n]*\n(?:[^\n]*\n)*[^\n]*Type to queue")
    chat.leave("/exit\r")


def folder():
    work = tempfile.mkdtemp()
    for name in ("home", "bin", "proj", "sessions", "settings/Pluminate"):
        os.makedirs(f"{work}/{name}")
    with open(work + "/bin/agy", "w") as f:
        f.write(FAKE_AGY)
    os.chmod(work + "/bin/agy", 0o755)
    with open(work + "/home/.profile", "w") as f:
        f.write(f'PATH="{work}/bin:$PATH"\n')
    with open(work + "/settings/Pluminate/Pluminate.ini", "w") as f:
        f.write("[ai]\nharness\\orchestratorMode=suggest\nharness\\autoRunOptIn=true\n")
    open(work + "/proj/file.txt", "w").write("one\n")
    return work


def basics(work):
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
    chat.expect(r"effort high\n\n[^\n]*● AGY[^\n]*\n╭")
    chat.send("/model\r", 1)  # --cli agy is already chosen
    chat.expect(r"│ Model: ")
    chat.send("bet")
    chat.expect(r"│ Model: bet +│\n╰─+╯\n❯ beta-2  agy\n +1 of 1")
    chat.send("\r")
    chat.expect(r"model beta-2 · effort high\n\n[^\n]*● AGY[^\n]*\n╭")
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
    chat.expect(r"Working with AGY… +\d+s · Esc to stop\n\n(?:[^\n]*\n)??[^\n]*● AGY[^\n]*\n╭")
    chat.expect(r"│ > half a thoughty")
    chat.expect(r"The answer has \*?\*?two")  # the unfinished line shows while it streams

    chat.send("\x15never mind\r")
    chat.expect(r"queued: never mind × *\n")
    click_word(chat, "×")  # the lowest is the queued row's
    chat.pump(0.3)
    if "queued:" in chat.screen.text():
        fail("the × did not cancel the queued message")
    chat.send("and then this\r")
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
    # Shift-Enter (CSI u and modifyOtherKeys) inserts a newline; Cmd-Left/Right jump to line start/end.
    chat.send("one\x1b[13;2utwo\x1b[27;2;13~three")
    chat.expect(r"│ > one +│\n│   two +│\n│   three +│\n╰")
    chat.send("\x1b[1;9Dstart-\x1b[1;9C-end")
    chat.expect(r"│   start-three-end +│\n╰")
    chat.send("\x03")
    chat.expect(r"│ > Ask anything")

    # Focus reports (ESC [ I and ESC [ O) are not keys: they type nothing and keep a selection.
    drag(chat, "The answer", "All done.")
    chat.send("\x1b[O", 0.2)
    chat.send("\x1b[I", 0.2)
    if "characters selected" not in chat.screen.text():
        fail(f"focus reports dropped the selection:\n{chat.screen.text()}")
    chat.expect(r"│ > Ask anything")  # nothing was typed into the box
    chat.send("x" * 300 + "END", 1)  # a typed key clears the selection, as before
    chat.expect(r"END +│\n╰")
    chat.send("\x15")
    chat.send("\x1b[A")  # history
    chat.expect(r"│ > and then this")
    chat.send("\x15")

    # What is between backticks is gray, in the box and in the echoed message.
    gray = b"\x1b[90m`ls -la`\x1b[0m"
    chat.send("run `ls -la` now", 0.5)
    chat.expect(r"│ > run `ls -la` now +│\n╰")
    if gray not in chat.raw:
        fail("quoted text in the box is not gray")
    sent = len(chat.raw)
    chat.send("\r")
    chat.expect(r"> run `ls -la` now")
    chat.expect(r"│ Run with AGY\?")
    # The sent message sits on its own background, where a lighter gray reads better.
    if b"\x1b[37;48;5;24m`ls -la`\x1b[0m" not in chat.raw[sent:]:
        fail("quoted text in the sent message is not set apart on the message's background")
    chat.pump(0.8)
    chat.send("n")
    chat.expect(r"│ > Ask anything")

    chat.send("SLOW please\r", 0.2)
    chat.expect(r"│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("\r")
    chat.expect(r"Working with AGY")
    chat.send("\x1b", 1)
    chat.expect(r"Stopping…")
    chat.expect(r"│ > Ask anything")
    if re.search(r"Working with AGY…[^\n]*\n\n(?:[^\n]*\n)??[^\n]*● AGY[^\n]*\n╭", chat.screen.text()):
        fail("the working line stayed after Esc")
    chat.leave()

    chat = Chat(work, cols=100)
    chat.expect(r"│ > Ask anything")
    os.kill(child_of_chat(chat), signal.SIGTERM)
    chat.leave(data="")


def quietly(work, extra=""):
    """No question before a run."""
    os.makedirs(work + "/settings/Pluminate", exist_ok=True)
    with open(work + "/settings/Pluminate/Pluminate.ini", "w") as f:
        f.write("[ai]\nharness\\orchestratorMode=auto\n" + extra)


def script(work, name, text):
    with open(f"{work}/bin/{name}", "w") as f:
        f.write(text)
    os.chmod(f"{work}/bin/{name}", 0o755)
    if name == "pbcopy":  # macOS looks a new program over the first time it runs, which can take seconds
        os.system(f"'{work}/bin/pbcopy' < /dev/null; rm -f '{work}/copied'")


def copying(work):
    """Text is selected with the mouse although tabs and agents can be clicked."""
    script(work, "pbcopy", '#!/bin/sh\ncat > "$(dirname "$0")/../copied"\n')
    script(work, "xclip", '#!/bin/sh\ncat > "$(dirname "$0")/../copied"\n')
    quietly(work)
    script(work, "agy", FAKE_AGY.replace("All done.", "This line is long enough that it has to be wrapped onto the next row of the screen, twice in fact if not more.\\n\\nAll done."))
    copied = lambda: copied_text(chat, work)
    chat = Chat(work, cols=60)
    chat.expect(r"● AGY")
    chat.send("tell me\r")
    chat.expect(r"✓ Done in")
    chat.pump(1)
    if not mouse_on(chat):
        fail("nothing can be clicked")
    chat.send("review current changes")
    before = chat.screen.text()
    raw = drag(chat, "current", "changes")
    if raw != "current changes":
        fail("the selection is not shown")
    chat.expect(r"  15 characters selected · (?:Cmd|Ctrl)-C copies")
    if chat.screen.marked() != "current changes":
        fail(f"{chat.screen.marked()!r} is marked after the button is up")
    text = copied()
    if text != "current changes":
        fail(f"copied {text!r}")
    chat.expect(r"  Copied 15 characters\n?")
    chat.expect(r"/ commands")  # and the footer is back
    if chat.screen.text() != before:
        fail(f"selecting left a mark:\n{before}\n-----\n{chat.screen.text()}")
    drag(chat, "The answer", "All done.")
    want = ("The answer has two parts.\nThis line is long enough that it has to be wrapped onto the next row of the screen, twice in fact "
            "if not more.\n\nAll done.")
    text = copied()
    if text.replace("parts.\n\n", "parts.\n") != want:
        fail(f"copied {text!r}")
    drag(chat, "current", "full auto")  # out of the box: without its frame
    text = copied()
    if text != "current changes\n  proj │ AGY │ full auto":
        fail(f"copied {text!r}")

    def triple(word):
        column, row = find(chat, word)
        chat.send("".join(f"\x1b[<0;{x};{row}M\x1b[<0;{x};{row}m" for x in (column + 1, column + 1, column + 2)))

    def double(word, slip=0):
        """By a hand that moves a little."""
        column, row = find(chat, word)
        x = column + 2  # sent in one go, as on a busy machine they could come too far apart
        chat.send("".join(f"\x1b[<0;{at};{row}M\x1b[<32;{at + slip};{row}M\x1b[<0;{at + slip};{row}m" for at in (x, x + slip)))
        chat.pump(0.3)

    for word, slip in (("wrapped", 0), ("wrapped", 1), ("screen", 0), ("changes", 1)):  # "screen," without its comma
        double(word, slip)
        marked, text = chat.screen.marked(), copied()
        if text != word or marked != word:
            fail(f"a double click on {word!r} copied {text!r} and marked {marked!r}")
    long = "This line is long enough that it has to be wrapped onto the next row of the screen, twice in fact if not more."
    for word, line in (("wrapped", long), ("twice in", long), ("Manages", "  Manages the AI CLIs installed on this computer, with your instructions"),
                       ("changes", "review current changes")):  # all of its rows, and never the frame of the box
        triple(word)
        marked, text = chat.screen.marked(), copied()
        if text != line or marked.replace(" ", "") != line.replace(" ", ""):
            fail(f"a triple click on {word!r} copied {text!r} and marked {marked!r}")
    double("changes")
    chat.pump(3)  # the footer has changed back below it
    if chat.screen.marked() != "changes":
        fail(f"{chat.screen.marked()!r} is marked after a while")
    chat.send("\x1b", 0.5)
    if chat.screen.marked() or not mouse_on(chat):
        fail("Esc did not take just the mark away")
    double("wrapped")
    chat.send("\x15")
    if chat.screen.marked():
        fail("it stayed marked after typing")
    chat.send("again\r")
    chat.expect(r"Working with")
    double("wrapped")
    chat.expect(r"> again\n(?:[^\n]*\n)*✓ Done in")  # and it moves up with the text
    chat.pump(1)
    if os.path.exists(work + "/copied"):
        fail("something was copied that nobody asked for")
    if chat.screen.marked() != "wrapped":
        fail(f"{chat.screen.marked()!r} is marked after more output:\n{chat.screen.text()}")
    click_word(chat, "All done.")
    if chat.screen.marked():
        fail(f"{chat.screen.marked()!r} is still marked after a click")

    # Cmd-C sent as CSI u with nothing selected leaves a run alone.
    chat.send("again\r")
    chat.expect(r"Working with")
    chat.send("\x1b[99;9u", 0.3)
    for _ in range(100):
        if "Stopping" in chat.screen.text():
            fail("Cmd-C with nothing selected stopped the run")
        if "Working with" not in chat.screen.text():
            break
        chat.pump(0.1)
    else:
        fail(f"the run did not finish after Cmd-C:\n{chat.screen.text()}")
    chat.expect(r"│ > (?:Ask anything|Run the tests)")  # idle again, maybe with a suggestion
    chat.pump(1)

    # During a run the first Ctrl-C copies and the next one stops it.
    chat.send("again\r")
    chat.expect(r"Working with")
    double("wrapped")
    if copied() != "wrapped" or "Stopping" in chat.screen.text():
        fail("Ctrl-C with something selected did not just copy")
    chat.send("\x03")
    chat.expect(r"Stopping…")
    chat.expect(r"│ > Ask anything")

    # Ctrl-C sent as a CSI sequence (e.g. CSI u) also copies the selection.
    double("wrapped")
    chat.expect(r"characters? selected · (?:Cmd|Ctrl)-C copies")
    chat.send("\x1b[99;5u", 0.1)
    chat.expect(r"  Copied \d+ character")
    for _ in range(50):
        if os.path.exists(work + "/copied") and os.path.getsize(work + "/copied"):
            chat.pump(0.2)
            text = open(work + "/copied").read()
            os.unlink(work + "/copied")
            break
        chat.pump(0.1)
    else:
        fail("CSI u Ctrl-C did not copy")
    if text != "wrapped":
        fail(f"CSI u Ctrl-C copied {text!r}")

    # Cmd-C sent as CSI u copies the selection too, and without one does not arm exit.
    double("wrapped")
    text = copied_text(chat, work, "\x1b[99;9u")
    if text != "wrapped":
        fail(f"CSI u Cmd-C copied {text!r}")
    for _ in range(2):  # a second one would leave if the first had armed it
        chat.send("\x1b[99;9u", 0.5)
        if "again to exit" in chat.screen.text():
            fail("Cmd-C with nothing selected armed exit")
    if os.path.exists(work + "/copied"):
        fail("Cmd-C with nothing selected copied something")

    # Back to a session, by a hand that is not still.
    click_pane(chat, "New")
    chat.expect(r"next prompt starts a new session")
    click_pane(chat, "×", slip=1, on=chat.screen.pane().split("\n")[4][5:9])
    chat.expect(r"> tell me\n")
    chat.expect_pane(r"▸  ")
    chat.leave()


GIT_OPENCODE = r"""#!/bin/sh
work=$(dirname "$0")/..
case "$*" in models*|api*) exit 0 ;; *'output ONLY the title'*) echo '{"type":"text","part":{"text":"Fake Title"}}'; exit 0 ;; esac
case "$*" in *'"findings"'*) # AGY is the usual agent, so this one reviews
    echo review >> "$work/calls"; sleep 1; printf '{"type":"text","part":{"text":"%s"}}\n' "$(cat "$work/review")"; exit 0 ;; esac
printf '%s\n' "$*" > "$work/prompt.opencode"
echo opencode >> "$work/calls"
sleep 1
if [ ! -e "$work/lie" ]; then
    git add -A && git commit -qm "Change the file" && case "$*" in *"Then push"*) git push -q origin HEAD ;; esac
fi
echo '{"type":"text","part":{"text":"Committed it."}}'
echo '{"type":"step_finish","part":{"reason":"stop","cost":0,"tokens":{"input":10,"output":3,"reasoning":0,"cache":{"read":0,"write":0}}}}'
"""

GIT_AGY = r"""#!/bin/sh
work=$(dirname "$0")/..
say() { printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$1"; }
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
models*) exit 0 ;;
*'output ONLY the title'*) say "Fake Title" ;;
*'Output ONLY the suggested message'*) say "Run the tests" ;;
*'"remaining"'*) echo verify >> "$work/calls"; say "$(cat "$work/verify")" ;;
*'"findings"'*) echo review >> "$work/calls"; printf '%s' "$*" > "$work/prompt.review"; sleep 1; say "$(cat "$work/review")" ;;
*'commit the uncommitted'*) echo agy-commit >> "$work/calls"; git add -A; git commit -qm "By the other" ; say "Committed." ;;
*EDITS*) echo edit >> "$work/calls"; echo more >> file.txt
    echo '{"event":"step_update","step_update":{"step_type":"tool","state":"DONE","tool_name":"edit_file","tool_info":{"name":"edit_file","parameters":{"Path":"file.txt"}}}}'
    say "Edited." ;;
*) echo plain >> "$work/calls"; say "Plain reply." ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
"""


def commits(work):
    """A review, then a commit by a cheap agent, which git confirms; problems hold it back."""
    quietly(work, "harness\\minReviewComplexity=trivial\n")
    script(work, "opencode", GIT_OPENCODE)
    script(work, "agy", GIT_AGY)
    proj = work + "/proj"
    git = lambda args, where=proj: os.popen(f"cd '{where}' && git {args} 2>&1").read().strip()
    os.system(f"git init -q --bare '{work}/remote.git'; cd '{proj}' && git init -q -b trunk && git config user.name T && "
              f"git config user.email t@example.com && git add . && git commit -qm one && git remote add origin '{work}/remote.git'")
    calls = lambda: open(work + "/calls").read().split()
    def review(findings):
        with open(work + "/review", "w") as f:
            f.write(json.dumps({"findings": findings, "evidence": "looked"}).replace('"', '\\"'))
    def change():
        open(work + "/calls", "w").close()
        with open(proj + "/file.txt", "a") as f:
            f.write("change\n")

    chat = Chat(work, cols=110)
    chat.expect(r"● OpenCode")
    chat.send("/cli auto\r")
    change()
    review([])
    chat.send("review current changes then commit and push them\r", 0.1)
    chat.expect(r"\n  \S Review current changes[^\n]*\n  ○ Commit and push  OpenCode big-pickle\n")
    chat.expect(r"\n  ✓ Review current changes[^\n]*no problems\n  \S Commit and push  OpenCode big-pickle · \d+s\n")
    chat.expect(r"◆ 2 of 2 steps done\n  ✓ Review current changes — no problems\n  ✓ Commit and push — \w+ Change the file · pushed\n\n✓ Done in")
    if git("log -1 --format=%s trunk", work + "/remote.git") != "Change the file" or calls() != ["review", "opencode"]:
        fail(f"not pushed, or not in order: {calls()}\n{chat.screen.text()}")
    chat.send("hello\r")  # goes back to the usual agent
    chat.expect(r"Plain reply\.")

    change()
    review(["file.txt: wrong"])
    head = git("rev-parse HEAD")
    chat.send("review current changes then commit and push them\r")
    chat.expect(r"Not done: Commit and push\n[^\n]*found 1 problem\. Say “fix them, then commit and push”, or “commit and push anyway”")
    chat.expect(r"– Commit and push — held: the check found 1 problem\n\n▲ Finished in \S+ with 1 open review finding")
    if git("rev-parse HEAD") != head or "opencode" in calls():
        fail("it was committed although the review found a problem")
    chat.send("commit anyway\r")
    chat.expect(r"commit anyway\n◆ OpenCode · opencode/big-pickle · trivial task\n\nCommitted it\.\n\n✓ Done")
    if git("rev-parse HEAD") == head or git("rev-parse trunk", work + "/remote.git") == git("rev-parse HEAD"):
        fail("it was not committed, or pushed without being asked")

    # Review switched on for the session: what a step changed is reviewed before it is committed.
    open(work + "/calls", "w").close()
    review([])
    chat.send("/options review on\r")
    chat.send("fix the EDITS bug and commit\r")
    chat.expect(r"✓ Fix the EDITS bug\n  ✓ Commit — \w+ Change the file\n")
    if calls() != ["edit", "review", "opencode"]:
        fail(f"wrong order: {calls()}")

    # So is verification, and whatever it does not confirm holds the commit and is not called done.
    chat.send("/options review off\r")
    chat.send("/options verify on\r")
    for answer, note in (('{"complete":true,"requirements":[],"remaining":[]}', None),
                         ('{"complete":false,"requirements":[],"remaining":["tests"]}', "found 1 problem"),
                         ('{"complete":false,"requirements":[{"requirement":"r","satisfied":false,"evidence":"e"}],"remaining":[]}', "(?:found|could not)[^\\n]*"),
                         ("not JSON", "could not be completed")):
        open(work + "/calls", "w").close()
        with open(work + "/verify", "w") as f:
            f.write(answer.replace('"', '\\"'))
        head = git("rev-parse HEAD")
        chat.send("/clear\r")
        chat.expect(r"\A\s*(?:[^\n]*\n){0,12}[^\n]*│ > Ask anything")
        chat.send("/options verify on\r")
        chat.send("fix the EDITS bug and commit\r")
        if note:
            chat.expect(rf"– Commit — held: the check {note}\n\n▲ Finished in \S+, but “Commit” was held back")
        else:
            chat.expect(r"✓ Commit — \w+ Change the file\n\n✓ Done")
        if calls() != ["edit", "verify"] + ([] if note else ["opencode"]) or (git("rev-parse HEAD") == head) != bool(note):
            fail(f"{answer}: {calls()}\n{chat.screen.text()}")
        chat.pump(0.5)
    chat.send("/options verify off\r")

    # An agent that only says that it committed is not believed, and another one does it.
    change()
    open(work + "/lie", "w").close()
    chat.send("commit\r")
    chat.expect(r"OpenCode could not do step 1 · trying AGY\n[^\n]*still uncommitted")
    chat.expect(r"still uncommitted[^\n]*\n(?:[^\n]*\n)*Committed\.\n\n✓ Done")
    if calls() != ["opencode", "agy-commit"] or git("status --porcelain"):
        fail(f"the commit was not taken over: {calls()}")

    chat.send("/steps off\r")
    chat.send("review it then commit EDITS\r")
    chat.expect(r"review it then commit EDITS\n(?:[^\n]*\n)*Edited\.\n(?:[^\n]*\n)*✓ Done")
    if "steps done" in chat.screen.text().split("review it then")[1]:
        fail("it was split although that is off")
    chat.leave()


PLAN = {"steps": [
    {"title": "Build the models", "detail": "ONE", "files": ["a.txt"], "kind": "edit"},
    {"title": "Build the player", "detail": "TWO", "files": ["b.txt"], "kind": "edit"},
    {"title": "Extend the models", "detail": "THREE", "files": ["a.txt"], "kind": "edit"},
    {"title": "Wire it all up", "detail": "FOUR", "after": [1, 2, 3], "files": ["c.txt"], "kind": "edit"},
    {"title": "Push it", "after": [4], "kind": "git"}]}

PLAN_AGY = r"""#!/bin/sh
work=$(cd "$(dirname "$0")/.." && pwd)
line() { printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$1"; }
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
models*) exit 0 ;;
*'output ONLY the title'*) line "Fake Title" ;;
*'Plan the work below'*) sleep 1; case "$*" in *GARBAGE*) line "I would rather not." ;; *) cat "$work/plan" ;; esac ;;
*'Do only step'*)
    n=$(printf '%s' "$*" | sed -n 's/.*Do only step \([0-9]\).*/\1/p')
    if [ -e "$work/slow" ]; then sleep 61 & echo $! >> "$work/pids"; wait; fi
    echo "start $n" >> "$work/log"
    echo '{"event":"step_update","step_update":{"step_type":"tool","state":"DONE","tool_name":"edit_file","tool_info":{"name":"edit_file","parameters":{"Path":"x.txt"}}}}'
    echo "$n" >> "out$n.txt"
    line "Half of $n "; sleep 2; line "and the rest."
    echo "end $n" >> "$work/log" ;;
*) line "In one piece." ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
"""


def splits(work):
    """An agent splits a large request; steps run side by side where they cannot get in each other's way."""
    quietly(work)
    script(work, "agy", PLAN_AGY)
    os.system(f"cd '{work}/proj' && git init -q -b trunk && git add . && git -c user.name=T -c user.email=t@example.com commit -qm one")
    with open(work + "/plan", "w") as f:
        f.write(json.dumps({"event": "step_update", "step_update": {"step_type": "agent_response", "text_delta": json.dumps(PLAN)}}) + "\n")
    chat = Chat(work, cols=100)
    chat.expect(r"● AGY")
    ask = "build an azan app with a chooser, a qibla, a calendar and alarms for every prayer"
    chat.send(ask + "\r", 0.1)
    chat.expect(r"Thinking through the steps with AGY…")
    chat.expect(r"◆ Plan · 4 steps\n")  # nobody asked for a push
    chat.expect(r"\n  \S Build the models  AGY · \d+s · Edit x\.txt\n  \S Build the player  AGY · \d+s · Edit x\.txt\n"
                r"  ○ Extend the models  AGY\n  ○ Wire it all up  AGY · after 1, 2, 3\n[^\n]*0 of 4 steps done, 2 running side by side…")
    chat.send("/new\r")  # and carries on in the background
    chat.expect_pane(SPINNER + " Fake Title")
    if "Build the" in chat.screen.text():
        fail("the plan is shown in another tab")
    chat.expect_pane(r"● Fake Title")
    click_pane(chat, "● Fake Title")
    chat.expect(r"◆ 4 of 4 steps done\n  ✓ Build the models\n(?:  ✓ [^\n]*\n){3}\n✓ Done in \S+ · 4 files changed")
    shown = chat.screen.text()
    for n, title in enumerate(("Build the models", "Build the player", "Extend the models", "Wire it all up"), 1):
        if not re.search(rf"▸ Step {n} of 4 · {title} · AGY[^\n]*\nHalf of {n} and the rest\.\n", shown):
            fail(f"step {n} is not shown whole under its title:\n{shown}")
    log = open(work + "/log").read().splitlines()
    at = log.index
    if not (at("start 2") < at("end 1") < at("start 3") and at("start 1") < at("end 2") and at("start 4") > max(at("end 2"), at("end 3"))):
        fail(f"wrong order: {log}")
    if len(log) != 8:
        fail(f"steps ran more than once: {log}")

    open(work + "/slow", "w").close()
    chat.send(ask + "\r")
    chat.expect(r"2 running side by side")
    for _ in range(100):
        chat.pump(0.1)
        if os.path.exists(work + "/pids") and len(open(work + "/pids").read().split()) == 2:
            break
    chat.send("\x1b", 1)
    chat.expect(r"■ Stopped after")
    alive = [p for p in open(work + "/pids").read().split() if os.system(f"kill -0 {p} 2>/dev/null") == 0]
    if alive or len(open(work + "/log").read().splitlines()) != 8:
        fail(f"steps went on after Esc: {alive}")
    chat.expect(r"│ > Ask anything")

    chat.send("GARBAGE: " + ask + "\r")
    chat.expect(r"In one piece\.\n\n✓ Done")
    chat.leave()

    # Without a terminal it is all there as plain text, and as JSON.
    os.unlink(work + "/slow")
    env = (f"env -i HOME='{work}/home' CFFIXED_USER_HOME='{work}/home' SHELL=/bin/sh PATH='{work}/bin:/usr/bin:/bin' "
           f"PL_AI_SESSION_DIR='{work}/sessions' PL_AI_MEMORY_DIR='{work}/memory' PL_SETTINGS_DIR='{work}/settings' '{BINARY}' -C '{work}/proj' -p '{ask}' --cli agy")
    plain, lines = os.popen(env + " 2>&1 < /dev/null"), os.popen(env + " --json 2>/dev/null < /dev/null")
    shown = plain.read()
    if plain.close() or "◆ Plan · 4 steps" not in shown or shown.count("and the rest.") != 4 or "4 of 4 steps done" not in shown or "\x1b" in shown:
        fail(f"a plan without a terminal:\n{shown}")
    events = [json.loads(line) for line in lines]
    plans = [e["event"]["meta"]["plan"] for e in events if "plan" in e.get("event", {}).get("meta", {})]
    if len(plans) != 2 or [s["state"] for s in plans[-1]] != ["done"] * 4 or events[-1]["state"] != "completed":
        fail(f"a plan as JSON: {plans} {events[-1]}")


LONG_AGY = FAKE_AGY.replace("say 'The answer", "for i in $(seq 1 60); do say \"line $i of the long answer\\\\n\"; done; say 'The answer")


def scrolling(work):
    """The conversation scrolls beside the pane; the box and the pane stay where they are."""
    quietly(work)
    script(work, "pbcopy", '#!/bin/sh\ncat > "$(dirname "$0")/../copied"\n')
    script(work, "agy", LONG_AGY)
    chat = Chat(work, cols=56, high=24)
    chat.expect(r"● AGY")
    chat.send("tell me\r")
    chat.expect(r"✓ Done in")
    pane = chat.screen.pane()
    if "▸" not in pane or len(chat.screen.rows) != 24:
        fail(f"no pane at 80 by 24:\n{pane}")
    bottom = chat.screen.text().split("\n")
    if not bottom[-1].startswith("  agent AGY") or len(bottom) != 24:
        fail("the box is not at the bottom")
    chat.send("\x1b[<64;40;5M" * 5)
    chat.expect(r"\n  ↓ 10 more rows")
    held = chat.screen.text().split("\n")
    if held[10:12] != bottom[0:2] or chat.screen.pane() != pane:
        fail("the wheel did not move the conversation by itself")
    chat.send("\x1b[5;2~" * 9)
    chat.expect(r"^✻ askagents")
    drag(chat, "Manages", "computer")
    text = copied_text(chat, work)
    if text != "Manages the AI CLIs installed on this computer":
        fail(f"scrolled up, {text!r} was copied")
    chat.send("\x1b[6~" * 2)
    drag(chat, "line 21 of", "line 23 of")
    text = copied_text(chat, work)
    if text != "line 21 of the long answer\nline 22 of the long answer\nline 23 of":
        fail(f"copied {text!r}")
    drag(chat, "line 21 of", "line 23 of")
    chat.send("\x1b", 0.3)  # the mark goes, then to the end
    if chat.screen.marked():
        fail("Esc left the mark")
    chat.send("\x1b", 0.3)
    chat.expect(re.escape(bottom[0]) + r"\n(?:[^\n]*\n)*  agent AGY")

    # What comes in does not move what is being read, nor does another width.
    chat.send("again\r")
    chat.expect(r"Working with")
    chat.send("\x1b[<64;40;5M" * 14)
    first = chat.screen.text().split("\n")[0]
    chat.expect(r"more rows")
    chat.pump(3)
    if chat.screen.text().split("\n")[0] != first or first == "":
        fail(f"it moved from {first!r}:\n{chat.screen.text()}")
    chat.resize(120, 30)
    chat.expect(r"╭─{89}╮")
    if chat.screen.text().split("\n")[0] != first:
        fail(f"another width moved it from {first!r}:\n{chat.screen.text()}")
    chat.send("/usage\r")
    chat.expect(r"This session\n(?:[^\n]*\n)*  agent AGY")
    chat.resize(80, 12)
    chat.expect(r"│ > (Ask|Run the tests)")  # the hint, or the suggested next message
    chat.resize(80, 5)
    chat.pump(0.5)
    chat.resize(80, 24)
    chat.expect(r"│ > (Ask|Run the tests)")  # the hint, or the suggested next message
    chat.leave()
    shown = chat.screen.text()  # the way out leaves the conversation behind, and nothing else
    if chat.screen.normal is not None or "> tell me" not in shown or shown.count("line 60 of the long answer") != 2 or "╭" in shown or "Sessions" in shown:
        fail(f"left behind:\n{shown}")
    if mouse_on(chat):
        fail("the mouse stayed taken")


def switching(work):
    """Sessions can be changed at any moment, and there can be more than fit."""
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    index = []
    for n in range(30):
        summary = {"id": f"s-{n}", "title": f"Number {n:02}", "projectPath": work + "/proj", "createdMs": 1000 + n, "updatedMs": 1000 + n,
                   "isOpenTab": True, "turnCount": 2}
        index.append(summary)
        with open(f"{work}/sessions/s-{n}.json", "w") as f:
            json.dump({**summary, "turns": [{"id": "t1", "role": "user", "text": f"question {n}"}],
                       "timeline": [{"id": "u1", "kind": "user", "title": "You", "body": f"question {n}"}]}, f)
    with open(work + "/sessions/index.json", "w") as f:
        json.dump(index, f)
    chat = Chat(work, cols=60, high=24)
    open_tabs(chat, [f"s-{n}" for n in range(30)])
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯\n   Number 13 +×\n(?:   Number \d+ +×\n){16}   \+13 more$")
    click_pane(chat, "Search sessions")
    chat.send("Number 25")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Number 25 +× │\n╰─+╯\n   Number 25 +×$")
    chat.send("\x1b")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯\n   Number 13 +×\n(?:   Number \d+ +×\n){16}   \+13 more$")
    click_pane(chat, "Search sessions")
    chat.send("Number 25")
    chat.expect_pane(r"│ Number 25 +× │")
    click_pane(chat, "│ Number 25", on="×")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯\n   Number 13 +×\n(?:   Number \d+ +×\n){16}   \+13 more$")
    click_pane(chat, "+13 more")
    chat.expect(r"Resume a session")
    click_pane(chat, "Number 16")  # closes the list
    chat.expect(r"> question 16\n")
    chat.expect(r"│ > Ask anything")
    chat.expect_pane(r"▸  Number 16")

    # The wheel and a middle click scroll the list to what did not fit.
    resting = chat.screen.pane()
    chat.send("\x1b[<65;5;10M" * 40)
    chat.expect_pane(r"Number 00 +×$")
    chat.send("\x1b[<64;5;10M" * 40)
    if chat.screen.pane() != resting:
        fail(f"the list did not come back:\n{chat.screen.pane()}")
    middle = "\x1b[<1;5;6M\x1b[<1;5;6m"
    chat.send(middle, 0.5)
    if "◆" not in chat.screen.pane() or "◆" in chat.screen.text():
        fail(f"no marker in the list, or one elsewhere:\n{chat.screen.pane()}")
    chat.send("\x1b[<35;5;24M", 1.5)
    chat.expect_pane(r"Number 00 +×$")
    chat.send(middle, 0.5)
    if "◆" in chat.screen.pane():
        fail("a second middle click left the marker")
    click_pane(chat, "Number 00")
    chat.expect(r"> question 0\n")
    chat.expect_pane(r"▸  Number 00")  # and is in sight
    chat.send("\x1b[<65;5;10M" * 40)  # which has pushed this one out of sight
    click_pane(chat, "Number 12")
    chat.expect(r"> question 12\n")
    chat.send("\x1b[<64;5;10M" * 40)
    chat.expect_pane(r"▸  Number 12")

    # And the conversation, once there is more of it than fits.
    chat.send("/help\r")
    chat.send("/help\r")
    end = chat.screen.text()
    middle = "\x1b[<1;45;6M\x1b[<1;45;6m"
    chat.send(middle, 0.5)
    if "◆" not in chat.screen.text() or "◆" in chat.screen.pane():
        fail(f"no marker in the conversation, or one elsewhere:\n{chat.screen.text()}")
    chat.send("\x1b[<35;45;1M", 0.5)
    chat.expect(r"more rows · Esc for the latest")
    chat.send("\x1b[<35;45;24M", 2.5)
    chat.send("\x1b", 0.5)
    if chat.screen.text() != end:
        fail(f"scrolling down did not get back to the end:\n{chat.screen.text()}")

    chat.send("explain this\r")
    chat.expect(r"│ Run with AGY\?")
    click_pane(chat, "Number 16")
    chat.expect(r"> question 16\n")
    chat.expect(r"│ > Ask anything")
    chat.expect_pane(r" \? Number 12")
    click_pane(chat, "Number 12")
    chat.expect(r"> explain this\n(?:[^\n]*\n)*│ Run with AGY\?")
    chat.pump(0.8)
    chat.send("n")
    chat.expect(r"Not run")
    click_pane(chat, "Number 17", on="×")
    chat.expect(r"Closed: Number 17")
    row19 = chat.screen.pane_top() + chat.screen.pane().split("\n").index(next(l for l in chat.screen.pane().split("\n") if "Number 19" in l)) + 1
    chat.send(f"\x1b[<1;5;{row19}M\x1b[<1;5;{row19}m", 0.5)
    chat.expect(r"Closed: Number 19")
    os.kill(child_of_chat(chat), signal.SIGTERM)
    chat.leave(data="")
    if chat.screen.normal is not None or "> explain this" not in chat.screen.text():
        fail("SIGTERM did not give the terminal back")


def beside(work):
    """A wide terminal shows the changes and the shared media in a pane on the right."""
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    script(work, "open", '#!/bin/sh\necho "$1" >> "$(dirname "$0")/../opened"\n')
    script(work, "xdg-open", '#!/bin/sh\necho "$1" >> "$(dirname "$0")/../opened"\n')
    for name in ("mine.png", "their shot.png", "checked.png", "listed.png"):
        open(f"{work}/proj/{name}", "w").write("image")
    diff = "@@ -1 +1,40 @@\n-one\n" + "".join(f"+added line {n}\n" for n in range(1, 41)) + "+\tindented\n+" + "long " * 30 + "end\n"
    events = [
        {"id": "u1", "kind": "user", "title": "You", "body": "look at this", "meta": {"attachments": [work + "/proj/mine.png"]}},
        {"id": "t1", "kind": "tool", "title": "read_file", "body": "read", "detail":
            json.dumps({"parameters": {"Path": work + "/proj/their shot.png"}, "output": "listed.png"})},
        {"id": "a1", "kind": "assistant", "title": "AGY", "body": "I checked `checked.png` and mine.png, not gone.png."},
        {"id": "d1", "kind": "diff", "title": "1 file changed", "body": "", "meta":
            {"files": [{"path": "src/file.txt", "ins": 41, "del": 1, "diff": diff}]}},
    ]
    index = []
    for n, timeline in ((1, events), (2, []), (3, events[:1])):
        summary = {"id": f"s-{n}", "title": f"Number {n}", "projectPath": work + "/proj", "createdMs": 1000 + n, "updatedMs": 1000 + n,
                   "isOpenTab": True, "turnCount": 1}
        index.append(summary)
        with open(f"{work}/sessions/s-{n}.json", "w") as f:
            json.dump({**summary, "turns": [{"id": "t1", "role": "user", "text": f"question {n}"}], "timeline": timeline}, f)
    with open(work + "/sessions/index.json", "w") as f:
        json.dump(index, f)

    chat = Chat(work, cols=150, high=24)
    open_tabs(chat, ["s-1", "s-2", "s-3"])
    if chat.screen.right() is not None:
        fail(f"a pane with nothing to show:\n{chat.screen.side()}")
    chat.expect_pane(r"Number 1")
    click_pane(chat, "Number 1")
    def press_side(word):
        rows = chat.screen.side().split("\n")
        row = next((i for i, line in enumerate(rows) if word in line), None)
        if row is None:
            fail(f"nothing to click for {word!r}:\n{chat.screen.side()}")
        press(chat, chat.screen.right() + 2 + rows[row].index(word), row + 1, 0)

    chat.expect(r"Media \(3\)", where="side")
    press_side("Changes (1)")  # opening the others left it on Media
    chat.expect(r"Changes \(1\)  +Media \(3\) +×\n─+\n▸ src/file.txt  \+41 −1$", where="side")
    chat.expect(r"╭─{87}╮")  # the conversation keeps to what is left

    press_side("src/file.txt")
    chat.expect(r"▾ src/file.txt.*\n  @@ -1 \+1,40 @@\n  -one\n  \+added line 1\n(?:.*\n)*  ↓ \d+ more rows", where="side")
    before = chat.screen.text()
    at = chat.screen.right() + 10
    chat.send(f"\x1b[<65;{at};5M" * 30)
    chat.expect(r"\+    indented\n  \+long.*\n(?:.*\n)*  long.*end$", where="side")  # tabs as spaces, wrapped not cut
    if chat.screen.text() != before:
        fail("the wheel over the pane moved the conversation")
    chat.send("typed", 0.5)
    chat.expect(r"│ > typed")
    chat.expect(r"long.*end$", where="side")
    chat.send("\x15")

    # A middle click scrolls the pane towards the pointer until the next click or Esc.
    chat.send(f"\x1b[<64;{at};5M" * 30)
    top = chat.screen.side()
    middle = f"\x1b[<1;{at};6M\x1b[<1;{at};6m"
    chat.send(middle, 0.5)
    if "◆" not in chat.screen.side() or "@@ -1 +1,40 @@" not in chat.screen.side():
        fail(f"no marker, or it scrolled at once:\n{chat.screen.side()}")
    chat.send(f"\x1b[<35;{at};20M", 0.3)  # once, and it keeps going
    chat.expect(r"long.*end$", where="side")
    chat.send(f"\x1b[<35;{at};1M", 0.3)
    chat.expect(r"  -one\n", where="side")
    chat.send(middle, 0.5)
    if "◆" in chat.screen.side():
        fail("a second middle click left the marker")
    chat.send(f"\x1b[<64;{at};5M" * 30)
    chat.send(middle)
    press_side("src/file.txt")  # only ends it
    if "◆" in chat.screen.side() or chat.screen.side() != top:
        fail(f"a click did more than end the scrolling:\n{chat.screen.side()}")
    chat.send(middle)
    chat.send("\x1b", 0.5)
    if "◆" in chat.screen.side():
        fail("Esc left the marker")
    if not mouse_on(chat):
        fail("scrolling gave the mouse away")

    press_side("Media (3)")
    side = chat.expect(r"◇ checked.png\n  AGY|◇ checked.png\n  agent", where="side")
    if "their shot.png" not in side or "mine.png\n  you" not in side or "listed.png" in side or "gone.png" in side:
        fail(f"the wrong media:\n{side}")
    press_side("their shot.png")
    for _ in range(300):
        chat.pump(0.1)
        if os.path.exists(work + "/opened") and os.path.getsize(work + "/opened"):
            break
    if not os.path.exists(work + "/opened") or not open(work + "/opened").read().strip().endswith("/proj/their shot.png"):
        fail("the image was not opened")

    press_side("×")
    chat.expect(r"╭─{147}╮")
    chat.send("/diff file\r")
    chat.expect(r"▾ src/file.txt", where="side")
    press_side("×")
    chat.expect(r"╭─{147}╮")
    chat.send("/media\r")
    chat.expect(r"◇ mine.png", where="side")
    chat.send("/diff nothing\r")
    chat.expect(r"No changed file matches 'nothing'")

    click_pane(chat, "Number 2")
    chat.expect(r"╭─{147}╮")
    click_pane(chat, "Number 1")
    chat.expect(r"Changes \(1\)", where="side")

    click_pane(chat, "Number 3")  # nothing but an attachment
    chat.expect(r"◇ mine.png", where="side")
    click_pane(chat, "Number 1")
    chat.expect(r"▸ src/file.txt|▾ src/file.txt|◇ their shot.png", where="side")

    chat.resize(120, 24)  # too narrow for it
    chat.expect(r"╭─{89}╮")
    chat.send("/media\r")
    chat.expect(r"Media: .*\n(?:[^\n]*\n)*❯ ")
    chat.send("\x1b", 0.3)
    chat.resize(177, 24)
    chat.expect(r"Media \(3\)", where="side")
    chat.leave()
    if chat.raw.rfind(b"\x1b[?1003l") < chat.raw.rfind(b"\x1b[?1003h"):
        fail("every movement of the mouse is still reported")

    # With natural scrolling the content follows the pointer, so the view goes the other way.
    chat = Chat(work, cols=150, high=24, more={"PL_AI_NATURAL_SCROLL": "1"})
    open_tabs(chat, ["s-1", "s-2", "s-3"])
    click_pane(chat, "Number 1")
    chat.expect(r"Media \(3\)", where="side")
    press_side("Changes (1)")
    press_side("src/file.txt")
    chat.expect(r"  -one\n", where="side")
    at = chat.screen.right() + 10
    chat.send(f"\x1b[<1;{at};6M\x1b[<1;{at};6m", 0.5)
    chat.send(f"\x1b[<35;{at};1M", 0.3)  # above the marker: further down the diff
    chat.expect(r"long.*end$", where="side")
    chat.send(f"\x1b[<35;{at};20M", 0.3)
    chat.expect(r"  -one\n", where="side")
    chat.send("\x1b", 0.5)
    chat.leave()


# Records until it is stopped. exec, so the pid noted is that of what has to be gone afterwards; noted once the audio
# is out, so a recording stopped after that is never empty.
FAKE_SOX = r'''#!/bin/sh
[ $# -eq 0 ] && exit 0
printf 'not-quite-silence!'
echo $$ >> "$(dirname "$0")/../pids"
exec sleep 60
'''

FAKE_WHISPER = r'''#!/bin/sh
[ $# -eq 0 ] && exit 0
work="$(dirname "$0")/.."
while [ $# -gt 0 ]; do [ "$1" = -f ] && wav=$2; shift; done
[ -s "$wav" ] || exit 1
echo "$wav" >> "$work/heard"
cat "$work/said"
'''


FAKE_HELPER = """#!/bin/sh
case $1 in
record) printf 'abcd'; exec sleep 30 ;;
transcribe) echo 'heard by the mac' ;;
esac
"""


def alt_v(work):
    """Alt-V pastes the clipboard's image as Ctrl-V does, where the terminal keeps that one."""
    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.send("\x1bv", 1)
    chat.expect(r"(?i)no image")
    chat.leave()


def voice(work):
    """What is said is written into the box, for the user to send; no recorder is left behind."""
    for name, text in (("sox", FAKE_SOX), ("whisper-cli", FAKE_WHISPER)):
        script(work, name, text)
        os.system(f"'{work}/bin/{name}' < /dev/null")  # the slow first run, before the chat is waiting for it
    model = {"PL_AI_WHISPER_MODEL": work + "/model.bin"}
    with open(work + "/model.bin", "w") as f:
        f.write("dummy")  # an empty one counts as missing

    def lines(name):
        return open(f"{work}/{name}").read().split() if os.path.exists(f"{work}/{name}") else []

    def running():
        return [pid for pid in lines("pids") if os.system(f"kill -0 {pid} 2>/dev/null") == 0]

    def gone():
        for _ in range(30):  # far less than the fake would run by itself
            if not running():
                return
            chat.pump(0.1)
        fail(f"a recorder is still running: {running()}")

    def record(key="\x12"):
        before = len(lines("pids"))
        chat.send(key, 0.1)
        chat.expect(r"Recording… Enter sends, Ctrl-R to review, Esc cancels")
        for _ in range(100):
            if len(lines("pids")) > before:
                return
            chat.pump(0.1)
        fail("the recorder did not start")

    def written(said, key):
        with open(work + "/said", "w") as f:
            f.write(f" {said}\n")
        record(key)
        chat.send(key, 0.1)
        chat.expect(rf"│ > {re.escape(said)} +│")
        chat.pump(1)
        shown = chat.screen.text()
        if f"│ > {said}" not in shown or re.search(rf"(?m)^> {re.escape(said)}|Run with AGY|Working with", shown):
            fail(f"the transcript did not stay in the box, unsent:\n{shown}")
        gone()
        chat.send("\x15")
        chat.expect(r"│ > Ask anything")

    chat = Chat(work, more=model)
    chat.expect(r"│ > Ask anything")
    chat.send("/voi", 1)
    chat.expect(r"voice input: what it needs")
    chat.send("\x15")
    written("words spoken after Ctrl-R", "\x12")
    chat.send("/voice\r", 1)
    chat.expect(r"Voice input is ready")
    if len(lines("pids")) != 1:
        fail("/voice started a recording")
    written("words spoken once more", "\x12")
    if len(lines("heard")) != 2:
        fail(f"transcribed {len(lines('heard'))} times, not twice")

    chat.send("keep this")
    record()
    chat.send("\x1b", 1)
    chat.expect(r"│ > keep this +│")
    gone()
    if "Recording…" in chat.screen.text() or "Transcribing…" in chat.screen.text() or len(lines("heard")) != 2:
        fail(f"Esc did not cancel the voice input:\n{chat.screen.text()}")

    chat.send("\x15")
    record()
    chat.leave()
    if len(lines("pids")) != 4:
        fail(f"recorded {len(lines('pids'))} times, not 4")
    gone()

    # macOS's own helper is enough by itself: listed, completed by Tab, and it writes what was said.
    script(work, "helper", FAKE_HELPER)
    os.system(f"'{work}/bin/helper' check")
    chat = Chat(work, more={"PL_AI_SPEECH_HELPER": work + "/bin/helper"})
    chat.expect(r"│ > Ask anything")
    chat.send("/voi", 1)
    chat.expect(r"voice input: what it needs")
    chat.send("\t", 1)
    chat.expect(r"│ > /voice +│")
    chat.send("\r", 1)
    chat.expect(r"Voice input is ready")
    chat.send("\x12", 0.1)
    chat.expect(r"Recording…")
    chat.pump(2)
    chat.send("\x12", 0.1)
    chat.expect(r"│ > heard by the mac +│")
    chat.send("\x15")
    chat.leave()

    # What was heard is put right by a model. Esc meanwhile writes nothing; a useless answer keeps what was heard.
    agy = work + "/bin/agy"
    with open(agy) as f:
        usual = f.read()
    for answer, wait, escape, written in (("heard by the Mac.", 0, False, "heard by the Mac."),
                                          ("x " * 100, 0, False, "heard by the mac"),
                                          ("", 0, False, "heard by the mac"),
                                          ("too late.", 4, True, "")):
        script(work, "agy", f"""#!/bin/sh
sleep {wait}
echo '{{"event":"init","conversation_id":"fake"}}'
echo '{{"event":"step_update","step_update":{{"step_type":"agent_response","text_delta":"{answer}"}}}}'
echo '{{"event":"result","result":{{"status":"SUCCESS"}}}}'
""")
        chat = Chat(work, more={"PL_AI_SPEECH_HELPER": work + "/bin/helper", "PL_AI_VOICE_CORRECT": "on"})
        chat.expect(r"│ > Ask anything")
        chat.send("\x12", 1)
        chat.expect(r"Recording…")
        chat.send("\x12", 0.1)
        if escape:
            chat.expect(r"Checking the words…")
            chat.send("\x1b", wait + 2)
            chat.expect(r"│ > Ask anything")
        else:
            chat.expect(r"│ > " + re.escape(written) + r" +│")
            chat.send("\x15")
        chat.leave()
    script(work, "agy", usual)

    # Enter ends the recording and sends it with what was typed. A second one does not send the box early,
    # and after Esc nothing is sent, then or by the next recording.
    script(work, "agy", """#!/bin/sh
sleep 4
echo '{"event":"init","conversation_id":"fake"}'
echo '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"heard by the Mac."}}'
echo '{"event":"result","result":{"status":"SUCCESS"}}'
""")
    chat = Chat(work, more={"PL_AI_SPEECH_HELPER": work + "/bin/helper", "PL_AI_VOICE_CORRECT": "on"})
    chat.expect(r"│ > Ask anything")
    chat.send("\x12", 1)
    chat.expect(r"Recording…")
    chat.send("\r", 0.1)
    chat.expect(r"Checking the words…")
    chat.send("\x1b", 6)
    chat.expect(r"│ > Ask anything")
    chat.send("\x12", 1)
    chat.expect(r"Recording…")
    chat.send("\x12", 0.1)
    chat.expect(r"│ > heard by the Mac\. +│")
    chat.pump(1)
    chat.expect(r"│ > heard by the Mac\. +│")
    chat.send("\x15")
    chat.leave()
    script(work, "agy", usual)

    chat = Chat(work, more={"PL_AI_SPEECH_HELPER": work + "/bin/helper"})
    chat.expect(r"│ > Ask anything")
    chat.send("typed first")
    chat.send("\x12", 1)
    chat.expect(r"Recording…")
    chat.send("\r", 0.1)
    chat.expect(r"> typed first heard by the mac")
    chat.expect(r"Run with AGY\?")
    chat.send("\x1b", 1)  # declined: only that it was sent matters
    chat.leave()

    script(work, "agy", """#!/bin/sh
sleep 4
echo '{"event":"init","conversation_id":"fake"}'
echo '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"heard by the Mac."}}'
echo '{"event":"result","result":{"status":"SUCCESS"}}'
""")
    chat = Chat(work, more={"PL_AI_SPEECH_HELPER": work + "/bin/helper", "PL_AI_VOICE_CORRECT": "on"})
    chat.expect(r"│ > Ask anything")
    chat.send("draft")
    chat.send("\x12", 1)
    chat.expect(r"Recording…")
    chat.send("\r", 0.1)
    chat.expect(r"Checking the words…")
    chat.send("\r", 1)
    chat.expect(r"│ > draft +│")
    chat.expect(r"> draft heard by the Mac\.")
    chat.expect(r"Run with AGY\?")
    chat.send("\x1b", 1)  # declined: only that it was sent matters
    chat.leave()
    script(work, "agy", usual)

    # Not set up: Ctrl-R does nothing, and /voice says what is missing. The model is what is taken away,
    # as the tools are also looked for outside PATH, where real ones may be.
    chat = Chat(work, more={"PL_AI_WHISPER_MODEL": work + "/missing.bin"})
    chat.expect(r"│ > Ask anything")
    chat.send("still here")
    chat.send("\x12", 1)
    chat.expect(r"│ > still here +│")
    if "Recording…" in chat.screen.text() or "speech model" in chat.screen.text():
        fail(f"Ctrl-R did something without a model:\n{chat.screen.text()}")
    chat.send("\x15")
    chat.send("/help\r", 1)
    if "records your voice" in chat.screen.text():
        fail(f"/help offers Ctrl-R without a model:\n{chat.screen.text()}")
    chat.send("/voice\r", 1)
    chat.expect(r"points to")
    chat.leave()


SKILL_AGY = r'''#!/bin/sh
say() { printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$1"; }
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
models*) echo alpha-1; exit 0 ;;
*'output ONLY the title'*) say "Skill Run" ;;
*) printf '%s\n=====\n' "$*" >> "$(dirname "$0")/../prompts"; sleep 2; say 'Skill answered.' ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
'''


def skills(work):
    """A skill is shown and kept as it was typed; the agent is sent its text, at once or from the queue."""
    quietly(work)
    script(work, "agy", SKILL_AGY)
    os.makedirs(work + "/proj/.claude/skills/greet", exist_ok=True)
    with open(work + "/proj/.claude/skills/greet/SKILL.md", "w") as f:
        f.write("---\nname: greet\ndescription: Says hello\n---\nSay hello to $0 warmly.\n")
    chat = Chat(work, cols=80, high=60)
    chat.expect(r"● AGY")
    chat.send("/greet Ada\r")
    chat.send("/greet Grace\r")  # while the first is still at work
    chat.expect(r"(?s)Done in.*> /greet Grace.*Skill answered.*Done in")
    sent = open(work + "/prompts").read()
    for name in ("Ada", "Grace"):
        if f"Say hello to {name} warmly." not in sent:
            fail(f"the agent was not sent the skill for {name}:\n{sent}")
    shown = chat.screen.text()
    if "warmly" in shown or "> /greet Ada" not in shown or shown.count("> /greet Grace") != 1:
        fail(f"the skill was not shown as typed:\n{shown}")
    chat.leave()
    saved = [json.load(open(os.path.join(d, f))) for d, _, files in os.walk(work + "/sessions")
             for f in files if f.endswith(".json")]
    typed = [e.get("body") for s in saved if isinstance(s, dict) for e in s.get("timeline", []) if e.get("kind") == "user"]
    if typed != ["/greet Ada", "/greet Grace"]:
        fail(f"the session kept {typed}")
    titles = [s["title"] for s in saved if isinstance(s, dict) and s.get("timeline")]
    if titles != ["/greet Ada"]:  # short enough to stand as it is, so no agent is asked
        fail(f"the session is titled {titles}")
    skill_menu(work)


def skill_menu(work):
    """The / menu stays short: a few rows in two columns, a count of the rest, and only the first of a description."""
    def skill(name, description, hint=""):
        os.makedirs(f"{work}/proj/.claude/skills/{name}", exist_ok=True)
        with open(f"{work}/proj/.claude/skills/{name}/SKILL.md", "w") as f:
            f.write(f"---\nname: {name}\ndescription: {description}\n" + (f"argument-hint: {hint}\n" if hint else "") + "---\nGo.\n")

    long, hint = "zz-00-a-name-far-too-long-for-its-column", "[branch-or-pull-request-number] [path ...]"
    skill(long, "Goes through every single file of the project and then reports at length on all of it. "
                "Numbat is in the second sentence.", hint)
    skill("zz-01", "Tidies the files. Quokka is in the second sentence.", hint)
    for n in range(2, 10):
        skill(f"zz-{n:02}", f"Plain skill {n}")

    def rows(shown):  # the menu's commands, under the box
        return [row for row in re.split(r"╰─+╯\n", shown)[-1].split("\n") if re.match(r"(❯ |  )/", row)]

    chat = Chat(work, cols=80, high=60)
    chat.expect(r"● AGY")
    chat.send("/")
    shown = chat.expect(r"❯ /resume(?s:.*)\n  1 of \d+$")
    if len(rows(shown)) != 8 or int(shown.rsplit(" ", 1)[1]) <= 8:
        fail(f"the menu is not cut to 8 rows of more:\n{shown}")

    chat.send("zz")
    shown = chat.expect(r"\n  1 of 10$")
    listed = rows(shown)
    if len(listed) != 8 or "Numbat" in shown or "Quokka" in shown:
        fail(f"not 8 rows with the first sentence of each:\n{shown}")
    for row in listed:  # two cells of marker, 23 of usage, a space, then the help
        if len(row) <= 26 or row[25] != " " or row[26] == " ":
            fail(f"no space between the usage and the help, or the help is out of line: {row!r}\n{shown}")
    if listed[0][24] != "…" or not listed[0].endswith("…"):
        fail(f"the long name and help do not end in …:\n{shown}")
    if listed[1][2:].split(None, 1) != ["/zz-01", "Tidies the files."]:  # the hint does not fit, so it goes
        fail(f"the long hint or the second sentence is shown:\n{shown}")

    chat.send("\x1b[B" * 8)
    shown = chat.expect(r"❯ /zz-08 (?s:.*)\n  9 of 10$")
    listed = rows(shown)
    if len(listed) != 8 or long[:8] in "".join(listed) or not listed[-1].startswith("❯ /zz-08 "):
        fail(f"the menu did not scroll to the ninth:\n{shown}")
    chat.send("\x1b[B")
    chat.expect(r"❯ /zz-09 (?s:.*)\n  10 of 10$")
    chat.send("\x15")
    chat.leave()


def history(work):
    """The list of closed sessions scrolls on its own."""
    shutil.rmtree(work + "/sessions")
    os.makedirs(work + "/sessions")
    index = []
    for n in range(32):
        summary = {"id": f"s-{n}", "title": f"Number {n:02}", "projectPath": work + "/proj", "createdMs": 1000 + n,
                   "updatedMs": 1000 + n, "isOpenTab": n >= 30, "turnCount": 2}
        index.append(summary)
        with open(f"{work}/sessions/s-{n}.json", "w") as f:
            json.dump({**summary, "turns": [{"id": "t1", "role": "user", "text": f"question {n}"}],
                       "timeline": [{"id": "u1", "kind": "user", "title": "You", "body": f"question {n}"}]}, f)
    with open(work + "/sessions/index.json", "w") as f:
        json.dump(index, f)
    chat = Chat(work, cols=80, high=24)
    open_tabs(chat, ["s-30", "s-31"])
    chat.expect_pane(r"History \(30\)")
    click_pane(chat, "History (30)")
    resting = chat.expect(r"Number 29 +×\n(?:.*\n)* \+\d+ more$", where="pane")
    above = resting.split("▾ History")[0]
    row = chat.screen.pane_top() + resting.split("\n").index(next(l for l in resting.split("\n") if "Number 29" in l)) + 1
    chat.send(f"\x1b[<65;5;{row}M" * 40)
    end = chat.expect(r"Number 00 +×$", where="pane")
    if end.split("▾ History")[0] != above or "more" in end:
        fail(f"the wrong list moved:\n{end}")
    chat.send(f"\x1b[<64;5;{row}M" * 40)
    if chat.screen.pane() != resting:
        fail(f"the history did not come back:\n{chat.screen.pane()}")
    middle = f"\x1b[<1;5;{row}M\x1b[<1;5;{row}m"
    chat.send(middle, 0.5)
    if "◆" not in chat.screen.pane() or "◆" in chat.screen.text():
        fail(f"no marker in the history:\n{chat.screen.pane()}")
    chat.send("\x1b[<35;5;24M", 2.5)
    chat.expect_pane(r"Number 00 +×$")
    chat.send(middle, 0.5)
    click_pane(chat, "Number 00")
    chat.expect(r"> question 0\n")

    # Deleting from history removes it from the left pane, keeps it in /resume for 10 days,
    # and resuming restores it.
    chat.send(f"\x1b[<64;5;{row}M" * 40)
    chat.expect_pane(r"Number 29 +×")
    click_pane(chat, "Number 29", on="×")
    chat.expect(r"Removed from history: Number 29")
    chat.expect_pane(r"History \(28\)")
    if "Number 29" in chat.screen.pane():
        fail(f"deleted history session stayed in pane:\n{chat.screen.pane()}")
    chat.send("/resume\r")
    chat.expect(r"Number 29[^\n]*deleted \(10d left\)")
    click_word(chat, "Number 29")
    chat.expect(r"> question 29\n")
    chat.expect_pane(r"▸  Number 29 +×")
    chat.leave()


BUTTON_AGY = r"""#!/bin/sh
work=$(dirname "$0")/..
say() { printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$1"; }
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
models*) exit 0 ;;
*'output ONLY the title'*) say "Fake Title" ;;
*'Output ONLY the suggested message'*) say "Run the tests" ;;
*'Write a git commit message for the diff below'*)
    echo message >> "$work/calls"
    say "By the button"
    ;;
*'Resolve the git merge conflicts in the following files'*)
    echo resolve >> "$work/calls"
    printf 'one\nlocal and remote\n' > file.txt
    say "Resolved."
    ;;
*) echo other >> "$work/calls"; say "Plain reply." ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
"""


def buttons(work):
    """Pull, Commit, and Push sit at the bottom of the pane in a git repository and run in the background."""
    footer = r"\n─+\n Pull +Commit +Push$"
    script(work, "agy", BUTTON_AGY)
    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.expect_pane(r"^ Sessions +New\n╭─+╮\n│ Search sessions +│\n╰─+╯$")  # not a repository: nothing below
    chat.leave()

    proj, remote, other = work + "/proj", work + "/remote.git", work + "/other"  # a remote on this disk, never a real one
    git = lambda args, where=proj: os.popen(f"cd '{where}' && git {args} 2>&1").read().strip()
    os.system(f"git init -q --bare -b trunk '{remote}'; cd '{proj}' && git init -q -b trunk && git config user.name T && "
              f"git config user.email t@example.com && git add . && git commit -qm one && git remote add origin '{remote}' && "
              f"git push -q -u origin trunk && git clone -q '{remote}' '{other}' && "
              f"cd '{other}' && git config user.name O && git config user.email o@example.com")
    first = git("rev-parse HEAD")
    with open(proj + "/file.txt", "a") as f:
        f.write("change\n")

    # Even in suggest mode, Commit and Push run in the background: no echoed prompt and no confirmation question.
    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.expect_pane(footer)
    if len(chat.screen.whole_pane().split("\n")) != chat.screen.high:
        fail(f"the buttons are not at the bottom:\n{chat.screen.whole_pane()}")
    click_pane(chat, "Commit")
    shown = chat.expect(r"✓ Committed \[trunk [0-9a-f]+\] By the button")
    if "> commit" in shown or "Run with " in shown:
        fail(f"Commit echoed a prompt or asked a question:\n{shown}")
    if git("log -1 --format=%s") != "By the button" or git("rev-parse trunk", remote) != first:
        fail(f"not committed with generated message, or pushed as well:\n{shown}")

    click_pane(chat, "Push")
    shown = chat.expect(r"✓ Pushed trunk\.")
    if "> push" in shown or "Run with " in shown:
        fail(f"Push echoed a prompt or asked a question:\n{shown}")
    if git("rev-parse trunk", remote) != git("rev-parse HEAD"):
        fail(f"not pushed to remote:\n{shown}")
    chat.leave()

    # A rejected push pulls first and then pushes.
    git("pull -q", other)
    open(other + "/remote.txt", "w").write("from remote\n")
    git("add remote.txt && git commit -qm 'remote change' && git push -q origin trunk", other)
    open(proj + "/local.txt", "w").write("from local\n")
    git("add local.txt && git commit -qm 'local change'")

    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.expect_pane(footer)
    click_pane(chat, "Push")
    shown = chat.expect(r"✓ Pushed trunk\.")
    if "> push" in shown or "Run with " in shown:
        fail(f"rejected Push echoed a prompt or asked a question:\n{shown}")
    if git("rev-parse trunk", remote) != git("rev-parse HEAD") or not os.path.exists(proj + "/remote.txt"):
        fail(f"rejected push did not pull and push:\n{shown}")
    chat.leave()

    # A conflicting pull is resolved by the AI agent in the background and then pushed.
    git("pull -q", other)
    open(other + "/file.txt", "w").write("one\nremote line\n")
    git("add file.txt && git commit -qm 'remote conflict' && git push -q origin trunk", other)
    open(proj + "/file.txt", "w").write("one\nlocal line\n")
    git("add file.txt && git commit -qm 'local conflict'")

    chat = Chat(work)
    chat.expect(r"│ > Ask anything")
    chat.expect_pane(footer)
    click_pane(chat, "Push")
    shown = chat.expect(r"✓ Pushed trunk\.")
    if "> push" in shown or "Run with " in shown:
        fail(f"conflicting Push echoed a prompt or asked a question:\n{shown}")
    if git("rev-parse trunk", remote) != git("rev-parse HEAD"):
        fail(f"conflict resolution was not pushed:\n{shown}")
    if open(proj + "/file.txt").read() != "one\nlocal and remote\n":
        fail(f"conflict was not resolved as expected:\n{open(proj + '/file.txt').read()}")
    calls = open(work + "/calls").read().split()
    if calls != ["message", "resolve"]:
        fail(f"unexpected AI calls: {calls}")
    chat.expect_pane(footer)
    chat.leave()


def main():
    # Side by side, each with its own folder, as they mostly wait.
    sections = {}
    for section in (basics, agents, tabs, parallel, pages, extras, options, during, copying, commits, splits, scrolling, history, switching, beside, voice, skills, buttons, alt_v):
        pid = os.fork()
        if pid == 0:
            work = folder()
            section(work)
            shutil.rmtree(work, ignore_errors=True)
            sys.stdout.flush()
            os._exit(0)
        sections[pid] = section.__name__
    failed = []
    while sections:
        pid, status = os.wait()
        name = sections.pop(pid)
        if status:
            failed.append(name)
    if failed:
        fail("in " + ", ".join(sorted(failed)))
    print("PASS")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# The chat drawn by the terminal (cli/NativeChat.h): this plays PlumTerm over its socket, with a fake agy.
import json, os, socket, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import composer_test as t


def fail(message):
    raise SystemExit("FAIL: " + message)


class Host:
    def __init__(self, work, welcome=True, mode="auto", args=""):
        self.path = tempfile.mktemp(prefix="plchat-")  # short: a socket path has little room
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(self.path)
        self.server.listen(1)
        self.server.settimeout(20)
        with open(work + "/settings/Pluminate/Pluminate.ini", "w") as f:
            f.write(f"[ai]\nharness\\orchestratorMode={mode}\nharness\\autoRunOptIn=true\n")
        self.chat = t.Chat(work, extra=args, more={"PLUMTERM_CHAT": self.path, "PLUMTERM_PANE": "token-1", "STY": ""})
        # The harness sets STY for the drawn chat; a value here would rule the terminal out.
        self.peer, _ = self.server.accept()
        self.peer.settimeout(0.1)
        self.buffer, self.seen = b"", []
        hello = self.expect(lambda m: m["type"] == "hello")
        if hello != {"type": "hello", "v": 1, "token": "token-1"}:
            fail(f"hello: {hello}")
        if welcome:
            self.send(type="welcome", v=1)

    def send(self, **message):
        self.peer.sendall(json.dumps(message).encode() + b"\n")

    def expect(self, match, seconds=30):
        end = time.time() + seconds
        while time.time() < end:
            while b"\n" in self.buffer:
                line, self.buffer = self.buffer.split(b"\n", 1)
                message = json.loads(line)
                self.seen.append(message)
                if match(message):
                    return message
            self.chat.pump(0.05)  # the pty has to be drained
            try:
                self.buffer += self.peer.recv(65536)
            except socket.timeout:
                pass
        fail("never received it; got " + json.dumps(self.seen[-8:])[:2000])

    def item(self, kind, seconds=30):
        return self.expect(lambda m: m["type"] == "item" and m["item"]["kind"] == kind, seconds)["item"]

    def idle(self):
        return self.expect(lambda m: m["type"] == "state" and not m["running"] and m["sessions"])


def conversation(work):
    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    if state["session"] or not any(a["id"] == "agy" for a in state["agents"]):
        fail(f"first state: {state}")
    host.expect(lambda m: m["type"] == "reset" and m["items"] == [])

    host.send(type="send", text="explain this")
    if host.item("user")["body"] != "explain this":
        fail("the prompt was not echoed")
    host.expect(lambda m: m["type"] == "delta")
    host.send(type="send", text="/help")  # answered while the reply is still coming
    if not host.item("card").get("aside"):
        fail("a command's answer must not break the reply")
    state = host.idle()
    text = "".join(m["text"] for m in host.seen if m["type"] == "delta")
    if "All done." not in text:
        fail("reply: " + text)

    # Back and forth between sessions reads the transcript again.
    host.send(type="new")
    host.expect(lambda m: m["type"] == "reset" and m["items"] == [])
    host.send(type="open", id=state["session"])
    items = host.expect(lambda m: m["type"] == "reset" and m["items"])["items"]
    if [i["kind"] for i in items if i["kind"] in ("user", "assistant")] != ["user", "assistant"]:
        fail(f"transcript: {items}")

    host.send(type="send", text="/voice")
    if "--tui" not in host.item("note")["title"]:
        fail("a command with no native form must say so")
    host.send(type="send", text="/nosuchthing")
    if "Unknown command" not in host.item("note")["title"]:
        fail("an unknown command went to the agent")
    host.send(type="set", key="effort", value="high")
    host.expect(lambda m: m["type"] == "state" and m["effort"] == "high")

    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta" and "still thinking" in m["text"])
    host.send(type="stop")
    host.expect(lambda m: m["type"] == "state" and not m["running"])
    host.send(type="close")
    host.chat.leave("")


def asks_when_told_to(work):
    host = Host(work, mode="suggest")
    host.send(type="send", text="explain this")
    if "Run with AGY" not in host.expect(lambda m: m["type"] == "ask")["question"]:
        fail("no question")
    host.send(type="answer", yes=False)
    if host.item("note")["title"] != "Not run.":
        fail("cancel")
    host.send(type="close")
    host.chat.leave("")


def terminal_goes_away(work):
    host = Host(work)
    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta")
    host.peer.close()
    host.chat.leave("")  # fails unless the program ends and the terminal is as it was


def stop_while_scouting(work):
    host = Host(work)
    host.send(type="send", text="please implement a retry feature in file.txt")
    host.expect(lambda m: m["type"] == "state" and m["running"])
    host.send(type="stop")
    host.expect(lambda m: m["type"] == "item" and m["item"]["title"] == "Stopped.")
    host.chat.pump(5)  # the scout answers after a second; nothing may follow it
    host.send(type="send", text="/status")
    host.item("card")
    if any(m["type"] == "delta" or (m["type"] == "item" and m["item"]["kind"] == "assistant") for m in host.seen):
        fail("an agent ran after Stop")
    host.send(type="close")
    host.chat.leave("")


def stop_keeps_what_was_queued(work):
    host = Host(work)
    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta")
    host.send(type="send", text="and then this")
    host.send(type="stop")
    if host.expect(lambda m: m["type"] == "draft")["text"] != "and then this":
        fail("the queued prompt was lost")
    host.send(type="close")
    host.chat.leave("")


def back_to_a_reply_being_written(work):
    host = Host(work)
    host.send(type="send", text="explain this")
    host.expect(lambda m: m["type"] == "delta")
    session = [m for m in host.seen if m["type"] == "state" and m["session"]][-1]["session"]
    host.send(type="new")
    host.expect(lambda m: m["type"] == "reset" and m["items"] == [])
    host.send(type="open", id=session)
    host.expect(lambda m: m["type"] == "reset" and m["items"])
    if "The answer has" not in host.expect(lambda m: m["type"] == "delta")["text"]:
        fail("the start of the reply was lost")
    host.send(type="close")
    host.chat.leave("")


def prompt_on_the_command_line(work):
    host = Host(work, args="'explain this'")
    if host.item("user")["body"] != "explain this":
        fail("the prompt was not sent")
    host.send(type="close")
    host.chat.leave("")


def no_such_session(work):
    host = Host(work, args="resume s-nothing")
    host.chat.expect(r"No session 's-nothing'")
    host.chat.leave("")


def no_welcome(work):
    host = Host(work, welcome=False)
    host.chat.expect(r"Ask anything")  # drawn here instead
    host.chat.leave("\x04")


for scenario in (conversation, asks_when_told_to, terminal_goes_away, stop_while_scouting, stop_keeps_what_was_queued,
                 back_to_a_reply_being_written, prompt_on_the_command_line, no_such_session, no_welcome):
    scenario(t.folder())
    print("PASS", scenario.__name__)

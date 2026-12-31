#!/usr/bin/env python3
# The chat drawn by the terminal (cli/NativeChat.h): this plays CoderTerm over its socket, with a fake agy.
import json, os, socket, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import composer_test as t


def fail(message):
    raise SystemExit("FAIL: " + message)


class Host:
    def __init__(self, work, welcome=True, mode="auto", args="", queue=False, env=None, ask=False):
        self.path = tempfile.mktemp(prefix="plchat-")  # short: a socket path has little room
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(self.path)
        self.server.listen(1)
        self.server.settimeout(20)
        ini = work + "/settings/Pluminate/Pluminate.ini"
        if "orchestratorMode=" + mode not in open(ini).read():
            with open(ini, "w") as f:
                f.write(f"[ai]\nharness\\orchestratorMode={mode}\nharness\\autoRunOptIn=true\n")
        self.chat = t.Chat(work, extra=args, more={"CODERTERM_CHAT": self.path, "CODERTERM_PANE": "token-1", "STY": "", **(env or {})})
        # The harness sets STY for the drawn chat; a value here would rule the terminal out.
        self.peer, _ = self.server.accept()
        self.peer.settimeout(0.1)
        self.buffer, self.seen = b"", []
        hello = self.expect(lambda m: m["type"] == "hello")
        if hello != {"type": "hello", "v": 1, "token": "token-1"}:
            fail(f"hello: {hello}")
        if welcome:
            self.send(type="welcome", v=1, queue=queue, ask=ask)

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

    if not any(m["type"] == "side" and m["activity"] for m in host.seen):
        fail("the pane was told of nothing")

    host.send(type="send", text="/memory")
    if "--tui" not in host.item("note")["title"]:
        fail("a command with no native form must say so")
    host.send(type="send", text="/nosuchthing")
    if "Unknown command" not in host.item("note")["title"]:
        fail("an unknown command went to the agent")
    host.send(type="set", key="effort", value="high")
    host.expect(lambda m: m["type"] == "state" and m["effort"] == "high")

    pictures = [work + "/one.png", work + "/two.png"]
    for path in pictures:
        with open(path, "wb") as f:
            f.write(b"png")
    host.send(type="send", text="compare [Image #2] with [Image #1]", images=pictures)
    body = host.expect(lambda m: m["type"] == "item" and m["item"]["kind"] == "user" and "compare" in m["item"]["body"])["item"]["body"]
    if body.split("\n")[0] != "compare [Image: two.png] with [Image: one.png]":
        fail("the pictures are not named where they were: " + body)
    host.idle()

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


def voice(work):
    for name, text in (("sox", t.FAKE_SOX), ("whisper-cli", t.FAKE_WHISPER)):
        t.script(work, name, text)
        os.system(f"'{work}/bin/{name}' < /dev/null")
    with open(work + "/said", "w") as f:
        f.write("explain the build\n")
    with open(work + "/model.bin", "w") as f:
        f.write("dummy")
    with open(work + "/bin/agy") as f:
        usual = f.read()
    t.script(work, "agy", """#!/bin/sh
echo '{"event":"init","conversation_id":"fake"}'
echo '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"explain the Build."}}'
echo '{"event":"result","result":{"status":"SUCCESS"}}'
""")
    host = Host(work, env={"PL_AI_WHISPER_MODEL": work + "/model.bin", "PL_AI_VOICE_CORRECT": "on"})
    if not host.expect(lambda m: m["type"] == "state")["voice"]:
        fail("voice was not offered")

    def voice_is(status):
        return host.expect(lambda m: m["type"] == "voice" and m["status"] == status)

    host.send(type="voice", action="start")
    voice_is("recording")
    host.chat.pump(1.0)  # the fake has to have written something
    host.send(type="voice", action="stop")
    voice_is("transcribing")
    heard = voice_is("idle")
    if heard.get("text") != "explain the Build.":  # put right by the agent
        fail(f"heard: {heard}")
    if any(m["type"] == "item" and m["item"]["kind"] == "user" for m in host.seen):
        fail("what was said was sent without being asked to")
    host.send(type="voice", action="start")
    voice_is("recording")
    host.send(type="voice", action="cancel")
    if "text" in voice_is("idle"):
        fail("a cancelled recording was written down")
    host.send(type="voice", action="start")
    voice_is("recording")
    host.send(type="close")  # while the microphone is on
    host.chat.leave("")
    for _ in range(30):
        pids = open(work + "/pids").read().split()
        if not any(os.system(f"kill -0 {pid} 2>/dev/null") == 0 for pid in pids):
            break
        time.sleep(0.1)
    else:
        fail("a recorder is still running")
    t.script(work, "agy", usual)


def pull_request(work):
    gh = """#!/bin/sh
if [ "$1" = api ]; then
    echo '{"data":{"repository":{"pullRequest":{"comments":{"nodes":[{"author":{"__typename":"Bot"}}]},"reviews":{"nodes":[{"body":"","author":{"__typename":"User"}},{"body":"ok","author":{"__typename":"User"}}]},"reviewThreads":{"nodes":[{"comments":{"nodes":[{"author":{"__typename":"Bot"}},{"author":null}]}}]}}}}}'
    exit
fi
[ "$3" = 2877 ] || exit 1
echo '{"number":2877,"title":"Wait for the lock","state":"OPEN","url":"https://github.com/acme/app/pull/2877","statusCheckRollup":[{"context":"Sonar","state":"FAILURE"}]}'
"""
    t.script(work, "gh", gh)
    os.system(f"'{work}/bin/gh' < /dev/null")
    project = work + "/proj"
    os.system(f"git -C '{project}' init -q; git -C '{project}' remote add origin git@github.com:acme/app.git")
    host = Host(work, env={"PL_AI_PR_EVERY": "2"})
    host.send(type="send", text="explain this")
    host.idle()
    host.send(type="send", text="look at PR 2877")
    pr = host.expect(lambda m: m["type"] == "state" and "pr" in m)["pr"]
    if pr["number"] != "#2877" or pr["title"] != "Wait for the lock" or "Sonar" not in pr["line"] or not pr["bad"]:
        fail(f"pr: {pr}")
    if (pr.get("bots"), pr.get("humans")) != (2, 2):
        fail(f"comments by who wrote them: {pr}")
    host.idle()
    t.script(work, "gh", gh.replace("Wait for the lock", "Renamed on the site"))  # read again on its own
    host.expect(lambda m: m["type"] == "state" and m.get("pr", {}).get("title") == "Renamed on the site")
    host.send(type="refreshPr")  # by hand: told of though nothing moved
    host.expect(lambda m: m["type"] == "state" and m.get("prReading"))
    host.expect(lambda m: m["type"] == "state" and "pr" in m and not m.get("prReading"))
    t.script(work, "gh", "#!/bin/sh\nexit 1\n")
    host.chat.pump(3)
    t.script(work, "gh", gh)
    host.expect(lambda m: m["type"] == "state" and m.get("pr", {}).get("title") == "Wait for the lock")
    if any(m["type"] == "state" and m.get("pr", {}).get("title") == "Pull request" for m in host.seen):
        fail("a passing failure wiped what had been read")
    host.send(type="new")
    if "pr" in host.expect(lambda m: m["type"] == "state" and m["session"] == ""):
        fail("the last session's pull request stayed")
    host.send(type="send", text="explain PR 5")  # gh cannot read this one
    pr = host.expect(lambda m: m["type"] == "state" and "pr" in m)["pr"]
    if pr["url"] != "https://github.com/acme/app/pull/5" or "signed in" not in pr["line"]:
        fail(f"a link and the reason: {pr}")
    host.send(type="close")
    host.chat.leave("")
    os.system(f"rm -rf '{project}/.git'; rm -f '{work}/bin/gh'")


def words_around_a_tool(work):
    with open(work + "/bin/agy") as f:
        usual = f.read()
    step = lambda body: "echo '" + json.dumps({"event": "step_update", "step_update": body}) + "'\n"
    t.script(work, "agy", "#!/bin/sh\necho '{\"event\":\"init\",\"conversation_id\":\"fake\"}'\n"
             + step({"step_type": "agent_response", "text_delta": "I will look."})
             + step({"step_type": "tool", "state": "DONE", "tool_name": "run", "tool_info": {"parameters": {"c": "ls"}}})
             + step({"step_type": "agent_response", "text_delta": "It is there."})
             + "echo '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\"}}'\n")
    host = Host(work)
    host.send(type="send", text="explain this")
    host.idle()
    said = "".join(m["text"] for m in host.seen if m["type"] == "delta")
    if said != "I will look.\n\nIt is there.":
        fail(f"the words ran together: {said!r}")
    host.send(type="close")
    host.chat.leave("")
    t.script(work, "agy", usual)


def terminal_goes_away(work):
    host = Host(work)
    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta")
    host.peer.close()
    host.chat.leave("")  # fails unless the program ends and the terminal is as it was
    with open(host.chat.stty + ".code") as f:
        if (code := f.read().strip()) != "0":
            fail("it did not leave cleanly: " + code)


def stop_while_scouting(work):
    host = Host(work)
    host.send(type="send", text="please implement a retry feature in file.txt")
    state = host.expect(lambda m: m["type"] == "state" and m["running"])
    # A new session is listed as soon as it is sent, not only once the scout has answered.
    if not any(s["id"] == state["session"] and s["running"] and s["open"] for s in state["sessions"]):
        fail(f"the new session is not listed while scouting: {state['sessions']}")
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


def queued_can_be_edited_and_dropped(work):
    host = Host(work, queue=True)
    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta")
    host.send(type="send", text="first")
    host.send(type="send", text="second")
    waiting = host.expect(lambda m: m["type"] == "state" and len(m["queue"]) == 2)["queue"]
    host.send(type="unqueue", id=waiting[0]["id"], edit=True)
    if host.expect(lambda m: m["type"] == "draft")["text"] != "first":
        fail("the queued prompt did not come back to be edited")
    host.send(type="unqueue", id=waiting[1]["id"])
    host.expect(lambda m: m["type"] == "state" and m["queue"] == [])
    host.send(type="close")
    host.chat.leave("")


def queued_can_be_sent_at_once(work):
    host = Host(work, queue=True)
    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta")
    host.send(type="send", text="SLOW again")
    host.send(type="send", text="explain this")
    waiting = host.expect(lambda m: m["type"] == "state" and len(m["queue"]) == 2)["queue"]
    host.send(type="sendNow", id=waiting[1]["id"])  # it jumps the queue, and the run is cut short
    host.expect(lambda m: m["type"] == "item" and m["item"]["kind"] == "user" and m["item"]["body"] == "explain this")
    state = host.expect(lambda m: m["type"] == "state" and [q["text"] for q in m["queue"]] == ["SLOW again"] and m["running"])
    if not state["sendNow"]:
        fail("sending at once was not offered")
    host.send(type="close")
    host.chat.leave("")


def sessions_say_when_they_are_done(work):
    def listed(message, session):
        return next((s for s in message.get("sessions", []) if s["id"] == session), None)

    host = Host(work)
    host.send(type="send", text="explain this")
    host.expect(lambda m: m["type"] == "delta")
    first = [m for m in host.seen if m["type"] == "state" and m["session"]][-1]["session"]
    host.send(type="new")  # it finishes out of sight
    host.expect(lambda m: m["type"] == "state" and listed(m, first) and listed(m, first)["done"])
    host.send(type="open", id=first)
    host.expect(lambda m: m["type"] == "state" and m["session"] == first and not listed(m, first)["done"])
    host.send(type="close")
    host.chat.leave("")


def commands_reach_claude_as_typed(work):
    remote, project, other = repository(work)
    skill = project + "/.claude/skills/check-push"
    os.makedirs(skill)
    with open(skill + "/SKILL.md", "w") as f:
        f.write("---\nname: check-push\ndescription: Ask before a push\n---\nAsk one question.\n")
    with open(work + "/bin/claude", "w") as f:
        f.write('#!/bin/sh\nfor a in "$@"; do printf "%s\\0" "$a"; done > "$(dirname "$0")/../claude.args"\n'
                'echo \'{"type":"system","subtype":"init","session_id":"s1","model":"m"}\'\n'
                'echo \'{"type":"result","subtype":"success","is_error":false,"result":"Ready?","session_id":"s1"}\'\n')
    os.chmod(work + "/bin/claude", 0o755)
    hook = project + "/.git/hooks/pre-push"
    with open(hook, "w") as f:
        f.write("#!/bin/sh\necho 'Push blocked: run /check-push first.' >&2\nexit 1\n")
    os.chmod(hook, 0o755)

    def args():
        return open(work + "/claude.args").read().split("\0")

    host = Host(work)
    host.expect(lambda m: m["type"] == "state")
    open(project + "/mine.txt", "w").write("mine\n")
    git(project, "add", "-A")
    git(project, "commit", "-qm", "mine")
    host.send(type="git", action="push")
    refused = host.item("error")
    if refused.get("command") != "/check-push":
        fail(f"no command offered for a rejected push: {refused}")

    host.send(type="set", key="cli", value="")  # auto
    host.expect(lambda m: m["type"] == "state" and m["cli"] == "")
    host.send(type="send", text="/check-push now")
    host.expect(lambda m: m["type"] == "state" and m["cli"] == "claude" and m["running"])
    host.idle()
    ran = args()
    if ran[ran.index("-p") + 1] != "/check-push now" or "--append-system-prompt" not in ran:
        fail(f"the command did not reach Claude as typed: {ran}")
    host.send(type="send", text="blue")
    host.expect(lambda m: m["type"] == "state" and m["running"])
    host.idle()
    ran = args()
    if "blue" not in ran[ran.index("-p") + 1] or ran[ran.index("--resume") + 1] != "s1":
        fail(f"the answer did not go to the same conversation: {ran}")
    host.send(type="close")
    host.chat.leave("")


# A Claude that needs an approval: it asks, then waits on stdin for the answer.
ASKING_CLAUDE = r'''#!/usr/bin/env python3
import json, os, sys
work = os.path.dirname(os.path.abspath(sys.argv[0])) + "/.."
def say(**m):
    print(json.dumps(m, separators=(",", ":")), flush=True)
say(type="system", subtype="init", session_id="s1", model="m")
answer = "not asked"
if "--permission-prompt-tool" in sys.argv:
    sys.stdin.readline()  # the prompt
    say(type="control_request", request_id="r1", request={"subtype": "can_use_tool", "tool_name": "Bash",
        "tool_use_id": "t1", "input": {"command": "git push", "description": "Push"}})
    answer = json.loads(sys.stdin.readline())["response"]["response"]["behavior"]
    open(work + "/answers", "a").write(answer + "\n")
if os.path.exists(work + "/limit"):  # out of usage, right after the answer
    say(type="result", subtype="error_during_execution", is_error=True, result="You have hit your usage limit", session_id="s1")
else:
    say(type="result", subtype="success", is_error=False, result="It was " + answer + ".", session_id="s1")
sys.stdin.read()  # ends only when its input is closed
'''


def claude_asks_and_you_answer(work):
    with open(work + "/bin/claude", "w") as f:
        f.write(ASKING_CLAUDE)
    os.chmod(work + "/bin/claude", 0o755)

    def listed(message):
        return message["sessions"][0] if message.get("sessions") else {}

    host = Host(work, ask=True)
    host.send(type="set", key="cli", value="claude")
    for text, yes, expected in (("push it", False, "deny"), ("tidy the readme", True, "allow")):
        host.send(type="send", text=text)
        host.expect(lambda m: m["type"] == "state" and listed(m).get("waiting") and not listed(m).get("running"))
        asked = host.expect(lambda m: m["type"] == "ask" and m.get("id"))
        if asked["detail"] != "git push" or asked["yes"] != "Allow":
            fail(f"the request: {asked}")
        host.send(type="answer", yes=True, id="another")  # not this request
        host.send(type="answer", yes=yes, id=asked["id"])
        host.idle()
        if open(work + "/answers").read().split()[-1] != expected:
            fail("the answer did not reach Claude")
    host.send(type="send", text="and again")
    host.expect(lambda m: m["type"] == "ask" and m.get("id"))
    host.send(type="stop")  # takes the request away, unanswered
    host.expect(lambda m: m["type"] == "ask" and not m["question"])
    if len(open(work + "/answers").read().split()) != 2:
        fail("something was answered that nobody clicked")
    host.send(type="close")
    host.chat.leave("")

    # Claude then runs out: another agent would not ask, so none takes the step over.
    open(work + "/limit", "w").close()
    host = Host(work, ask=True)
    host.send(type="set", key="cli", value="claude")
    host.send(type="send", text="push it")
    asked = host.expect(lambda m: m["type"] == "ask" and m.get("id"))
    host.send(type="answer", yes=False, id=asked["id"])
    host.idle()
    if any("trying" in m.get("item", {}).get("title", "") for m in host.seen):
        fail("another agent took over what you denied")
    host.send(type="close")
    host.chat.leave("")
    os.remove(work + "/limit")

    host = Host(work)  # a terminal that cannot ask is left as before
    host.send(type="set", key="cli", value="claude")
    host.send(type="send", text="push it")
    host.expect(lambda m: m["type"] == "delta" or (m["type"] == "item" and "not asked" in m["item"].get("body", "")))
    host.send(type="close")
    host.chat.leave("")


def a_dictated_message_is_marked_for_the_agent(work):
    with open(work + "/bin/claude", "w") as f:
        f.write('''#!/bin/sh
printf '%s\\0' "$@" > "$(dirname "$0")/../claude.args"
echo '{"type":"result","subtype":"success","is_error":false,"result":"ok","session_id":"s1"}'
''')
    os.chmod(work + "/bin/claude", 0o755)
    host = Host(work)
    host.send(type="set", key="cli", value="claude")
    for voice in (True, False):
        host.send(type="send", text="explain the built", voice=voice)
        item = host.item("user")
        if item["body"] != "explain the built" or item.get("voice", False) != voice:
            fail(f"what you see is what you said, marked if spoken: {item}")
        host.idle()
        sent = open(work + "/claude.args").read()
        if ("dictated" in sent) != voice:
            fail(f"voice={voice}: {sent[-300:]}")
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
    with open(host.chat.stty + ".code") as f:
        if int(f.read()) >= 128:
            fail("it crashed on the way out")


def no_welcome(work):
    host = Host(work, welcome=False)
    host.chat.expect(r"Ask anything")  # drawn here instead
    host.chat.leave("\x04")


def history(work):
    def listed(message, session):
        return next((s for s in message.get("sessions", []) if s["id"] == session), None)

    def state_where(host, test):
        return host.expect(lambda m: m["type"] == "state" and test(m))

    host = Host(work)
    host.send(type="send", text="explain this")
    host.expect(lambda m: m["type"] == "delta")
    state = host.idle()
    first = state["session"]
    if not listed(state, first)["open"]:
        fail("the session in use is not open")
    host.send(type="removeSession", id=first)  # it is open
    host.send(type="renameSession", id=first, title="  My   own name ")
    state_where(host, lambda m: m["title"] == "My own name" and listed(m, first)["title"] == "My own name")
    host.send(type="new")
    state = state_where(host, lambda m: not m["session"])
    if not listed(state, first)["open"]:
        fail("leaving a session must not close it")
    host.send(type="closeSession", id=first)
    state_where(host, lambda m: listed(m, first) and not listed(m, first)["open"])
    host.send(type="open", id=first)
    state_where(host, lambda m: m["session"] == first and listed(m, first)["open"])
    host.send(type="closeSession", id=first)  # the one on screen
    state_where(host, lambda m: not m["session"] and listed(m, first) and not listed(m, first)["open"])
    host.expect(lambda m: m["type"] == "reset" and m["items"] == [])
    host.send(type="open", id=first)
    state_where(host, lambda m: m["session"] == first and listed(m, first)["open"])

    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta" and "still thinking" in m["text"])
    host.send(type="closeSession", id=first)
    if "still working" not in host.item("note")["title"]:
        fail("a working session was closed")
    host.send(type="stop")
    state_where(host, lambda m: not m["running"])
    host.send(type="close")
    host.chat.leave("")

    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    if listed(state, first)["open"]:
        fail("an old session came back as open")
    host.send(type="renameSession", id=first, title="Renamed in history")
    state_where(host, lambda m: listed(m, first) and listed(m, first)["title"] == "Renamed in history")
    host.send(type="removeSession", id=first)
    if first not in host.item("note")["title"]:
        fail("no way back was offered")
    state_where(host, lambda m: not listed(m, first))
    host.send(type="close")
    host.chat.leave("")


def git(where, *args):
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="t",
               GIT_AUTHOR_EMAIL="t@t", GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")
    return subprocess.run(["git", "-C", where, *args], env=env, check=True, capture_output=True, text=True).stdout


def repository(work):
    remote, project, other = work + "/remote.git", work + "/proj", work + "/other"
    subprocess.run(["git", "init", "-q", "--bare", "-b", "main", remote], check=True)
    git(project, "init", "-q", "-b", "main")
    for key, value in (("user.name", "t"), ("user.email", "t@t")):
        git(project, "config", key, value)
    git(project, "add", "-A")
    git(project, "commit", "-qm", "one")
    git(project, "remote", "add", "origin", remote)
    git(project, "push", "-qu", "origin", "main")
    subprocess.run(["git", "clone", "-q", remote, other], check=True)
    return remote, project, other


def pull_and_push(work):
    remote, project, other = repository(work)
    slow = work + "/slow-upload"
    with open(slow, "w") as f:
        f.write('#!/bin/sh\nsleep 3\nexec git-upload-pack "$@"\n')
    os.chmod(slow, 0o755)
    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    if state.get("git", {}).get("action") != "":
        fail(f"no git buttons in a repository: {state}")

    open(project + "/mine.txt", "w").write("mine\n")
    git(project, "add", "-A")
    git(project, "commit", "-qm", "mine")
    host.send(type="git", action="push")
    host.expect(lambda m: m["type"] == "state" and m["git"]["action"] == "push")
    host.expect(lambda m: m["type"] == "state" and m["git"]["action"] == "")
    if "mine" not in git(remote, "log", "--oneline"):
        fail("not pushed")

    git(other, "pull", "-q")
    open(other + "/theirs.txt", "w").write("theirs\n")
    git(other, "add", "-A")
    git(other, "commit", "-qm", "theirs")
    git(other, "push", "-q")
    git(project, "config", "remote.origin.uploadpack", slow)
    host.send(type="git", action="pull")
    host.expect(lambda m: m["type"] == "state" and m["git"]["action"] == "pull")
    host.send(type="send", text="explain this")  # waits for the files to be in place
    if "Queued until the pull" not in host.item("note")["title"]:
        fail("an agent was started during a pull")
    host.expect(lambda m: m["type"] == "state" and m["git"]["action"] == "")
    if not os.path.exists(project + "/theirs.txt"):
        fail("not pulled")
    host.expect(lambda m: m["type"] == "delta")  # and then it runs

    host.send(type="stop")
    host.send(type="send", text="SLOW")
    host.expect(lambda m: m["type"] == "delta" and "still thinking" in m["text"])
    host.send(type="git", action="pull")
    if "agent is working" not in host.item("note")["title"]:
        fail("pulled under a running agent")
    host.send(type="close")
    host.chat.leave("")


def side_pane(work):
    open(work + "/proj/shot.png", "wb").write(b"\x89PNG\r\n\x1a\n")
    host = Host(work)
    host.send(type="send", text="explain this", images=[work + "/proj/shot.png"])
    side = host.expect(lambda m: m["type"] == "side" and m["media"])
    if side["media"][0]["name"] != "shot.png" or side["media"][0]["by"] != "you":
        fail(f"media: {side}")
    host.idle()
    host.send(type="new")
    host.expect(lambda m: m["type"] == "side" and not m["media"] and not m["changes"])
    host.send(type="close")
    host.chat.leave("")


def no_repository(work):
    host = Host(work)
    if "git" in host.expect(lambda m: m["type"] == "state"):
        fail("git buttons outside a repository")
    host.send(type="close")
    host.chat.leave("")


def settings_are_kept(work):
    def value(state, name):
        setting = next(s for s in state["settings"] if s["id"] == name)
        return setting.get("on", setting.get("value"))

    host = Host(work)
    host.expect(lambda m: m["type"] == "state")
    host.send(type="setting", id="steps", value=False)
    host.send(type="setting", id="budget", value="saver")
    host.send(type="setting", id="budget", value="nonsense")
    host.expect(lambda m: m["type"] == "state" and value(m, "budget") == "saver")
    host.send(type="close")
    host.chat.leave("")

    drawn = t.Chat(work)  # the chat without CoderTerm has its own list of the same switches
    drawn.expect(r"Ask anything")
    drawn.send("/settings\r")
    drawn.expect(r"\[x\] Budget: saver")
    drawn.send("Steps")
    drawn.expect(r"\[ \] Steps")
    drawn.send("\r")
    drawn.expect(r"\[x\] Steps")
    drawn.send("\x1b")
    drawn.pump(0.5)
    drawn.send("\x1b")
    drawn.pump(0.5)
    drawn.leave("\x04")

    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    if not value(state, "steps"):
        fail(f"the drawn list did not save: {state['settings']}")
    host.send(type="setting", id="steps", value=False)
    host.expect(lambda m: m["type"] == "state" and not value(m, "steps"))
    host.send(type="close")
    host.chat.leave("")

    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    if value(state, "steps") or value(state, "budget") != "saver":
        fail(f"forgotten: {state['settings']}")
    host.send(type="setting", id="steps", value=True)
    host.send(type="setting", id="budget", value="")
    host.expect(lambda m: m["type"] == "state" and value(m, "steps") and value(m, "budget") == "")
    host.send(type="close")
    host.chat.leave("")


def options_are_remembered(work):
    def option(state, name):
        return next((o for o in state["options"] if o["id"] == name), None)

    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    first = state["options"][0]["id"]
    host.send(type="option", id=first, on=True)
    host.send(type="option", id="autocompact", on=False)
    host.send(type="addOption", name="short-answers", text="Answer in one line.")
    host.expect(lambda m: m["type"] == "state" and option(m, "short-answers"))
    host.send(type="close")
    host.chat.leave("")

    host = Host(work)
    state = host.expect(lambda m: m["type"] == "state")
    own = option(state, "short-answers")
    if not own or not own["on"] or not own["own"] or not option(state, first)["on"] or option(state, "autocompact")["on"]:
        fail(f"forgotten: {state['options']}")
    host.send(type="send", text="/status")
    host.send(type="close")
    host.chat.leave("")

    drawn = t.Chat(work)  # the chat without CoderTerm reads the same list
    drawn.expect(r"Ask anything")
    drawn.send("/options\r")
    drawn.expect(r"Options for this session")
    drawn.send("short")
    drawn.expect(r"\[x\] short-answers")
    drawn.send("\x1b")
    drawn.pump(0.5)
    drawn.send("\x1b")
    drawn.pump(0.5)
    drawn.leave("\x04")

    host = Host(work)
    host.expect(lambda m: m["type"] == "state")
    host.send(type="removeOption", id="short-answers")
    host.expect(lambda m: m["type"] == "state" and not option(m, "short-answers"))
    host.send(type="close")
    host.chat.leave("")


for scenario in (history, pull_and_push, side_pane, no_repository, options_are_remembered, settings_are_kept, conversation, asks_when_told_to, terminal_goes_away, stop_while_scouting, stop_keeps_what_was_queued,
                 queued_can_be_edited_and_dropped, queued_can_be_sent_at_once, sessions_say_when_they_are_done, commands_reach_claude_as_typed,
                 back_to_a_reply_being_written, prompt_on_the_command_line, no_such_session, no_welcome, voice, claude_asks_and_you_answer,
                 a_dictated_message_is_marked_for_the_agent, pull_request, words_around_a_tool):
    scenario(t.folder())
    print("PASS", scenario.__name__)

#!/bin/sh
# End-to-end check of pluminate-ai against a fake agy. Usage: cli_test.sh <pluminate-ai>
# Everything (home, settings, sessions) lives in a temporary folder, so no real agent is reached.
coder=$1
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/home" "$work/bin" "$work/proj" "$work/repo" "$work/sessions" "$work/settings/Pluminate"

# The fake tells the harness stages apart by their prompts.
cat > "$work/bin/agy" <<'EOF'
#!/bin/sh
work=$(dirname "$0")/..
say() {
    text=$(printf '%s' "$1" | sed 's/"/\\"/g')
    printf '{"event":"step_update","step_update":{"step_type":"agent_response","text_delta":"%s"}}\n' "$text"
}
printf '%s\n' "$*" >> "$work/prompts"
echo '{"event":"init","conversation_id":"fake"}'
case "$*" in
*'long-term memory of how one user'*) say 'ADD global: Likes tea.' ;;
*'output ONLY the title'*) say "Fake Title" ;;
*'codebase scout'*) say "file.txt" ;;
*'"findings"'*) echo review >> "$work/calls"; say "$(cat "$work/review.json")" ;;
*'"remaining"'*) echo verify >> "$work/calls"; say '{"complete":true,"requirements":[],"remaining":[]}' ;;
*SLOW*) sleep 60 & echo $! > "$work/agent.pid"; wait ;;
*EDIT*) echo run >> "$work/calls"; echo change >> file.txt
    echo '{"event":"step_update","step_update":{"step_type":"tool","state":"DONE","tool_name":"run_command","tool_info":{}}}'
    say "fake reply" ;;
*ELSEWHERE*) echo run >> "$work/calls"; echo other >> file.txt; say "fake reply" ;; # someone else edits during a plain reply
*) say "fake reply" ;;
esac
echo '{"event":"result","result":{"status":"SUCCESS","usage":{"input_tokens":10,"output_tokens":2}}}'
EOF
chmod +x "$work/bin/agy"
echo "PATH=\"$work/bin:\$PATH\"" > "$work/home/.profile"
export HOME="$work/home" CFFIXED_USER_HOME="$work/home" SHELL=/bin/sh
export PATH="$work/bin:/usr/bin:/bin" PL_AI_SESSION_DIR="$work/sessions"
export PL_AI_MEMORY_DIR="$work/memory"
export PL_SETTINGS_DIR="$work/settings"
unset PL_AI_MOCK
cat > "$work/settings/Pluminate/Pluminate.ini" <<'EOF'
[ai]
harness\orchestratorMode=suggest
harness\autoRunOptIn=true
harness\minReviewComplexity=trivial
EOF
export GIT_AUTHOR_NAME=Test GIT_AUTHOR_EMAIL=test@example.com GIT_COMMITTER_NAME=Test GIT_COMMITTER_EMAIL=test@example.com
(cd "$work/repo" && git init -q && echo one > file.txt && git add . && git commit -qm one) || exit 1
echo one > "$work/proj/file.txt"

fail() { echo "FAIL: $*"; exit 1; }
run() { "$coder" "$@" -C "$work/proj" < /dev/null; }
snapshot() { cat "$work"/sessions/*.json | cksum; }
wait_for_agent() {
    i=0
    while [ ! -s "$work/agent.pid" ]; do
        i=$((i + 1)); [ $i -gt 300 ] && fail "the agent never started"
        sleep 0.1
    done
}

reply=$(run run "hi" --cli agy --yes 2>"$work/err") || fail "run exited $?: $(cat "$work/err")"
[ "$reply" = "fake reply" ] || fail "stdout was '$reply'"

run run "hi" --cli agy > "$work/out" 2>&1
[ $? = 2 ] || fail "no terminal and no --yes should be refused: $(cat "$work/out")"

(export PLUMTERM_NO_AI=1; run run "hi" --cli agy --yes) > "$work/out" 2>&1 && fail "it started in the shell beside a chat"
grep -q "doesn't start in this terminal" "$work/out" || fail "no reason given: $(cat "$work/out")"

# A non-trivial task is scouted first; the finished scout must not hold the session open.
start=$(date +%s)
run run "implement a retry feature with unit tests" --cli agy --yes > /dev/null 2>"$work/err" || fail "scouted run: $(cat "$work/err")"
grep -qi scout "$work/err" || fail "the run was not scouted: $(cat "$work/err")"
[ $(($(date +%s) - start)) -lt 15 ] || fail "a scouted run took too long to settle"

# Review and verification belong to the run: it ends once, after both.
echo '{"findings":[],"evidence":"fine"}' > "$work/review.json"
"$coder" run "EDIT" -C "$work/repo" --cli agy --yes --review --verify --json < /dev/null > "$work/json" 2>"$work/err" \
    || fail "reviewed run exited $?: $(cat "$work/err" "$work/json")"
[ "$(tr '\n' ' ' < "$work/calls")" = "run review verify " ] || fail "stages were: $(cat "$work/calls")"
/usr/bin/python3 -I -c 'import json,sys
lines=[json.loads(l) for l in open(sys.argv[1])]
kinds=[l["type"] for l in lines]
assert kinds[0]=="session" and kinds[-1]=="done" and kinds.count("done")==1, kinds
assert lines[-1]["state"]=="completed" and lines[-1]["verified"] and lines[-1]["reviewFindings"]==0, lines[-1]
assert any(l.get("event",{}).get("title","").startswith("Verified") for l in lines), "no verify report"
' "$work/json" || fail "unexpected JSON"

echo '{"findings":["file.txt: wrong"],"evidence":"no"}' > "$work/review.json"
"$coder" run "EDIT" -C "$work/repo" --cli agy --yes --review < /dev/null > "$work/out" 2>&1
[ $? = 4 ] || fail "open findings should exit 4: $(cat "$work/out")"

# A plain reply is not blamed for what somebody else changes in the meantime.
: > "$work/calls"
"$coder" run "ELSEWHERE" -C "$work/repo" --cli agy --yes --review --verify < /dev/null > "$work/out" 2>&1 \
    || fail "a plain reply exited $?: $(cat "$work/out")"
[ "$(tr '\n' ' ' < "$work/calls")" = "run " ] || fail "a plain reply was reviewed: $(cat "$work/calls")"

# A blank tab somebody else opened is not taken over.
cat > "$work/sessions/s-blank.json" <<EOF
{"id":"s-blank","title":"New Session","projectPath":"$(cd "$work/proj" && pwd -P)","isOpenTab":true,"createdMs":1,"updatedMs":1,"state":"idle"}
EOF
/usr/bin/python3 -I -c 'import json,sys
index=sys.argv[1]+"/index.json"
entries=json.load(open(index))
s=json.load(open(sys.argv[1]+"/s-blank.json"))
entries.append(dict(s,turnCount=0))
json.dump(entries,open(index,"w"))
' "$work/sessions"
blank=$(cksum < "$work/sessions/s-blank.json")
run run "hi" --cli agy --yes > /dev/null 2>&1 || fail "run beside a blank tab"
/usr/bin/python3 -I -c 'import json,sys
assert not json.load(open(sys.argv[1])).get("turns"), "the blank tab was used"
' "$work/sessions/s-blank.json" || fail "a blank tab was taken over"

id=$(run run "hi" --cli agy --yes --json 2>/dev/null | /usr/bin/python3 -I -c 'import json,sys; print(json.loads(sys.stdin.readline())["id"])')
[ -n "$id" ] || fail "no session id"
before=$(snapshot)
run sessions > /dev/null
[ "$before" = "$(snapshot)" ] || fail "listing changed the store"

# A running session: listed as such, refused to a second process, and stopped cleanly.
"$coder" resume "$id" "SLOW" -C "$work/proj" --cli agy --yes --json < /dev/null > "$work/json" 2>/dev/null &
first=$!
wait_for_agent
run sessions | grep -q "^$id  running" || fail "not listed as running"
run resume "$id" "hi" --yes > "$work/out" 2>&1
[ $? = 3 ] || fail "a second process was not refused: $(cat "$work/out")"
agent=$(cat "$work/agent.pid")
kill -TERM $first
wait $first
[ $? = 130 ] || fail "a stopped run should exit 130"
tail -1 "$work/json" | grep -q '"type":"done"' || fail "no done line after stopping"
run sessions | grep -q "^$id  interrupted" || fail "stopped run listed as: $(run sessions | grep "^$id")"
sleep 1
kill -0 "$agent" 2>/dev/null && fail "the agent outlived the run"

# A killed owner must not keep the session locked.
rm "$work/agent.pid"
"$coder" resume "$id" "SLOW" -C "$work/proj" --cli agy --yes < /dev/null > /dev/null 2>&1 &
first=$!
wait_for_agent
kill -9 $first
wait $first 2>/dev/null
kill "$(cat "$work/agent.pid")" 2>/dev/null
run resume "$id" "hi" --cli agy --yes > "$work/out" 2>&1 || fail "lock of a killed process: $(cat "$work/out")"

# Chat is the default: one session for every line, until the input ends.
reply=$(printf 'hi\nhi again\n' | "$coder" -C "$work/proj" --cli agy --yes 2>"$work/err") || fail "chat: $(cat "$work/err")"
[ "$reply" = "fake reply
fake reply" ] || fail "chat replied '$reply'"
chat=$(run sessions | awk '$3 == 4 {print $1}')
[ -n "$chat" ] || fail "the chat did not keep one session: $(run sessions)"

# resume and -c reopen a session; /new starts another; a first prompt can be given.
printf 'hi\n' | "$coder" resume "$chat" -C "$work/proj" --cli agy --yes > /dev/null 2>&1 || fail "resume into chat"
printf '' | "$coder" "hi" -C "$work/proj" -c --cli agy --yes > /dev/null 2>&1 || fail "continue with a first prompt"
run sessions | grep -q "^$chat .* 8 turns" || fail "not the same session: $(run sessions)"
count=$(run sessions | wc -l)
printf '/new\nhi\n/exit\n' | "$coder" -C "$work/proj" --cli agy --yes > /dev/null 2>&1 || fail "/new"
[ $(($(run sessions | wc -l) - count)) = 1 ] || fail "/new did not add one session: $(run sessions)"

# Leaving without a prompt leaves nothing behind.
count=$(run sessions | wc -l)
run --cli agy --yes > /dev/null 2>&1 || fail "empty chat"
[ "$(run sessions | wc -l)" = "$count" ] || fail "an empty chat left a session"

reply=$(run -p "hi" --cli agy --yes 2>/dev/null) || fail "-p"
[ "$reply" = "fake reply" ] || fail "-p replied '$reply'"
reply=$(echo hi | "$coder" -p -C "$work/proj" --cli agy --yes 2>/dev/null)
[ "$reply" = "fake reply" ] || fail "piped -p replied '$reply'"

# Slash commands: none of them reaches the agent; a path does.
printf '/help\n/cli agy\n/effort high\n/model\n/status\n/bogus\nhi\n/resume\n' \
    | "$coder" -C "$work/proj" --yes > "$work/out" 2>"$work/err" || fail "commands: $(cat "$work/err")"
[ "$(cat "$work/out")" = "fake reply" ] || fail "commands printed '$(cat "$work/out")'"
grep -q "agent AGY · model auto · effort high" "$work/err" || fail "overrides not shown: $(cat "$work/err")"
grep -q "Unknown command /bogus" "$work/err" || fail "unknown command not reported"
grep -q "/resume <number> reopens one" "$work/err" || fail "/resume listed nothing"
count=$(run sessions | wc -l)
printf '/resume\n/resume 1\nhi\n' | "$coder" -C "$work/proj" --cli agy --yes > /dev/null 2>"$work/err" || fail "/resume 1: $(cat "$work/err")"
grep -q "Resumed: " "$work/err" || fail "did not resume: $(cat "$work/err")"
[ "$(run sessions | wc -l)" = "$count" ] || fail "resuming added a session"
reply=$(printf '/tmp/x is a path\n' | "$coder" -C "$work/proj" --cli agy --yes 2>/dev/null)
[ "$reply" = "fake reply" ] || fail "a path was taken for a command"

# A resumed session keeps its own agent and effort, also when the model is changed.
rm "$work"/sessions/*.json
printf '/cli agy\n/effort high\nhi\n' | "$coder" -C "$work/proj" --yes > /dev/null 2>&1 || fail "could not save the overrides"
printf '/status\n/resume\n/resume 1\n/model m1\n/status\n' | "$coder" -C "$work/proj" --yes > /dev/null 2>"$work/err" || fail "resume overrides"
grep -q "agent AGY · model m1 · effort high" "$work/err" || fail "overrides were lost: $(cat "$work/err")"
printf '/model opus\n' | "$coder" -C "$work/proj" --yes > /dev/null 2>"$work/err"
grep -q "Choose an agent with /cli" "$work/err" || fail "a model was accepted without an agent"

# Options without the input box: listed, set before the first prompt, kept by the session.
rm "$work"/sessions/*.json
printf '/options review on\n/options review off\n/options solid on\n/options nope on\n/options\nhi\n' \
    | "$coder" -C "$work/proj" --review --cli agy --yes > /dev/null 2>"$work/err" || fail "/options: $(cat "$work/err")"
grep -q "\[x\] solid" "$work/err" || fail "an option was not switched on: $(cat "$work/err")"
grep -q "\[ \] review" "$work/err" || fail "--review could not be switched off: $(cat "$work/err")"
grep -q "Use /options <id> on|off" "$work/err" || fail "a wrong option was accepted"
grep -Eq '"reviewEnabled": ?false' "$work"/sessions/*.json || fail "the session still reviews"

printf '/agents agy off\n/agents\n/agents agy on\n/agents\n/agents nope on\n' \
    | "$coder" -C "$work/proj" --yes > /dev/null 2>"$work/err" || fail "/agents: $(cat "$work/err")"
grep -q "\[ \] agy" "$work/err" || fail "agy was not switched off: $(cat "$work/err")"
grep -q "\[x\] agy" "$work/err" || fail "agy was not switched back on: $(cat "$work/err")"
grep -q "Use /agents <" "$work/err" || fail "a wrong agent was accepted"

printf '/options add changelog Note every fix in CHANGELOG.md.\n/options add review x\n/options\nhello\n' \
    | "$coder" -C "$work/proj" --cli agy --yes > /dev/null 2>"$work/err" || fail "/options add: $(cat "$work/err")"
grep -q "\[x\] changelog" "$work/err" || fail "the added option is not on: $(cat "$work/err")"
grep -q "'review' cannot be used" "$work/err" || fail "a built-in name was taken: $(cat "$work/err")"
grep -q "Note every fix in CHANGELOG" "$work/prompts" || fail "the instructions were not sent"
printf '/options remove changelog\n/options\n/options remove changelog\n' \
    | "$coder" -C "$work/proj" --yes > /dev/null 2>"$work/err" || fail "/options remove: $(cat "$work/err")"
grep -q "\] changelog" "$work/err" && fail "the option was not removed: $(cat "$work/err")"
grep -q "You have no option 'changelog'" "$work/err" || fail "a missing option was removed"

printf '/resume\n/resume 1\n/close\n' \
    | "$coder" -C "$work/proj" --yes > /dev/null 2>"$work/err" || fail "/close: $(cat "$work/err")"
grep -q "Closed: " "$work/err" || fail "the session was not closed: $(cat "$work/err")"
printf '/close\n' | "$coder" -C "$work/proj" --yes > /dev/null 2>"$work/err" || fail "/close with no session: $(cat "$work/err")"
grep -q "no session to close" "$work/err" || fail "closed nothing: $(cat "$work/err")"

# A budget picks the model, and can be changed.
: > "$work/prompts"
printf '/budget saver\nhello\n/budget saver model agy alpha-1\nhello again\n/budget saver order agy,claude\n/budget off\n' \
    | "$coder" -C "$work/proj" --cli agy --yes > /dev/null 2>"$work/err" || fail "/budget: $(cat "$work/err")"
grep -q "model gemini-4-neon-low" "$work/prompts" || fail "the budget's model was not used: $(cat "$work/prompts")"
grep -q "model alpha-1" "$work/prompts" || fail "the changed model was not used"
grep -q "saver (in use): agy → claude" "$work/err" || fail "the order was not changed: $(cat "$work/err")"

# /memory: added entries reach the agent; suggestions wait to be accepted.
chat() { printf '%s\n' "$@" | "$coder" -C "$work/proj" --cli agy --yes 2>&1; }
: > "$work/prompts"
out=$(chat "/memory add Answer in French." "hello" "/memory update" "/memory") || fail "memory chat: $out"
grep -q 'Answer in French' "$work/prompts" || fail "the memory did not reach the agent: $out"
echo "$out" | grep -q 'add "Likes tea."' || fail "no suggestion: $out"
grep -q tea "$work"/memory/global.md && fail "a suggestion was saved without being accepted"
out=$(chat "/memory keep all") || fail "keep: $out"
grep -q '^- Likes tea.$' "$work"/memory/global.md || fail "the accepted suggestion was not saved: $out"

# /review: reviews current git changes and passes any focus to the reviewer.
: > "$work/calls"
: > "$work/prompts"
echo '{"findings":[],"evidence":"fine"}' > "$work/review.json"
echo reviewed >> "$work/repo/file.txt"
printf '/review check error handling\n' | "$coder" -C "$work/repo" --cli agy --yes > "$work/out" 2>"$work/err" \
    || fail "/review exited $?: $(cat "$work/err" "$work/out")"
[ "$(tr '\n' ' ' < "$work/calls")" = "review " ] || fail "/review calls were: $(cat "$work/calls")"
grep -q "check error handling" "$work/prompts" || fail "/review focus did not reach reviewer"

echo "PASS"

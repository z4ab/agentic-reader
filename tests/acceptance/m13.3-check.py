#!/usr/bin/env python3
"""Checks after each run of tests/acceptance/m13.3.sh.

usage: m13.3-check.py run1|run2|run3 FIXTURE

FIXTURE is /tmp/agentic-reader-m13.3 (layout in m13.3.sh). Reads the fake's
log (FIXTURE/fake-run<N>.log), FIXTURE/proj/.reader and FIXTURE/other/.reader.

Prints every problem, not only the first, and exits 1 when there is any:
  m13.3-check: STEPS ...  the run did not drive the app as planned (wrong
                          prompt, chat or ending). Not a fault in saving.
  m13.3-check: FAIL ...   a transcript or project.json is wrong.
Pass: "m13.3-check: run<N> ok".

Each transcript is compared whole, so a reply saved twice, or an extra line,
fails. A line is checked for role, text, ts, cost_usd and "incomplete", which
must be exactly true or absent.
"""

import json
import os
import sys

COST = 0.0010
TS = "ts"

problems = []


def steps(cond, reason):
    if not cond:
        problems.append("STEPS " + reason)


def expect(cond, reason):
    if not cond:
        problems.append("FAIL " + reason)


def streamed(word):
    return f"First piece of {word}, second piece of {word}."


def user(text):
    return {"role": "user", "text": text}


def partial(word):
    """A reply that ended without `result`."""
    return {"role": "assistant", "text": streamed(word), "incomplete": True}


def whole(word="OKAY"):
    return {"role": "assistant", "text": streamed(word), "cost_usd": COST}


def stopped_with_result(word):
    return {**whole(word), "incomplete": True}


def with_tool(word):
    # A tool call starts a new paragraph, as in finished replies.
    return {**partial(word), "text": f"First piece of {word}, \n\nsecond piece of {word}."}


# name: (transcript, whether the chat has a session id) after each run. The
# first user message names the chat.
RUN1 = {
    "OKAY": ([user("OKAY base chat"), whole()], True),
    "RESULTERR": ([user("RESULTERR reply"), partial("RESULTERR")], False),
    "PROCESSERR": ([user("PROCESSERR reply"), partial("PROCESSERR")], False),
    "EXIT": ([user("EXIT reply"), partial("EXIT")], False),
    "STOPERR": ([user("STOPERR reply"), partial("STOPERR")], False),
    "STOPRESULT": ([user("STOPRESULT reply"), stopped_with_result("STOPRESULT")], True),
    "PROCEXIT": ([user("PROCEXIT reply"), partial("PROCEXIT")], False),
    "TOOLERR": ([user("TOOLERR reply"), with_tool("TOOLERR")], False),
    "RATEERR": ([user("RATEERR reply"), partial("RATEERR")], False),
    "EARLYERR": ([user("EARLYERR reply")], False),
    "BLANKERR": ([user("BLANKERR reply")], False),
    "AUTHERR": ([user("AUTHERR reply"), partial("AUTHERR")], False),
}
RUN2 = {**RUN1, "quit": ([user("HOLD until quit"), partial("HOLD")], False)}
RUN3 = {
    **RUN1,
    # Its session cannot resume in run 3: the first prompt fails after text.
    "OKAY": ([user("OKAY base chat"), whole(),
              user("MISSINGERR on resume"), partial("MISSINGERR")], True),
    "quit": ([user("HOLD until quit"), partial("HOLD"),
              user("OKAY follow up"), whole()], True),
    "continued": ([user("OKAY continued"), whole()], True),
    "settings": ([user("HOLD until settings"), partial("HOLD"),
                  user("OKAY after settings"), whole()], True),
    "switch": ([user("HOLD until switch"), partial("HOLD")], False),
    "stop, then quit": ([user("HANG until quit"), partial("HANG")], False),
}

# (prompt, how the fake ended it) in order, for each sidecar process. None:
# the reply was still running when the app closed or replaced the process.
# A HOLD ended by the app may be answered or not, both are fine.
ANY = object()
LOG1 = [
    [("OKAY base chat", "result"), ("RESULTERR reply", "result-error"),
     ("PROCESSERR reply", "process"), ("EXIT reply", "exit")],
    [("STOPERR reply", "interrupted"), ("STOPRESULT reply", "result"),
     ("PROCEXIT reply", "process")],
    [("TOOLERR reply", "result-error"), ("RATEERR reply", "rate_limit"),
     ("EARLYERR reply", "result-error"), ("BLANKERR reply", "result-error"),
     ("AUTHERR reply", "auth")],
]
LOG2 = [[("HOLD until quit", ANY)]]
LOG3 = [
    [("OKAY follow up", "result"), ("MISSINGERR on resume", "session_missing"),
     ("OKAY continued", "result"), ("HOLD until settings", ANY)],
    [("OKAY after settings", "result"), ("HOLD until switch", ANY),
     ("HANG until quit", None)],
]


def read_log(path):
    if not os.path.isfile(path):
        steps(False, f"no fake sidecar log at {path}")
        return []
    procs = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            obj = json.loads(line)
            if obj.get("fake") == "start":
                procs.append([])
            else:
                procs[-1].append(obj)
    return procs


def prompts(proc):
    """[typed text, how it ended, whole prompt] of each prompt of a process."""
    out = []
    by_chat = {}
    for m in proc:
        if m.get("type") == "prompt":
            entry = [m["text"].strip().split("\n")[-1], None, m["text"]]
            out.append(entry)
            by_chat[m["chat_id"]] = entry
        elif m.get("fake") == "ended":
            how = m["how"]
            if how == "result" and m["word"].endswith("ERR"):
                how = "result-error"
            by_chat[m["chat_id"]][1] = how
    return out


def check_log(path, want):
    procs = read_log(path)
    steps(len(procs) == len(want), f"the fake started {len(procs)} times, expected {len(want)}")
    for i, (proc, expected) in enumerate(zip(procs, want), 1):
        got = [(text, how) for text, how, _ in prompts(proc)]
        same = len(got) == len(expected) and all(
            g[0] == e[0] and (e[1] is ANY or g[1] == e[1]) for g, e in zip(got, expected))
        steps(same, f"sidecar process {i} got {got}, expected {[(t, '*' if h is ANY else h) for t, h in expected]}")
        for m in proc:
            if m.get("fake") == "streamed" and m["word"] not in ("EARLYERR", "BLANKERR"):
                steps(m["text"] == streamed(m["word"]), f"the fake streamed {m['text']!r}")
    return procs


def load(root):
    """{chat id: (entry of project.json, transcript lines)}"""
    reader = os.path.join(root, ".reader")
    path = os.path.join(reader, "project.json")
    if not os.path.isfile(path):
        expect(False, f"missing {path}")
        return {}
    with open(path, encoding="utf-8") as f:
        chats = json.load(f).get("chats", [])
    out = {}
    for chat in chats:
        lines = []
        file = os.path.join(reader, "chats", chat["id"] + ".jsonl")
        if os.path.exists(file):
            with open(file, encoding="utf-8") as f:
                for n, line in enumerate(f, 1):
                    try:
                        lines.append(json.loads(line))
                    except ValueError:
                        expect(False, f"{file}:{n} is not JSON: {line[:200]!r}")
        out[chat["id"]] = (chat, lines)
    return out


def brief(line):
    return {k: v for k, v in line.items() if k != TS}


def check_chats(root, want):
    chats = load(root)
    used = set()
    for name, (transcript, has_session) in want.items():
        found = [(c, t) for c, t in chats.values() if t and t[0].get("text") == transcript[0]["text"]]
        if len(found) != 1:
            steps(False, f"{len(found)} chats start with {transcript[0]['text']!r}, expected one")
            continue
        chat, lines = found[0]
        used.add(chat["id"])
        got = [brief(line) for line in lines]
        expect(got == transcript, f"chat {name}: transcript is\n    {got}\n  expected\n    {transcript}")
        expect(all(isinstance(line.get(TS), str) and line[TS] for line in lines),
               f"chat {name}: a line has no ts")
        expect(chat.get("updated") == lines[-1].get(TS),
               f"chat {name}: updated {chat.get('updated')!r} is not the time of its last line")
        session = "sess-" + chat["id"] if has_session else None
        expect(chat.get("session_id") == session,
               f"chat {name}: session_id {chat.get('session_id')!r}, expected {session!r}")
    extra = [t[0].get("text") for cid, (_, t) in chats.items() if cid not in used and t]
    steps(not extra, f"chats this run did not plan: {extra}")


def run1(fix):
    check_log(os.path.join(fix, "fake-run1.log"), LOG1)
    check_chats(os.path.join(fix, "proj"), RUN1)


def run2(fix):
    procs = check_log(os.path.join(fix, "fake-run2.log"), LOG2)
    steps(bool(procs) and procs[-1][-1].get("fake") == "eof", "the app did not close the sidecar")
    check_chats(os.path.join(fix, "proj"), RUN2)


def run3(fix):
    procs = check_log(os.path.join(fix, "fake-run3.log"), LOG3)
    check_chats(os.path.join(fix, "proj"), RUN3)

    sent = [whole_text for proc in procs for text, _, whole_text in prompts(proc)
            if text == "OKAY continued"]
    steps(len(sent) == 1, f"{len(sent)} prompts in the continued chat")
    if sent:
        expect("[assistant]\n" + streamed("OKAY") in sent[0],
               f"the continued chat's prompt lacks the whole reply:\n{sent[0]}")
        expect("[assistant, incomplete]\n" + streamed("MISSINGERR") in sent[0],
               f"the continued chat's prompt lacks the labelled incomplete reply:\n{sent[0]}")

    # The switch happened while HOLD ran, and its text stayed in its project.
    switched = [m.get("path") for m in (procs[-1] if procs else []) if m.get("type") == "open_project"]
    proj, other = (os.path.join(fix, d) for d in ("proj", "other"))
    steps(switched == [proj, other, proj], f"the restarted sidecar's open_project paths were {switched}")
    for chat, lines in load(other).values():
        expect(not lines, f"other/ got messages of proj/: {[brief(line) for line in lines]}")


def main():
    runs = {"run1": run1, "run2": run2, "run3": run3}
    if len(sys.argv) != 3 or sys.argv[1] not in runs:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    runs[sys.argv[1]](sys.argv[2])
    for problem in problems:
        print("m13.3-check: " + problem, file=sys.stderr)
    if problems:
        sys.exit(1)
    print(f"m13.3-check: {sys.argv[1]} ok")


if __name__ == "__main__":
    main()

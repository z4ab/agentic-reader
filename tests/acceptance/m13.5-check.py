#!/usr/bin/env python3
"""Checks after each run of tests/acceptance/m13.5.sh.

usage: m13.5-check.py run1|run2|run3 FIXTURE

FIXTURE is /tmp/agentic-reader-m13.5 (layout in m13.5.sh). Reads the fake's log
(FIXTURE/fake-run<N>.log), FIXTURE/proj/.reader and FIXTURE/other/.reader.
Prints every problem and exits 1 when there is any. Pass: "m13.5-check: run<N> ok".

The log must hold exactly the opens and prompts below, in order, per sidecar
process. So a prompt sent without a click, a missing or second resume, or a
prompt lost to a closed chat all fail. A prompt sent again must follow the
failure by at least RETRY_GAP seconds (the steps wait longer before the click)
and carry the same context. Each transcript is compared whole: one user line
per send, one assistant line per reply.
"""

import json
import os
import sys

COST = 0.0010
RETRY_GAP = 1.0

problems = []


def expect(cond, reason):
    if not cond:
        problems.append(reason)


def user(text):
    return {"role": "user", "text": text}


def streamed(typed):
    word = typed.split()[0]
    return f"First piece of {word}, second piece of {word}."


def sent(typed, *endings):
    """The transcript lines of `typed`, sent once per ending: ok, cut or none."""
    lines = []
    for how in endings:
        lines.append(user(typed))
        if how == "ok":
            lines.append({"role": "assistant", "text": streamed(typed), "cost_usd": COST})
        elif how == "cut":
            lines.append({"role": "assistant", "text": streamed(typed), "incomplete": True})
    return lines


# name: transcript after each run. The first message is also the chat's title.
RUN1 = {
    "fresh": sent("PROCESS1 fresh chat", "cut", "ok"),
    "exit": sent("OKAY exit base", "ok"),
    "result": sent("OKAY result base", "ok"),
    "drop": sent("OKAY drop base", "ok"),
    "twice": sent("OKAY twice base", "ok"),
    "gone": sent("OKAY gone base", "ok"),
    "last": sent("OKAY last base", "ok"),
}
RUN2 = {
    "fresh": RUN1["fresh"] + sent("PROCESS1 after restart", "cut", "ok"),
    "exit": RUN1["exit"] + sent("EXIT1 after restart", "cut", "ok"),
    "result": RUN1["result"] + sent("RESULT1 after restart", "cut") + sent("INTERNAL1 after that", "cut")
    + sent("OKAY after errors", "ok"),
    "drop": RUN1["drop"] + sent("DROP1 after restart", "cut") + sent("OKAY after drop", "none", "ok"),
    "twice": RUN1["twice"] + sent("PROCESS2 two crashes", "cut", "cut", "ok")
    + sent("PROCESS1 after success", "cut") + sent("EXIT1 after switch", "cut")
    + sent("OKAY still usable", "ok"),
    "continued": sent("OKAY continued", "ok"),
    "gone": RUN1["gone"] + sent("OKAY gone reply", "ok") + sent("GONE now", "none"),
    "gone continued": sent("OKAY gone continued", "ok"),
    "last": RUN1["last"] + sent("LOST1 crash then gone", "cut", "none"),
}
RUN3 = {
    **RUN2,
    "procexit": sent("PROCEXIT1 both events", "cut", "ok"),
    "switch": sent("PROCESS1 before switch", "cut") + sent("OKAY after project switch", "ok"),
}

# Per sidecar process: ("new" or "resume", chat) and (chat, typed text, how the
# fake ended it). "empty" is a chat with no message, "other" one of other/.
LOG1 = [[
    ("new", "fresh"),
    ("fresh", "PROCESS1 fresh chat", "process"),
    ("new", "fresh"),
    ("fresh", "PROCESS1 fresh chat", "result"),
    ("new", "exit"), ("exit", "OKAY exit base", "result"),
    ("new", "result"), ("result", "OKAY result base", "result"),
    ("new", "drop"), ("drop", "OKAY drop base", "result"),
    ("new", "twice"), ("twice", "OKAY twice base", "result"),
    ("new", "gone"), ("gone", "OKAY gone base", "result"),
    ("new", "last"), ("last", "OKAY last base", "result"),
]]
LOG2 = [
    [
        ("resume", "last"),
        ("resume", "fresh"),
        ("fresh", "PROCESS1 after restart", "process"),
        ("resume", "fresh"),
        ("fresh", "PROCESS1 after restart", "result"),
        ("resume", "exit"),
        ("exit", "EXIT1 after restart", "exit"),
    ],
    [
        ("resume", "exit"),
        ("exit", "EXIT1 after restart", "result"),
        ("resume", "result"),
        ("result", "RESULT1 after restart", "result-error"),
        ("result", "INTERNAL1 after that", "internal"),
        ("result", "OKAY after errors", "result"),
        ("resume", "drop"),
        ("drop", "DROP1 after restart", "result-error"),
        ("drop", "OKAY after drop", "unknown_chat"),
        ("resume", "drop"),
        ("drop", "OKAY after drop", "result"),
        ("resume", "twice"),
        ("twice", "PROCESS2 two crashes", "process"),
        ("resume", "twice"),
        ("twice", "PROCESS2 two crashes", "process"),
        ("resume", "twice"),
        ("twice", "PROCESS2 two crashes", "result"),
        ("twice", "PROCESS1 after success", "process"),
        ("resume", "twice"),
        ("new", "empty"),
        ("twice", "EXIT1 after switch", "exit"),
    ],
    [
        ("resume", "twice"),
        ("new", "continued"),
        ("continued", "OKAY continued", "result"),
        ("twice", "OKAY still usable", "result"),
        ("resume", "gone"),
        ("gone", "OKAY gone reply", "result"),
        ("gone", "GONE now", "session_missing"),
        ("new", "gone continued"),
        ("gone continued", "OKAY gone continued", "result"),
        ("resume", "last"),
        ("last", "LOST1 crash then gone", "process"),
        ("resume", "last"),
        ("last", "LOST1 crash then gone", "session_missing"),
    ],
]
LOG3 = [
    [
        ("resume", "last"),
        ("new", "procexit"),
        # The fake exits before it reads the reopen.
        ("procexit", "PROCEXIT1 both events", "process"),
    ],
    [
        ("new", "procexit"),
        ("procexit", "PROCEXIT1 both events", "result"),
        ("new", "switch"),
        ("switch", "PROCESS1 before switch", "process"),
        ("new", "switch"),
        ("new", "other"),
        ("new", "switch"),
        ("switch", "OKAY after project switch", "result"),
    ],
]


def load(root):
    """{chat id: (entry of project.json, transcript lines without ts)}"""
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
                lines = [json.loads(line) for line in f]
        out[chat["id"]] = (chat, [{k: v for k, v in line.items() if k != "ts"} for line in lines])
    return out


def check_chats(fix, want):
    """Compares the saved chats and returns {chat id: name}."""
    names = {}
    chats = load(os.path.join(fix, "proj"))
    for name, transcript in want.items():
        first = transcript[0]["text"]
        found = [(c, t) for c, t in chats.values() if t and t[0].get("text") == first]
        if len(found) != 1:
            expect(False, f"{len(found)} chats start with {first!r}, expected one")
            continue
        chat, lines = found[0]
        names[chat["id"]] = name
        expect(lines == transcript, f"chat {name}: transcript is\n    {lines}\n  expected\n    {transcript}")
        expect(chat.get("title") == first, f"chat {name}: title {chat.get('title')!r}, expected {first!r}")
        expect(chat.get("session_id") == "sess-" + chat["id"],
               f"chat {name}: session_id {chat.get('session_id')!r} is not the session of its first reply")
    for chat_id, (_, lines) in chats.items():
        if chat_id not in names:
            expect(not lines, f"a chat this run did not plan: {lines}")
            names[chat_id] = "empty"
    if want is RUN3:  # the first run that opens other/
        for chat_id, (_, lines) in load(os.path.join(fix, "other")).items():
            expect(not lines, f"other/ got messages: {lines}")
            names[chat_id] = "other"
    return names


def check_log(path, want, names):
    """Compares the log and returns the raw prompts by typed text."""
    procs = []
    raw = {}
    if os.path.isfile(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                obj = json.loads(line)
                if obj.get("fake") == "start":
                    procs.append([])
                else:
                    procs[-1].append(obj)
    expect(len(procs) == len(want), f"the fake started {len(procs)} times, expected {len(want)}")

    failed = {}  # (chat id, typed): time its last send failed
    for i, proc in enumerate(procs):
        got = []
        for m in proc:
            chat_id = m.get("chat_id")
            name = names.get(chat_id, f"unknown chat {chat_id}")
            kind = m.get("type")
            if kind == "new_chat":
                got.append(("new", name))
            elif kind == "resume_chat":
                got.append(("resume", name))
                expect(m["session_id"] == "sess-" + chat_id, f"chat {name} was resumed with {m['session_id']!r}")
            elif kind == "prompt":
                typed = m["text"].strip().split("\n")[-1]
                raw.setdefault(typed, []).append(m)
                if (chat_id, typed) in failed:
                    gap = m["t"] - failed[chat_id, typed]
                    expect(gap >= RETRY_GAP, f"{typed!r} was sent again {gap:.2f} s after it failed, without a click")
                    expect(m.get("context") == raw[typed][0].get("context"),
                           f"{typed!r} was sent again with another context: {m.get('context')}, "
                           f"first {raw[typed][0].get('context')}")
            elif m.get("fake") == "ended":
                got.append((name, m["typed"], m["how"]))
                if m["how"] != "result":
                    failed[chat_id, m["typed"]] = m["t"]
            elif kind == "interrupt":
                got.append(("interrupt", name))
        expected = want[i] if i < len(want) else []
        for n in range(max(len(got), len(expected))):
            g = got[n] if n < len(got) else None
            e = expected[n] if n < len(expected) else None
            if g != e:
                expect(False, f"sidecar process {i + 1}, event {n + 1}: got {g}, expected {e}\n    all: {got}")
                break
    return raw


def run1(fix):
    check_log(os.path.join(fix, "fake-run1.log"), LOG1, check_chats(fix, RUN1))


def run2(fix):
    raw = check_log(os.path.join(fix, "fake-run2.log"), LOG2, check_chats(fix, RUN2))

    # The page was turned between the crash and Retry, or the context check above
    # would prove nothing.
    pages = {typed: (raw[typed][0].get("context") or {}).get("page")
             for typed in ("PROCESS1 after restart", "EXIT1 after restart") if typed in raw}
    expect(len(pages) == 2 and len(set(pages.values())) == 2,
           f"the steps should turn the page after the first crash, pages were {pages}")

    # Continue in new chat takes the old chat's messages along, after two crashes
    # as for a chat that cannot resume.
    for typed, parts in {
        "OKAY continued": ["[assistant]\n" + streamed("OKAY"),
                           "[assistant, incomplete]\n" + streamed("PROCESS2"),
                           "[assistant, incomplete]\n" + streamed("EXIT1"), "EXIT1 after switch"],
        "OKAY gone continued": ["[assistant]\n" + streamed("OKAY"), "OKAY gone reply", "GONE now"],
    }.items():
        for m in raw.get(typed, []):
            for part in parts:
                expect(part in m["text"], f"the prompt {typed!r} lacks {part!r}:\n{m['text']}")


def run3(fix):
    check_log(os.path.join(fix, "fake-run3.log"), LOG3, check_chats(fix, RUN3))


def main():
    runs = {"run1": run1, "run2": run2, "run3": run3}
    if len(sys.argv) != 3 or sys.argv[1] not in runs:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    runs[sys.argv[1]](sys.argv[2])
    for problem in problems:
        print("m13.5-check: FAIL " + problem, file=sys.stderr)
    if problems:
        sys.exit(1)
    print(f"m13.5-check: {sys.argv[1]} ok")


if __name__ == "__main__":
    main()

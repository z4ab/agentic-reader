#!/usr/bin/env python3
"""Fake agent sidecar for tests/acceptance/m13.5.sh. Never contacts the network.

Speaks sidecar/PROTOCOL.md over stdin/stdout. Like the real sidecar, chat ids
are per process, opening another project closes every chat, a prompt to a chat
that is not open gets `unknown_chat`, and `error` kinds process and
session_missing close the chat.

The first word of a prompt's last line, <KIND><n>, picks how the prompt ends.
The first <n> times this line is sent in this chat it ends as below, later
times as OKAY. The count is kept in READER_FAKE_STATE, across processes. All
kinds but GONE first stream two text_delta, 0.2 s apart: "First piece of
<WORD>, " and "second piece of <WORD>.". Then:
  OKAY         `result` (cost 0.0010, 10 in, 5 out)
  PROCESS<n>   `error` kind process
  EXIT<n>      the process exits with status 3
  PROCEXIT<n>  `error` kind process, then the process exits with status 3: two
               events of one reply
  RESULT<n>    `error` kind result, the chat stays open
  INTERNAL<n>  `error` kind internal, the chat stays open
  DROP<n>      `error` kind result and the chat is closed, as when the CLI exits
               with an error result
  GONE         always `error` kind session_missing, with no text
  LOST<n>      as PROCESS<n>, later times as GONE

`result` carries the session the chat was resumed with, else "sess-<chat_id>".

READER_FAKE_LOG gets one JSON object per line, appended:
  {"fake": "start"}                             a process started
  <each line received, as received, plus "t", the time in seconds>
  {"fake": "ended", "chat_id", "typed", "how", "t"}   how: result, exit,
                              result-error for kind result, else the error's kind
"""

import json
import os
import re
import sys
import time

DELAY = 0.2
LOG = os.environ["READER_FAKE_LOG"]
STATE = os.environ["READER_FAKE_STATE"]

ERRORS = {
    "PROCESS": ("process", "the agent process failed (exit code 1)"),
    "PROCEXIT": ("process", "the agent process failed (exit code 1)"),
    "LOST": ("process", "the agent process failed (exit code 1)"),
    "RESULT": ("result", "reply ended with an error: max_turns"),
    "DROP": ("result", "reply ended with an error: api_error"),
    "INTERNAL": ("internal", "reply failed: RuntimeError"),
    "GONE": ("session_missing", "the saved session was not found"),
}
CLOSING = {"PROCESS", "PROCEXIT", "LOST", "DROP", "GONE"}


def log(obj):
    with open(LOG, "a", encoding="utf-8") as f:
        f.write(json.dumps(obj) + "\n")


def emit(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def ended(chat_id, typed, how):
    log({"fake": "ended", "chat_id": chat_id, "typed": typed, "how": how, "t": time.time()})


def send_error(chat_id, typed, kind, message):
    ended(chat_id, typed, "result-error" if kind == "result" else kind)
    emit({"type": "error", "chat_id": chat_id, "kind": kind, "message": message, "seq": None})


def times_sent(chat_id, typed):
    """How often `typed` was sent in this chat before, counting this one."""
    counts = {}
    if os.path.exists(STATE):
        with open(STATE, encoding="utf-8") as f:
            counts = json.load(f)
    key = f"{chat_id} {typed}"
    before = counts.get(key, 0)
    counts[key] = before + 1
    with open(STATE, "w", encoding="utf-8") as f:
        json.dump(counts, f)
    return before


def answer(chats, chat_id, typed):
    word = typed.split()[0]
    name, count = re.fullmatch(r"([A-Z]+)(\d*)", word).groups()
    if count and times_sent(chat_id, typed) >= int(count):
        name = "GONE" if name == "LOST" else "OKAY"

    if name != "GONE":
        for piece in (f"First piece of {word}, ", f"second piece of {word}."):
            time.sleep(DELAY)
            emit({"type": "text_delta", "chat_id": chat_id, "text": piece})
    time.sleep(DELAY)

    if name == "EXIT":
        ended(chat_id, typed, "exit")
        os._exit(3)
    if name == "OKAY":
        session = chats[chat_id] or "sess-" + chat_id
        chats[chat_id] = session
        ended(chat_id, typed, "result")
        emit({"type": "result", "chat_id": chat_id, "session_id": session,
              "usage": {"input_tokens": 10, "output_tokens": 5}, "cost_usd": 0.0010})
        return
    if name in CLOSING:
        del chats[chat_id]
    send_error(chat_id, typed, *ERRORS[name])
    if name == "PROCEXIT":
        time.sleep(DELAY)
        os._exit(3)


def main():
    project = None
    chats = {}  # chat_id: session id or None
    log({"fake": "start"})
    emit({"type": "ready", "version": "fake-m13.5"})
    for line in sys.stdin:
        msg = json.loads(line)
        log({**msg, "t": time.time()})
        kind = msg.get("type")
        chat_id = msg.get("chat_id")
        if kind == "open_project":
            if msg["path"] != project:
                chats.clear()
            project = msg["path"]
        elif kind in ("new_chat", "resume_chat"):
            if chat_id in chats:
                send_error(chat_id, None, "chat_exists", "chat is already open")
                continue
            chats[chat_id] = msg.get("session_id")
            emit({"type": "chat_started", "chat_id": chat_id, "session_id": chats[chat_id]})
        elif kind == "prompt":
            typed = msg["text"].strip().split("\n")[-1]
            if chat_id in chats:
                answer(chats, chat_id, typed)
            else:
                send_error(chat_id, typed, "unknown_chat", "chat is not open")


if __name__ == "__main__":
    main()

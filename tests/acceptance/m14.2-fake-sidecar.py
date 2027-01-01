#!/usr/bin/env python3
"""Fake agent sidecar for tests/acceptance/m14.2.sh. Never contacts the network.

Speaks sidecar/PROTOCOL.md over stdin/stdout. The first word of a prompt picks the
reply. The counts are the links that a correct app shows in the reply:

  LINKS    a list with every citation form of the task. 8 links: LINKS below.
  HOSTILE  a list of links that must do nothing, then one good `page:` link.
           len(HOSTILE) + 1 links.
  TOOLS    "Before the call, p. 4.", a Bash call with "p. 5", "After the call, p. 6.",
           then an error (kind internal) with "p. 7". 2 links.
  SLOW     two links and 45 lines at once, then "Line N." every 0.1 s until FIXTURE/finish
           exists (or 90 s passed), then "The end, p. 9." and `result`. 3 links.

LINKS and TOOLS wait for nothing. An `interrupt` ends SLOW with an error of kind
interrupted, which m14.2-gui.py reports: a click on a link must not cause one.

READER_FAKE_LOG gets one JSON object per line: each line received, as received, and
  {"fake": "delta", "n"}      SLOW wrote line n
  {"fake": "ended", "word", "how"}   how: result, or the error's kind
"""

import json
import os
import sys
import threading
import time

FINISH = "/tmp/agentic-reader-m14.2/finish"

LINKS = [
    "Background (p. 3).",                   # 0
    "Method, pp. 5-6.",                     # 1
    "Missing, p. 999.",                     # 2
    "Code: `p. 4` stays plain.",            # no link
    "Web: https://e.org/p.12",              # 3
    "By Claude: [the method](page:9).",     # 4
    "Web text: [p. 8](https://e.org/b).",   # 5
    "Last page, p. 520.",                   # 6
    "One too far, p. 521.",                 # 7
]

# Targets that citations::parseHref refuses, or pages that no PDF has.
HOSTILE = [
    "page:0",
    "page:-1",
    "page:",
    "page:abc",
    "page:3x",
    "page:03",
    "page:+3",
    "page:%33",
    "page://3",
    "PAGE:3",
    "page:3#5",
    "page:999999",
    "page:2147483651",                      # 2^31 + 3
    "page:4294967299",                      # 2^32 + 3
    "page:99999999999999999999999",
    "#3",
    "paper.pdf",
    "file:///tmp/agentic-reader-m14.2/proj/paper.pdf",
    "ftp://e.org/3",
    "javascript:alert(3)",
    "data:text/html,3",
    "ssh://e.org",
]

lock = threading.Lock()
interrupted = threading.Event()


def log(obj):
    with lock, open(os.environ["READER_FAKE_LOG"], "a", encoding="utf-8") as f:
        f.write((obj if isinstance(obj, str) else json.dumps(obj)) + "\n")


def emit(obj):
    with lock:
        sys.stdout.write(json.dumps(obj) + "\n")
        sys.stdout.flush()


def delta(chat, text):
    emit({"type": "text_delta", "chat_id": chat, "text": text})


def end(chat, word, error=None, message=""):
    if error:
        emit({"type": "error", "chat_id": chat, "kind": error, "message": message, "seq": None})
    else:
        emit({"type": "result", "chat_id": chat, "session_id": "sess-" + chat,
              "usage": {"input_tokens": 10, "output_tokens": 5}, "cost_usd": 0.0010})
    log({"fake": "ended", "word": word, "how": error or "result"})


def slow(chat):
    delta(chat, "Start with p. 3 and then p. 5 here.\n\n"
          + "".join(f"Old line {n}.\n\n" for n in range(1, 46)))
    n = 0
    stop = time.monotonic() + 90
    while not os.path.exists(FINISH) and time.monotonic() < stop:
        if interrupted.wait(0.1):
            end(chat, "SLOW", "interrupted", "the reply was interrupted")
            return
        n += 1
        delta(chat, f"Line {n}.\n\n")
        log({"fake": "delta", "n": n})
    delta(chat, "The end, p. 9.")
    end(chat, "SLOW")


def reply(chat, word):
    if word == "SLOW":
        interrupted.clear()
        threading.Thread(target=slow, args=(chat,), daemon=True).start()
    elif word == "TOOLS":
        delta(chat, "Before the call, p. 4.")
        emit({"type": "tool_use", "chat_id": chat, "name": "Bash",
              "input": {"command": "echo p. 5"}})
        delta(chat, "After the call, p. 6.")
        end(chat, word, "internal", "nothing on p. 7")
    elif word == "HOSTILE":
        delta(chat, "".join(f"- [target {i}]({t})\n" for i, t in enumerate(HOSTILE))
              + "- [good page 9](page:9)\n")
        end(chat, word)
    else:
        delta(chat, "".join(f"- {line}\n" for line in LINKS))
        end(chat, word)


def main():
    emit({"type": "ready", "version": "fake-m14.2"})
    for raw in sys.stdin:
        line = raw.strip()
        log(line)
        msg = json.loads(line)
        kind = msg.get("type")
        chat = msg.get("chat_id")
        if kind in ("new_chat", "resume_chat"):
            emit({"type": "chat_started", "chat_id": chat, "session_id": msg.get("session_id")})
        elif kind == "prompt":
            reply(chat, msg["text"].split()[0])
        elif kind == "interrupt":
            interrupted.set()


if __name__ == "__main__":
    main()

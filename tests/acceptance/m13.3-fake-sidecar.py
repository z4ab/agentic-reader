#!/usr/bin/env python3
"""Fake agent sidecar for tests/acceptance/m13.3.sh. Never contacts the network.

Speaks sidecar/PROTOCOL.md over stdin/stdout. Like the real sidecar, chat ids
are per process, opening another project closes every chat, a prompt to a chat
that is not open gets `unknown_chat`, and an `error` kind process or
session_missing closes the chat.

The first word of a prompt's last line picks the ending. Every word but
EARLYERR and BLANKERR first streams two text_delta, 0.2 s apart:
"First piece of <WORD>, " and "second piece of <WORD>.". Then:
  OKAY        `result` (cost 0.0010, 10 in, 5 out, session "sess-<chat_id>")
  RESULTERR   `error` kind result
  PROCESSERR  `error` kind process, the chat is closed
  MISSINGERR  `error` kind session_missing, the chat is closed (M13.5)
  PROCEXIT    `error` kind process, then the process exits with status 3: two
              events that both end the same reply
  EXIT        the process exits with status 3
  TOOLERR     a tool_use between the two text_delta, then `error` kind result
  RATEERR     `error` kind rate_limit
  AUTHERR     `error` kind auth
  STOPERR     waits for `interrupt`, then `error` kind interrupted
  STOPRESULT  waits for `interrupt`, then `result` as for OKAY
  HOLD        as STOPERR (the steps never press Stop)
  HANG        waits for `interrupt` and never answers it
  EARLYERR    no text_delta, `error` kind result
  BLANKERR    two text_delta of white space only, then `error` kind result

READER_FAKE_LOG gets one JSON object per line, appended:
  {"fake": "start"}                               a process started
  <each line received, as received>
  {"fake": "streamed", "chat_id", "word", "text"}   after the last text_delta
  {"fake": "ended", "chat_id", "word", "how"}     how: result, exit or the
                                                  error's kind
  {"fake": "eof"}                                 stdin closed
"""

import json
import os
import sys
import time

DELAY = 0.2
LOG = os.environ.get("READER_FAKE_LOG", "")

ERRORS = {
    "RESULTERR": ("result", "error_max_turns: the reply hit the turn limit"),
    "TOOLERR": ("result", "error_max_turns: the reply hit the turn limit"),
    "EARLYERR": ("result", "error_max_turns: the reply hit the turn limit"),
    "BLANKERR": ("result", "error_max_turns: the reply hit the turn limit"),
    "PROCESSERR": ("process", "the agent process failed"),
    "MISSINGERR": ("session_missing", "the saved session was not found"),
    "PROCEXIT": ("process", "the agent process failed"),
    "RATEERR": ("rate_limit", "the rate limit was reached"),
    "AUTHERR": ("auth", "the key is not valid"),
}
WAITING = {"STOPERR", "STOPRESULT", "HOLD", "HANG"}


def log(obj):
    if LOG:
        with open(LOG, "a", encoding="utf-8") as f:
            f.write((obj if isinstance(obj, str) else json.dumps(obj)) + "\n")


def emit(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def end_error(chat_id, word, kind, message):
    log({"fake": "ended", "chat_id": chat_id, "word": word, "how": kind})
    emit({"type": "error", "chat_id": chat_id, "kind": kind, "message": message, "seq": None})


def end_result(chat_id, word):
    log({"fake": "ended", "chat_id": chat_id, "word": word, "how": "result"})
    emit({"type": "result", "chat_id": chat_id, "session_id": "sess-" + chat_id,
          "usage": {"input_tokens": 10, "output_tokens": 5}, "cost_usd": 0.0010})


def end_exit(chat_id, word):
    log({"fake": "ended", "chat_id": chat_id, "word": word, "how": "exit"})
    time.sleep(DELAY)
    os._exit(3)


def stream(chat_id, word):
    if word == "EARLYERR":
        pieces = []
    elif word == "BLANKERR":
        pieces = [" ", "\n\n"]
    else:
        pieces = [f"First piece of {word}, ", f"second piece of {word}."]
    for i, piece in enumerate(pieces):
        time.sleep(DELAY)
        emit({"type": "text_delta", "chat_id": chat_id, "text": piece})
        if word == "TOOLERR" and i == 0:
            emit({"type": "tool_use", "chat_id": chat_id, "name": "Read",
                  "input": {"file_path": "paper.pdf"}})
    log({"fake": "streamed", "chat_id": chat_id, "word": word, "text": "".join(pieces)})
    time.sleep(DELAY)


def main():
    project = None
    chats = set()
    waiting = {}  # chat_id: word of the reply that waits for `interrupt`
    log({"fake": "start"})
    emit({"type": "ready", "version": "fake-m13.3"})
    for raw in sys.stdin:
        line = raw.strip()
        log(line)
        msg = json.loads(line)
        kind = msg.get("type")
        chat_id = msg.get("chat_id")
        if kind == "open_project":
            if msg.get("path") != project:
                chats.clear()
                waiting.clear()
            project = msg.get("path")
        elif kind in ("new_chat", "resume_chat"):
            chats.add(chat_id)
            emit({"type": "chat_started", "chat_id": chat_id, "session_id": msg.get("session_id")})
        elif kind == "prompt":
            word = msg["text"].strip().split("\n")[-1].split()[0]
            if chat_id not in chats:
                end_error(chat_id, word, "unknown_chat", "chat is not open")
                continue
            stream(chat_id, word)
            if word in WAITING:
                waiting[chat_id] = word
            elif word == "EXIT":
                end_exit(chat_id, word)
            elif word in ERRORS:
                error_kind, message = ERRORS[word]
                if error_kind in ("process", "session_missing"):
                    chats.discard(chat_id)
                end_error(chat_id, word, error_kind, message)
                if word == "PROCEXIT":
                    time.sleep(DELAY)
                    os._exit(3)
            else:
                end_result(chat_id, word)
        elif kind == "interrupt":
            word = waiting.get(chat_id)
            if word is None or word == "HANG":
                continue
            del waiting[chat_id]
            if word == "STOPRESULT":
                end_result(chat_id, word)
            else:
                end_error(chat_id, word, "interrupted", "the reply was interrupted")
    log({"fake": "eof"})


if __name__ == "__main__":
    main()

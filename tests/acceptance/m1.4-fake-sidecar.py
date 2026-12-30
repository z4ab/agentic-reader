#!/usr/bin/env python3
"""Fake agent sidecar for tests/acceptance/m1.4-switch.sh. Never contacts the network.

Speaks sidecar/PROTOCOL.md over stdin/stdout. Like the real sidecar, opening another
project closes every chat, a chat that is open gives `chat_exists` for new_chat and
resume_chat, and a prompt during a reply gives `busy`. Each prompt streams
"Part of <first word>. ". A prompt that starts with HOLD then never ends, not even
after `interrupt`. Any other ends with `result`.

READER_FAKE_LOG gets one JSON object per line: {"fake": "start"}, {"fake": "eof"}, each
message received, and {"fake": "error", "kind"} for each error sent.
"""

import json
import os
import sys


def log(obj):
    with open(os.environ["READER_FAKE_LOG"], "a", encoding="utf-8") as f:
        f.write(json.dumps(obj) + "\n")


def emit(obj):
    print(json.dumps(obj), flush=True)


def error(chat_id, kind, message):
    log({"fake": "error", "kind": kind})
    emit({"type": "error", "chat_id": chat_id, "kind": kind, "message": message, "seq": None})


def main():
    project = None
    chats = {}  # chat_id: whether a reply runs
    log({"fake": "start"})
    emit({"type": "ready", "version": "fake-m1.4"})
    for line in sys.stdin:
        msg = json.loads(line)
        log(msg)
        kind = msg["type"]
        chat_id = msg.get("chat_id")
        if kind == "open_project":
            if msg["path"] != project:
                chats.clear()
            project = msg["path"]
        elif kind in ("new_chat", "resume_chat"):
            if chat_id in chats:
                error(chat_id, "chat_exists", "chat is already open")
                continue
            chats[chat_id] = False
            emit({"type": "chat_started", "chat_id": chat_id, "session_id": msg.get("session_id")})
        elif kind == "prompt":
            if chat_id not in chats:
                error(chat_id, "unknown_chat", "chat is not open")
            elif chats[chat_id]:
                error(chat_id, "busy", "chat is busy")
            else:
                word = msg["text"].split()[0]
                emit({"type": "text_delta", "chat_id": chat_id, "text": f"Part of {word}. "})
                chats[chat_id] = word == "HOLD"
                if word != "HOLD":
                    emit({"type": "result", "chat_id": chat_id, "session_id": "sess-" + chat_id,
                          "usage": {"input_tokens": 10, "output_tokens": 5}, "cost_usd": 0.001})
    log({"fake": "eof"})


if __name__ == "__main__":
    main()

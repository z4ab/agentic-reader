#!/usr/bin/env python3
"""Fake agent sidecar for tests/acceptance/m13.1.sh. Never contacts the network.

Speaks sidecar/PROTOCOL.md over stdin/stdout. "pdftoppm" is the file
READER_FAKE_TOOL, which the steps create and remove. Like the real sidecar, this
one looks for it after each `open_project` and before each `prompt`, and sends
`pdf_tools` only when the answer changed. A new process starts from "available".
READER_FAKE_BUNDLED=1 makes it say `bundled`.

The first word of a prompt picks how it ends:
  OKAY     "Reply to <prompt>." and a `result`
  LONG     60 numbered lines, then a `result`
  AUTH     `error` kind auth
  EXIT     the process exits with status 3
  SLOWEXIT as EXIT, after 6 seconds
  FIXEXIT  the file is created, then the process exits with status 3. The next
           process finds it and sends no `pdf_tools`, so only the exit can hide
           the notice.

READER_FAKE_LOG gets one JSON list per line, appended: ["start"],
["pdf_tools", available] and ["prompt", text].
"""

import json
import os
import pathlib
import sys
import time

LOG = os.environ["READER_FAKE_LOG"]
BUNDLED = os.environ.get("READER_FAKE_BUNDLED") == "1"
TOOL = pathlib.Path(os.environ["READER_FAKE_TOOL"])


def log(*entry):
    with open(LOG, "a", encoding="utf-8") as f:
        f.write(json.dumps(entry) + "\n")


def emit(**message):
    print(json.dumps(message), flush=True)


def main():
    available = True
    log("start")
    emit(type="ready", version="fake-m13.1")
    for line in sys.stdin:
        msg = json.loads(line)
        kind, chat_id = msg["type"], msg.get("chat_id")
        if kind in ("open_project", "prompt") and TOOL.exists() != available:
            available = not available
            log("pdf_tools", available)
            emit(type="pdf_tools", available=available, bundled=BUNDLED)
        if kind in ("new_chat", "resume_chat"):
            emit(type="chat_started", chat_id=chat_id, session_id=msg.get("session_id"))
        if kind != "prompt":
            continue
        text = msg["text"].strip()
        log("prompt", text)
        word = text.split()[0]
        if word == "AUTH":
            emit(type="error", chat_id=chat_id, kind="auth", message="invalid x-api-key", seq=None)
        elif word in ("EXIT", "SLOWEXIT", "FIXEXIT"):
            if word == "FIXEXIT":
                TOOL.touch()
            if word == "SLOWEXIT":
                time.sleep(6)
            os._exit(3)
        else:
            reply = f"Reply to {text}."
            if word == "LONG":
                reply = "\n\n".join(f"Line {n} of 60." for n in range(1, 61))
            emit(type="text_delta", chat_id=chat_id, text=reply)
            emit(type="result", chat_id=chat_id, session_id="sess-" + chat_id,
                 usage={"input_tokens": 10, "output_tokens": 5}, cost_usd=0.0010)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Fake agent sidecar for tests/acceptance/m12.1.sh. Never contacts the network.

Speaks sidecar/PROTOCOL.md over stdin/stdout.

  start         waits READER_FAKE_READY_DELAY seconds (default 3), so a shot can
                catch the app before a restarted sidecar is ready, then writes
                `ready` (version "fake-m12.1").
  new_chat, resume_chat   `chat_started`.
  prompt        by the first of these words in the text:
    FIRST       `rate_limits` 5h 36% (resets in 2 h), 7d 18% (resets in 3 days)
    SECOND      `rate_limits` 5h 100% (resets in 5 h), 7d 97% (resets in 2 days)
    EXPIRE      `rate_limits` 5h 64% (resets in 20 s), 7d 98% (resets in 2 days)
    CRASH       the process exits with status 3.
    otherwise   no `rate_limits`.
                Then, unless it crashed, one text_delta "Reply to <word>." and
                `result`.
  anything else is ignored. Exits on stdin EOF.

Reset times are relative to the current time, so the run never goes stale. The
text each event must give is appended to READER_FAKE_LOG, when set, computed
here from the spec and not by the app:
    FIRST: Usage: 5h 36%, resets 6:00 PM · 7d 18%, resets Nov 14
EXPIRE appends a second line, "EXPIRE after the reset: ...", without the 5h part.
"""

import json
import os
import sys
import time

READY_DELAY = float(os.environ.get("READER_FAKE_READY_DELAY", "3"))
LOG = os.environ.get("READER_FAKE_LOG", "")
HOUR = 3600
DAY = 24 * HOUR

# word: ((5h utilization, seconds to reset), (7d utilization, seconds to reset))
EVENTS = {
    "FIRST": ((0.36, 2 * HOUR), (0.18, 3 * DAY)),
    "SECOND": ((1.0, 5 * HOUR), (0.97, 2 * DAY)),
    "EXPIRE": ((0.64, 20), (0.98, 2 * DAY)),
}


def note(text):
    if LOG:
        with open(LOG, "a", encoding="utf-8") as f:
            f.write(text + "\n")


def emit(obj):
    sys.stdout.write(json.dumps(obj, separators=(",", ":")) + "\n")
    sys.stdout.flush()


def expected_part(label, utilization, resets_at, now):
    local = time.localtime(resets_at)
    if resets_at - now < DAY:
        hour = local.tm_hour % 12 or 12
        when = f"{hour}:{local.tm_min:02d} {'AM' if local.tm_hour < 12 else 'PM'}"
    else:
        when = f"{time.strftime('%b', local)} {local.tm_mday}"
    return f"{label} {round(utilization * 100)}%, resets {when}"


def send_rate_limits(word):
    now = int(time.time())
    (five, five_in), (seven, seven_in) = EVENTS[word]
    emit({
        "type": "rate_limits",
        "five_hour": {"utilization": five, "resets_at": now + five_in},
        "seven_day": {"utilization": seven, "resets_at": now + seven_in},
    })
    five_text = expected_part("5h", five, now + five_in, now)
    seven_text = expected_part("7d", seven, now + seven_in, now)
    note(f"{word}: Usage: {five_text} \u00b7 {seven_text}")
    if word == "EXPIRE":
        note(f"{word} after the reset: Usage: {seven_text}")


def main():
    time.sleep(READY_DELAY)
    emit({"type": "ready", "version": "fake-m12.1"})
    for line in sys.stdin:
        msg = json.loads(line)
        kind = msg.get("type")
        chat_id = msg.get("chat_id")
        if kind in ("new_chat", "resume_chat"):
            emit({"type": "chat_started", "chat_id": chat_id, "session_id": msg.get("session_id")})
        elif kind == "prompt":
            words = [w for w in msg["text"].split() if w in EVENTS or w == "CRASH"]
            word = words[0] if words else "you"
            if word == "CRASH":
                os._exit(3)
            if word in EVENTS:
                send_rate_limits(word)
            emit({"type": "text_delta", "chat_id": chat_id, "text": f"Reply to {word}."})
            emit({
                "type": "result",
                "chat_id": chat_id,
                "session_id": f"fake-session-{chat_id}",
                "usage": {"input_tokens": 100, "output_tokens": 40},
                "cost_usd": 0.001,
            })


if __name__ == "__main__":
    main()

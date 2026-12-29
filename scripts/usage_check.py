#!/usr/bin/env python3
"""Live check of how much Claude usage a short chat costs.

Runs the sidecar through scripts/clean-env.sh, as live_smoke.py does, and asks
three questions about the same page of the project's first PDF in one chat.
Prints one line per reply, then the reply's text:

    reply 1: input=12 cache_write=3400 cache_read=13500 output=210 cost=$0.0123 tools=Glob,Read

Counts cover every request of the reply. Exits 0 after three replies, 1 when a
reply fails, and 2 for wrong arguments. --sidecar CMD runs another sidecar, so
an old and a new one can be compared. --page picks the page.

clean-env.sh strips CLAUDE_CODE_PROMPT_CACHE_TTL, FORCE_PROMPT_CACHING_5M and
DISABLE_PROMPT_CACHING, so this always measures the 1-hour cache setting.

usage: scripts/usage_check.py PROJECT [--sidecar CMD] [--page N] [--timeout SECONDS]
"""

import argparse
import json
import queue
import shlex
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path
from typing import IO, Any

REPO = Path(__file__).resolve().parent.parent
CLEAN_ENV = REPO / "scripts" / "clean-env.sh"
SIDECAR = REPO / "sidecar" / ".venv" / "bin" / "reader-sidecar"
QUESTIONS = [
    "What is on this page? Answer in one sentence and cite the page.",
    "How many lines of text does this page have? Answer in one sentence and cite the page.",
    "What does the last line of this page say? Answer in one sentence and cite the page.",
]
# Seconds the sidecar gets to exit after its stdin closes. It needs about 5 to
# stop a busy CLI. Killed before that, it leaves the CLI running.
EXIT_WAIT = 30
FAILED_EXIT_WAIT = 10
COUNTS = {
    "input": "input_tokens",
    "cache_write": "cache_creation_input_tokens",
    "cache_read": "cache_read_input_tokens",
    "output": "output_tokens",
}


class CheckError(Exception):
    """The sidecar did not finish a reply."""


def pump(stream: IO[bytes], lines: "queue.Queue[bytes]") -> None:
    for line in stream:
        lines.put(line)
    lines.put(b"")


def send(stream: IO[bytes], **message: Any) -> None:
    try:
        stream.write(json.dumps(message).encode() + b"\n")
        stream.flush()
    except BrokenPipeError:
        raise CheckError("the sidecar stopped") from None


def read_reply(lines: "queue.Queue[bytes]", chat_id: str, timeout: float) -> tuple[dict[str, Any], list[str], str]:
    """Wait for the end of a reply. Returns its result message, tools and text."""
    tools: list[str] = []
    text: list[str] = []
    deadline = time.monotonic() + timeout
    while True:
        try:
            line = lines.get(timeout=max(deadline - time.monotonic(), 0))
        except queue.Empty:
            raise CheckError("timed out") from None
        if not line:
            raise CheckError("the sidecar stopped")
        try:
            message = json.loads(line)
        except ValueError:
            message = None
        if not isinstance(message, dict) or message.get("type") is None:
            raise CheckError(f"not a protocol message: {line[:200]!r}")
        if message.get("chat_id") not in (chat_id, None):
            continue
        match message["type"]:
            case "tool_use":
                tools.append(message["name"])
            case "text_delta":
                text.append(message["text"])
            case "error":
                raise CheckError(f"{message['kind']}: {message['message']}")
            case "result":
                return message, tools, "".join(text)


def ask_all(stdin: IO[bytes], lines: "queue.Queue[bytes]", project: Path, context: dict[str, Any], timeout: float) -> None:
    chat_id = str(uuid.uuid4())
    send(stdin, type="open_project", path=str(project), seq=1)
    send(stdin, type="new_chat", chat_id=chat_id, seq=2)
    total = 0.0
    for number, question in enumerate(QUESTIONS, 1):
        send(stdin, type="prompt", chat_id=chat_id, text=question, context=context, seq=number + 2)
        result, tools, text = read_reply(lines, chat_id, timeout)
        usage = result.get("usage") or {}
        counts = " ".join(f"{name}={usage.get(key) or 0}" for name, key in COUNTS.items())
        # cost_usd is a running total for the chat's CLI process.
        cost, total = (result.get("cost_usd") or total) - total, result.get("cost_usd") or total
        print(f"reply {number}: {counts} cost=${cost:.4f} tools={','.join(tools) or '-'}")
        print(f"# {text!r}", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser(description="Show the Claude usage of three questions about one page.")
    parser.add_argument("project", type=Path, help="project folder")
    parser.add_argument(
        "--sidecar", default=shlex.quote(str(SIDECAR)), metavar="CMD", help="sidecar command (default: the venv's)"
    )
    parser.add_argument("--page", type=int, default=1, help="page to ask about (default: 1)")
    parser.add_argument("--timeout", type=float, default=300.0, help="seconds to wait for each reply")
    args = parser.parse_args()
    try:
        command = shlex.split(args.sidecar)
    except ValueError as e:
        parser.error(f"--sidecar: {e}")
    if not command:
        parser.error("--sidecar is empty")
    project = args.project.resolve()
    pdf = min(project.glob("*.pdf"), default=None)
    if pdf is None:
        parser.error(f"no PDF in {project}")

    proc = subprocess.Popen([str(CLEAN_ENV), *command], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    lines: queue.Queue[bytes] = queue.Queue()
    threading.Thread(target=pump, args=(proc.stdout, lines), daemon=True).start()
    exit_wait = FAILED_EXIT_WAIT
    try:
        ask_all(proc.stdin, lines, project, {"file": pdf.name, "page": args.page}, args.timeout)
        exit_wait = EXIT_WAIT
    except CheckError as e:
        print(f"# {e}", file=sys.stderr)
        return 1
    finally:
        try:
            proc.stdin.close()
        except BrokenPipeError:
            pass
        try:
            proc.wait(timeout=exit_wait)
        except subprocess.TimeoutExpired:
            proc.kill()
    return 0


if __name__ == "__main__":
    sys.exit(main())

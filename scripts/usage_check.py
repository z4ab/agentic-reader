#!/usr/bin/env python3
"""Live check of how much Claude usage a short chat costs.

Runs the sidecar through scripts/clean-env.sh, as live_smoke.py does, and asks
three questions about the same page of the project's first PDF in one chat.
Prints one line per reply, then the reply's text:

    reply 1: input=12 cache_write=3400 cache_read=13500 output=210 cost=$0.0123 tools=Glob,Read reads=7

Counts cover every request of the reply. `reads` lists the pages of each Read of
that PDF, `all` for a Read without pages. --sidecar CMD runs another sidecar, so
an old and a new one can be compared. --page picks the page.

--check NAME judges the replies and prints `check NAME: PASS` or `FAIL` with the
reason. It can be given more than once. Each check is one new chat:

    reuse      3 prompts  three questions about the page read it once
    selection  1 prompt   a question about a selection reads nothing
    next-page  1 prompt   a question about the next page reads and cites it
    all        5 prompts  all of the above

next-page needs a page after --page. Bash counts as reading too, because it can
run pdftotext. A tool that asks for permission is denied.

Exits 0 when every reply ended and every check passed, 1 when a reply or a check
failed, and 2 for wrong arguments.

clean-env.sh strips CLAUDE_CODE_PROMPT_CACHE_TTL, FORCE_PROMPT_CACHING_5M and
DISABLE_PROMPT_CACHING, so this always measures the 1-hour cache setting.

usage: scripts/usage_check.py PROJECT [--sidecar CMD] [--page N] [--check NAME]...
                              [--timeout SECONDS]
"""

import argparse
import json
import queue
import re
import shlex
import subprocess
import sys
import threading
import time
import uuid
from dataclasses import dataclass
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
SELECTION = "Water boils at a lower temperature on a high mountain, because the air pressure is lower there."
SELECTION_QUESTION = "Say this in simpler words, in one sentence."
NEXT_PAGE_QUESTION = "What does the first line of the next page say? Answer in one sentence and cite the page."
CHECKS = ["reuse", "selection", "next-page"]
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


@dataclass
class Reply:
    result: dict[str, Any]
    tools: list[tuple[str, dict[str, Any]]]
    text: str

    def reads(self, pdf: Path) -> list[str]:
        """The `pages` of each Read of `pdf`, "all" for a Read without pages."""
        return [
            str(tool_input.get("pages") or "all").replace(" ", "")
            for name, tool_input in self.tools
            if name == "Read" and (pdf.parent / str(tool_input.get("file_path"))).resolve() == pdf
        ]

    def used(self, name: str) -> bool:
        return any(tool == name for tool, _ in self.tools)


def covers(pages: str, page: int) -> bool:
    """Whether a Read of `pages`, such as "7", "7-9" or "all", includes `page`."""
    for part in pages.split(","):
        match = re.fullmatch(r"(\d+)(-(\d*))?", part)
        if match is None:
            return True  # "all", or a form not known here
        first = int(match[1])
        last = first if match[2] is None else int(match[3] or page)
        if first <= page <= last:
            return True
    return False


def judge(check: str, replies: list[Reply], pdf: Path, page: int) -> str | None:
    """Why the check failed, or None when it passed."""
    reads = [pages for reply in replies for pages in reply.reads(pdf)]
    if check == "next-page":
        if not any(covers(pages, page + 1) for pages in reads):
            return f"p. {page + 1} was not read"
        if not re.search(rf"\bp\.\s*{page + 1}\b", replies[0].text):
            return f"the answer does not cite p. {page + 1}"
        return None
    if any(reply.used("Bash") for reply in replies):
        return "Bash was used"
    if check == "selection":
        return "Read was used" if any(reply.used("Read") for reply in replies) else None
    count = sum(covers(pages, page) for pages in reads)
    return None if count == 1 else f"p. {page} was read {count} times, not once"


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


def read_reply(stdin: IO[bytes], lines: "queue.Queue[bytes]", chat_id: str, timeout: float) -> Reply:
    """Wait for the end of a reply."""
    tools: list[tuple[str, dict[str, Any]]] = []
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
                tools.append((message["name"], message.get("input") or {}))
            case "text_delta":
                text.append(message["text"])
            case "permission_request":
                send(stdin, type="permission_reply", req_id=message["req_id"], allow=False)
            case "error":
                raise CheckError(f"{message['kind']}: {message['message']}")
            case "result":
                return Reply(message, tools, "".join(text))


class Session:
    """One running sidecar with the project open."""

    def __init__(self, stdin: IO[bytes], lines: "queue.Queue[bytes]", pdf: Path, timeout: float) -> None:
        self.stdin, self.lines, self.pdf, self.timeout = stdin, lines, pdf, timeout
        self.seq = 0
        self.count = 0
        self.send(type="open_project", path=str(pdf.parent))

    def send(self, **message: Any) -> None:
        self.seq += 1
        send(self.stdin, **message, seq=self.seq)

    def ask(self, questions: list[str], context: dict[str, Any]) -> list[Reply]:
        """Ask the questions in a new chat and print each reply."""
        chat_id = str(uuid.uuid4())
        self.send(type="new_chat", chat_id=chat_id)
        replies = []
        for question in questions:
            self.send(type="prompt", chat_id=chat_id, text=question, context=context)
            replies.append(read_reply(self.stdin, self.lines, chat_id, self.timeout))
            self.count += 1
            self.show(replies[-1])
        return replies

    def show(self, reply: Reply) -> None:
        usage = reply.result.get("usage") or {}
        counts = " ".join(f"{name}={usage.get(key) or 0}" for name, key in COUNTS.items())
        cost = reply.result.get("cost_usd") or 0.0
        tools = ",".join(name for name, _ in reply.tools) or "-"
        reads = ";".join(reply.reads(self.pdf)) or "-"
        print(f"reply {self.count}: {counts} cost=${cost:.4f} tools={tools} reads={reads}")
        print(f"# {reply.text!r}", flush=True)


def run_checks(session: Session, checks: list[str], page: int) -> bool:
    """Run each check in its own chat. Returns whether all passed."""
    context = {"file": session.pdf.name, "page": page}
    passed = True
    for check in checks:
        match check:
            case "reuse":
                replies = session.ask(QUESTIONS, context)
            case "selection":
                replies = session.ask([SELECTION_QUESTION], {**context, "selection": SELECTION})
            case "next-page":
                replies = session.ask([NEXT_PAGE_QUESTION], context)
        reason = judge(check, replies, session.pdf, page)
        print(f"check {check}: " + ("PASS" if reason is None else f"FAIL, {reason}"), flush=True)
        passed = passed and reason is None
    return passed


def main() -> int:
    parser = argparse.ArgumentParser(description="Show the Claude usage of three questions about one page.")
    parser.add_argument("project", type=Path, help="project folder")
    parser.add_argument(
        "--sidecar", default=shlex.quote(str(SIDECAR)), metavar="CMD", help="sidecar command (default: the venv's)"
    )
    parser.add_argument("--page", type=int, default=1, help="page to ask about (default: 1)")
    parser.add_argument(
        "--check", action="append", choices=[*CHECKS, "all"], help="judge the replies; can be repeated"
    )
    parser.add_argument("--timeout", type=float, default=300.0, help="seconds to wait for each reply")
    args = parser.parse_args()
    try:
        command = shlex.split(args.sidecar)
    except ValueError as e:
        parser.error(f"--sidecar: {e}")
    if not command:
        parser.error("--sidecar is empty")
    wanted = args.check or []
    checks = [check for check in CHECKS if check in wanted or "all" in wanted]
    project = args.project.resolve()
    pdf = min(project.glob("*.pdf"), default=None)
    if pdf is None:
        parser.error(f"no PDF in {project}")

    proc = subprocess.Popen([str(CLEAN_ENV), *command], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    lines: queue.Queue[bytes] = queue.Queue()
    threading.Thread(target=pump, args=(proc.stdout, lines), daemon=True).start()
    exit_wait = FAILED_EXIT_WAIT
    try:
        session = Session(proc.stdin, lines, pdf.resolve(), args.timeout)
        if checks:
            passed = run_checks(session, checks, args.page)
        else:
            session.ask(QUESTIONS, {"file": pdf.name, "page": args.page})
            passed = True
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
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())

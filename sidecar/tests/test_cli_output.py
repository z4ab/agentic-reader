"""Spec tests for CLI output that is long or broken (M15.1, items 11 and 12).

The CLI's output holds page images and text. The SDK quotes a line it cannot
use, in its own log lines and in the text of its exceptions. All tests here run
the real sidecar process with the real SDK. The first part gives it a stand-in
CLI, the second the bundled CLI with a stub API, a scratch HOME and a made-up
key (see test_project_isolation.py).

Interfaces chosen where the spec is silent:

1. A line that is broken or longer than 32 MiB is an error of kind `process`,
   so `error_kind(CLIJSONDecodeError)` is `process` (test_errors.py). The chat
   is closed, and the app opens it again with `resume_chat`. After an interrupt
   the kind is `interrupted`, the chat stays open, and its next prompt starts
   the new CLI, as for other crashes.
2. The limit is 32 * 1024 * 1024 characters without the line break. A line of
   exactly that length is read.
3. The type of the exception is in the log by its class name, with a file name
   and a line number.
4. "CLI output that the SDK quotes" also covers the `type` of an unknown message
   and the text of an error result, which ResultError repeats.
5. When the CLI ends with code 0 in the middle of a line, the SDK drops the
   piece and raises nothing. Only the log and the error message are tested.

The stand-in is chosen by replacing `chats.bundled_cli_path`.
"""

import base64
import json
import os
import re
import shlex
import subprocess
import sys
import threading
import time
from collections.abc import Iterator
from pathlib import Path
from typing import Any

import pytest

import reader_sidecar
from test_chats import SESSION
from test_image_prompt import assert_no_image_data, make_png, user_blocks
from test_project_isolation import WINDOWS, Stub, cli_environment, needs_cli

pytestmark = pytest.mark.skipif(WINDOWS, reason="the stand-in is a shell script")

LIMIT = 32 * 1024 * 1024
REFUSED = "00000000-0000-4000-8000-000000000000"
MODES = ["broken", "not JSON", "unknown type", "cut, code 0", "cut, code 1", "refused"]
# Base64 of a part of an image for each mode. No two have a piece in common, as
# they would with the PNG header, so a test finds only what its own mode left.
IMAGES = {mode: base64.b64encode(make_png(20, 20 + i)[48:]).decode() for i, mode in enumerate(MODES)}

STAND_IN = r'''
import base64, json, os, pathlib, sys

here = pathlib.Path(__file__).parent
with open(here / "starts", "a") as file:
    file.write(json.dumps({"pid": os.getpid(), "argv": sys.argv[1:]}) + "\n")

def write(text):
    sys.stdout.write(text)
    sys.stdout.flush()

def send(**message):
    write(json.dumps(message) + "\n")

def result(**more):
    send(type="result", subtype="success", duration_ms=1, duration_api_ms=1, is_error=False, num_turns=1,
         session_id=SESSION, total_cost_usd=0.0, usage={}, **more)

def image(mode):
    return (here / mode).read_text()

def broken(mode):
    write('{"image":"' + image(mode) + '" oops}\n')

SESSION = "b2d4e6f8-1a3c-4e5f-8a9b-0c1d2e3f4a5b"
REFUSED = "00000000-0000-4000-8000-000000000000"
for line in sys.stdin:
    message = json.loads(line)
    if message["type"] == "control_request":
        kind = message["request"]["subtype"]
        if any(REFUSED in argument for argument in sys.argv):
            text = image("refused")
            send(type="result", subtype="error_during_execution", duration_ms=1, duration_api_ms=1, is_error=True,
                 num_turns=0, session_id=SESSION, total_cost_usd=0.0, usage={}, result=text, errors=[text])
            sys.exit(1)
        send(type="control_response", response={
            "subtype": "success", "request_id": message["request_id"],
            "response": {"text": "Total cost:            $0.0000"} if kind == "get_session_cost" else {}})
        if kind == "interrupt":
            broken("broken")
        continue
    if message["type"] != "user":
        continue
    mode = message["message"]["content"]
    send(type="stream_event", uuid="u", session_id=SESSION, parent_tool_use_id=None,
         event={"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": "Hello."}})
    if mode == "broken":
        broken(mode)
    elif mode == "wait":
        pass
    elif mode == "not UTF-8":
        sys.stdout.buffer.write(b'{"type":"user\xff"}\n')
        sys.stdout.flush()
    elif mode.startswith("cut"):
        write('{"image":"' + image(mode))
        sys.exit(int(mode[-1]))
    elif mode.startswith("length "):
        start = '{"type":"user","session_id":"' + SESSION + '","message":{"role":"user","content":[{"type":"tool_result",'
        start += '"tool_use_id":"toolu_1","content":"' + image("broken")
        end = '"}]}}'
        write(start + "A" * (int(mode.split()[1]) - len(start) - len(end)) + end + "\n")
        result()
    else:
        if mode == "not JSON":
            write(image(mode) + "\n")
        elif mode == "unknown type":
            send(type=image(mode), session_id=SESSION)
        result()
'''


class Process:
    """The real sidecar process, on the bundled CLI or on `cli`. Use as a context manager.

    Leaving the block closes stdin and checks that the process ends with 0.
    A request for permission is allowed.
    """

    def __init__(self, tmp: Path, cli: Path | None = None, level: str | None = "DEBUG") -> None:
        env = {name: value for name, value in os.environ.items() if name != "READER_SIDECAR_LOG"}
        env |= {
            "PYTHONPATH": str(Path(reader_sidecar.__file__).resolve().parents[1]),
            "TMPDIR": str(tmp),
            "CLAUDE_AGENT_SDK_SKIP_VERSION_CHECK": "1",
        }
        if level is not None:
            env["READER_SIDECAR_LOG"] = level
        code = "import pathlib, sys; from reader_sidecar import chats, main; "
        if cli is not None:
            code += f"chats.bundled_cli_path = lambda: pathlib.Path({str(cli)!r}); "
        self.log_path = tmp / f"log-{level}"
        self.out: list[dict[str, Any]] = []
        self.seq = 0
        with open(self.log_path, "wb") as log:
            self.process = subprocess.Popen(
                [sys.executable, "-c", code + "sys.exit(main.run())"],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=log,
                env=env,
            )
        self.killer = threading.Timer(30, self.process.kill)

    def __enter__(self) -> "Process":
        self.killer.start()
        return self

    def __exit__(self, exc_type: Any, *rest: Any) -> None:
        try:
            self.process.stdin.close()
            code = self.process.wait(20)
        finally:
            self.killer.cancel()
            self.process.kill()
            self.process.wait()
            self.process.stdout.close()
        if exc_type is None:
            assert code == 0, self.log()

    def log(self) -> str:
        return self.log_path.read_text(encoding="utf-8")

    def send(self, **message: Any) -> None:
        self.process.stdin.write(json.dumps(message).encode() + b"\n")
        self.process.stdin.flush()

    def wait_for(self, *kinds: str) -> dict[str, Any]:
        for line in self.process.stdout:
            message = json.loads(line)
            self.out.append(message)
            if message["type"] == "permission_request":
                self.send(type="permission_reply", req_id=message["req_id"], allow=True)
            if message["type"] in kinds:
                return message
        raise AssertionError(f"the sidecar ended before {kinds}:\n{self.log()[-2000:]}")

    def open(self, project: Path) -> None:
        self.send(type="open_project", path=str(project))

    def start_chat(self, chat_id: str, session: str | None = None) -> None:
        kind = {"type": "new_chat"} if session is None else {"type": "resume_chat", "session_id": session}
        self.send(chat_id=chat_id, **kind)
        started = self.wait_for("chat_started", "error")
        assert started["type"] == "chat_started", started

    def prompt(self, chat_id: str, text: str, image: str | None = None) -> None:
        self.seq += 1
        self.send(type="prompt", chat_id=chat_id, text=text, image=image, seq=self.seq)

    def ask(self, chat_id: str, text: str, image: str | None = None) -> str:
        """Send a prompt. Returns "ok", or the kind of its error."""
        self.prompt(chat_id, text, image)
        end = self.wait_for("result", "error")
        assert end["chat_id"] == chat_id, end
        if end["type"] == "result":
            return "ok"
        assert end["seq"] == self.seq and len(end["message"]) < 200, end
        return end["kind"]


# The stand-in


@pytest.fixture(scope="module")
def stand_in(tmp_path_factory) -> Path:
    folder = tmp_path_factory.mktemp("stand-in")
    (folder / "project").mkdir()
    (folder / "cli.py").write_text(STAND_IN)
    for mode, image in IMAGES.items():
        (folder / mode).write_text(image)
    cli = folder / "claude"
    cli.write_text(f'#!/bin/sh\nexec {shlex.join([sys.executable, str(folder / "cli.py")])} "$@"\n')
    cli.chmod(0o755)
    return cli


def starts(cli: Path) -> list[dict[str, Any]]:
    path = cli.parent / "starts"
    return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []


def assert_resumes(start: dict[str, Any], session: str) -> None:
    assert f"--resume={session}" in start["argv"] or start["argv"][start["argv"].index("--resume") + 1] == session


def assert_ends(pid: int) -> None:
    end = time.monotonic() + 10
    while time.monotonic() < end:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return
        time.sleep(0.05)
    pytest.fail("the old CLI still runs")


@pytest.fixture(scope="module", params=["DEBUG", None], ids=["debug", "default"])
def run(request, stand_in, tmp_path_factory) -> tuple[dict[str, str], str, str]:
    """One chat per mode in one sidecar: how each reply ended, the log and the messages."""
    ended = {}
    with Process(tmp_path_factory.mktemp("log"), stand_in, request.param) as sidecar:
        sidecar.open(stand_in.parent / "project")
        for mode in MODES:
            sidecar.start_chat(mode, REFUSED if mode == "refused" else None)
            ended[mode] = sidecar.ask(mode, mode)
    log = sidecar.log()
    assert (" DEBUG " in log) == (request.param == "DEBUG")
    return ended, log, json.dumps(sidecar.out)


@pytest.mark.parametrize("mode", MODES)
def test_neither_the_log_nor_a_message_quotes_the_cli(run, mode):
    ended, log, out = run
    assert (ended[mode] == "ok") == (mode in ("not JSON", "unknown type"))
    assert_no_pieces(log + out, IMAGES[mode])


def assert_no_pieces(text: str, image: str) -> None:
    """Names the lines, so that a failure shows who quoted the image."""
    parts = {image[i : i + 16] for i in range(0, min(len(image), 400) - 15, 16)}
    found = [line[:120] for line in text.splitlines() if any(part in line for part in parts)]
    assert found == []


@pytest.mark.parametrize("name", ["CLIJSONDecodeError", "ProcessError", "ResultError"])
def test_the_log_still_names_the_error_and_its_place(run, name):
    _, log, _ = run
    at = [match.start() for match in re.finditer(rf"\b{name}\b", log)]
    assert at, f"no {name} in the log"
    place = re.compile(r'\w\.py(", line |:)\d+')
    assert any(place.search(log[max(0, i - 4000) : i + 4000]) for i in at)


@pytest.mark.parametrize(
    ("text", "error"),
    [
        pytest.param("broken", "CLIJSONDecodeError", id="broken"),
        pytest.param(f"length {LIMIT + 1}", "CLIJSONDecodeError", id="too long"),
        pytest.param("not UTF-8", "UnicodeDecodeError", id="not UTF-8"),
    ],
)
def test_a_bad_line_is_a_crash_and_the_next_cli_resumes_the_session(stand_in, tmp_path, text, error):
    before = len(starts(stand_in))
    with Process(tmp_path, stand_in) as sidecar:
        sidecar.open(stand_in.parent / "project")
        sidecar.start_chat("c1")
        assert sidecar.ask("c1", "First.") == "ok"
        assert sidecar.ask("c1", text) == "process"
        # The app opens the chat again and offers Retry.
        sidecar.start_chat("c1", SESSION)
        assert sidecar.ask("c1", "Again.") == "ok"
        first, second = starts(stand_in)[before:]
        assert_resumes(second, SESSION)
        assert_ends(first["pid"])
    assert error in sidecar.log()
    assert_no_pieces(sidecar.log(), IMAGES["broken"])


def test_a_bad_line_after_an_interrupt_does_not_block_the_chat(stand_in, tmp_path):
    before = len(starts(stand_in))
    with Process(tmp_path, stand_in) as sidecar:
        sidecar.open(stand_in.parent / "project")
        sidecar.start_chat("c1")
        sidecar.prompt("c1", "wait")
        sidecar.wait_for("text_delta")
        sidecar.send(type="interrupt", chat_id="c1")
        assert sidecar.wait_for("result", "error").get("kind") == "interrupted"
        assert sidecar.ask("c1", "Again.") == "ok"
        [first, second] = starts(stand_in)[before:]
        assert_resumes(second, SESSION)
        assert_ends(first["pid"])
    assert_no_pieces(sidecar.log(), IMAGES["broken"])


def test_a_line_of_exactly_the_limit_is_read(stand_in, tmp_path):
    before = len(starts(stand_in))
    with Process(tmp_path, stand_in) as sidecar:
        sidecar.open(stand_in.parent / "project")
        sidecar.start_chat("c1")
        assert sidecar.ask("c1", f"length {LIMIT}") == "ok"
        assert sidecar.ask("c1", "Again.") == "ok"
    assert len(starts(stand_in)) == before + 1


# The bundled CLI


NOISE = make_png(1200, 1000)  # 4.8 million characters of base64


class ReadingStub(Stub):
    """The model reads one file when asked to, then answers with text.

    READ-COPY is the CLI's own copy of the prompt's image, whose path the CLI
    puts in the message. READ-FILE is `file`.
    """

    def __init__(self, file: Path) -> None:
        super().__init__()
        self.file = file
        self.read: list[str] = []

    def answer(self, request: dict[str, Any]) -> list[dict[str, Any]]:
        text = "\n".join(block.get("text", "") for block in user_blocks(request) if block["type"] == "text")
        self.calls = []
        if request.get("tools"):
            if "READ-COPY" in text:
                [path] = re.findall(r"\[Image: source: ([^\]]+)\]", text)
                self.calls = [("Read", {"file_path": path})]
            elif "READ-FILE" in text:
                self.calls = [("Read", {"file_path": str(self.file)})]
        self.read += [call[1]["file_path"] for call in self.calls]
        return super().answer({"tools": request.get("tools"), "messages": []})


@pytest.fixture
def reading(tmp_path) -> Iterator[tuple[Process, ReadingStub]]:
    project, home = tmp_path / "project", tmp_path / "home"
    project.mkdir()
    home.mkdir()
    api, proxy = ReadingStub(project / "figure.png"), Stub()
    try:
        with cli_environment(home, api, proxy), Process(tmp_path) as sidecar:
            sidecar.open(project)
            sidecar.start_chat("c1")
            yield sidecar, api
    finally:
        api.close()
        proxy.close()
    assert proxy.connections == 0


def assert_read(api: ReadingStub, path: Path) -> None:
    """The model got the image of `path` as the result of its call."""
    assert api.read == [str(path)]
    results = [
        block
        for request in api.requests
        for message in request["messages"]
        for block in message["content"]
        if isinstance(block, dict) and block["type"] == "tool_result"
    ]
    assert results and not any(block.get("is_error") for block in results)
    assert '"type": "image"' in json.dumps(results[0]["content"])


@needs_cli
def test_claude_reads_the_copy_of_the_prompt_image(reading):
    sidecar, api = reading
    image = base64.b64encode(NOISE).decode()
    assert sidecar.ask("c1", "READ-COPY", image) == "ok"
    [path] = api.read
    assert Path(path).read_bytes()[:8] == NOISE[:8]
    assert_read(api, Path(path))
    assert sidecar.ask("c1", "Second question.") == "ok"
    assert "Second question." in json.dumps(user_blocks(api.requests[-1]))
    assert_no_image_data(sidecar.log(), image, NOISE)


@needs_cli
@pytest.mark.parametrize("size", [(1500, 1100), (1200, 1000)], ids=["1500x1100", "1200x1000"])
def test_claude_reads_a_large_image_of_the_project(reading, size):
    sidecar, api = reading
    png = make_png(*size)
    assert len(png) > 2 * 1024 * 1024
    api.file.write_bytes(png)
    assert sidecar.ask("c1", "READ-FILE") == "ok"
    assert_read(api, api.file)
    assert sidecar.ask("c1", "Second question.") == "ok"
    assert "Second question." in json.dumps(user_blocks(api.requests[-1]))
    assert_no_image_data(sidecar.log(), base64.b64encode(png).decode(), png)

"""Spec tests for the image on the prompt message (M15.1).

Interfaces chosen where the spec is silent, or where M4.6 or M18 changed it:

1. With an image, TEXT is `disarm_mentions(prefix + text)`, not `prefix + text`
   as item 5 says. The CLI attaches what an `@` names in the text block of such
   a message too (seen with CLI 2.1.292). The label is part of the prefix. The
   image is sent as it came.
2. `image` in a decoded Prompt is the JSON value unchanged, also when it is not
   a string. A null or missing image is no image. `false`, `0` and `""` are bad
   images, not missing ones.
3. A bad image is everything that `base64.b64decode(image, validate=True)`
   refuses, with any exception: it raises a plain ValueError for characters
   outside ASCII. Line breaks and a `data:` prefix are refused, not repaired.
4. The iterable given to `client.query` belongs to that query. A retry, which is
   the same prompt line sent again, makes a new one.
5. A label without an image keeps its line. The app sends both or neither.
6. In PROTOCOL.md the `image` kind stands after `busy` and before `interrupted`,
   because the kinds from `interrupted` on end a reply that had started.

The fake client reads the iterable in query(), as the real one does. The tests
at the end use the bundled CLI, a stub API on the loopback interface, a scratch
HOME and a made-up key (see test_project_isolation.py).
"""

import asyncio
import base64
import copy
import inspect
import json
import logging
import os
import random
import re
import struct
import subprocess
import sys
import textwrap
import threading
import zlib
from pathlib import Path
from typing import Any

import pytest
from claude_agent_sdk import ClaudeAgentOptions, ClaudeSDKClient, CLIConnectionError, ProcessError

import reader_sidecar
import test_chats
from fakes import Turn
from reader_sidecar import chats
from reader_sidecar.io import Writer
from reader_sidecar.main import Router, serve
from test_chats import SESSION, Sidecar, delta, result, short_turn
from test_errors import rejected_turn
from test_permissions import STOP, InterruptibleClient, InterruptibleFactory
from test_project_isolation import Stub, cli_environment, needs_cli
from test_protocol_doc import DOC, SECTIONS

CAP = 5_000_000
SIGNATURE = b"\x89PNG\r\n\x1a\n"
JOINER = "\u2060"
TEXT = "What does this figure show?"


def make_png(width: int, height: int) -> bytes:
    """An RGB image of random pixels, the same on each run."""
    noise = random.Random(width * height)
    rows = b"".join(b"\0" + noise.randbytes(3 * width) for _ in range(height))

    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return SIGNATURE + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def b64(data: bytes) -> str:
    return base64.b64encode(data).decode()


PNG = make_png(40, 30)
IMAGE = b64(PNG)


def at_the_cap(png: bytes) -> str:
    image = b64(png + bytes(CAP // 4 * 3 - len(png)))
    assert len(image) == CAP
    return image


def message(text: str, image: str = IMAGE) -> dict[str, Any]:
    """Item 5 of the spec."""
    source = {"type": "base64", "media_type": "image/png", "data": image}
    return {
        "type": "user",
        "message": {
            "role": "user",
            "content": [{"type": "image", "source": source}, {"type": "text", "text": text}],
        },
        "parent_tool_use_id": None,
    }


class Client(InterruptibleClient):
    """Keeps a string query as it is and an iterable as the list of its messages.

    `connecting` and `querying` are set when the client gets there. It goes on
    from them while `connect_gate` and `query_gate` are set.
    """

    def __init__(self, options: ClaudeAgentOptions, turns: list[Turn]) -> None:
        super().__init__(options, turns)
        self.connecting, self.querying = asyncio.Event(), asyncio.Event()
        self.connect_gate, self.query_gate = asyncio.Event(), asyncio.Event()
        self.connect_gate.set()
        self.query_gate.set()

    async def connect(self, prompt: Any = None) -> None:
        self.connecting.set()
        await self.connect_gate.wait()
        await super().connect(prompt)

    async def query(self, prompt: Any, session_id: str = "default") -> None:
        if not isinstance(prompt, str):
            messages = []
            async for item in prompt:
                messages.append(copy.deepcopy(item))
                item["session_id"] = session_id  # as the real client does
            prompt = messages
        await super().query(prompt, session_id)
        self.querying.set()
        await self.query_gate.wait()


class Factory(InterruptibleFactory):
    def __call__(self, options: ClaudeAgentOptions) -> Client:
        self.clients.append(Client(options, self.turns))
        return self.clients[-1]


def sidecar(*turns: Turn) -> Sidecar:
    sc = Sidecar()
    sc.factory = Factory(*turns)
    return sc


def send_image(sc: Sidecar, image: Any = IMAGE, text: str = TEXT, seq: int | None = None, **context: Any) -> None:
    sc.send(type="prompt", chat_id="c1", text=text, context=context or None, image=image, seq=seq)


def errors(sc: Sidecar) -> list[tuple[str | None, str, int | None]]:
    return [(m["chat_id"], m["kind"], m["seq"]) for m in sc.sent() if m["type"] == "error"]


@pytest.fixture
def project(tmp_path: Path) -> Path:
    path = tmp_path / "project"
    path.mkdir()
    return path


# The query


def test_the_interface():
    assert chats.MAX_IMAGE_CHARS == CAP
    parameters = inspect.signature(chats.Chats.prompt).parameters
    assert list(parameters) == ["self", "chat_id", "text", "context", "seq", "image"]
    assert parameters["image"].default is None


@pytest.mark.asyncio
async def test_an_image_goes_before_the_text_in_one_message(project):
    async with sidecar(short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, file="slides.pdf", page=3, page_count=9, selection="Loss", image_label="page 3 of slides.pdf")
        await sc.wait_for("result", "c1")
    block = (
        "<reader_context>\nfile: slides.pdf (page 3 of 9)\n"
        'selection: "Loss"\nimage: page 3 of slides.pdf\n</reader_context>\n'
    )
    assert client.queries == [[message(block + TEXT)]]


@pytest.mark.asyncio
async def test_an_image_without_a_context(project):
    async with sidecar(short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc)
        await sc.wait_for("result", "c1")
        assert client.queries == [[message(TEXT)]]
        assert [m["type"] for m in sc.replies("c1")] == ["text_delta", "result"]


@pytest.mark.asyncio
@pytest.mark.parametrize("extra", [{}, {"image": None}], ids=["missing", "null"])
async def test_a_prompt_without_an_image_is_the_plain_string(project, extra):
    """Also after an image: the sidecar does not send the image a second time."""
    async with sidecar(short_turn(), short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc)
        await sc.wait_for("result", "c1")
        sc.send(type="prompt", chat_id="c1", text=TEXT, context={"file": "a.pdf", "page": 2}, **extra)
        await sc.wait_for("result", "c1", 2)
        assert client.queries[1] == f"<reader_context>\nfile: a.pdf (page 2)\n</reader_context>\n{TEXT}"


@pytest.mark.asyncio
async def test_no_at_sign_beside_an_image_attaches_anything(project):
    async with sidecar(short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(
            sc,
            text="Compare @b.txt, ask jane@example.com",
            file="@a.pdf",
            selection="see @c.txt",
            image_label="page 3 of @a.pdf",
        )
        await sc.wait_for("result", "c1")
    assert client.queries == [[message(
        f"<reader_context>\nfile: {JOINER}@a.pdf\n"
        f'selection: "see {JOINER}@c.txt"\nimage: page 3 of {JOINER}@a.pdf\n</reader_context>\n'
        f"Compare {JOINER}@b.txt, ask jane@example.com"
    )]]  # fmt: skip


@pytest.mark.asyncio
async def test_a_continued_chat_keeps_its_old_messages_after_the_image(project):
    """The first prompts of a continued chat hold the old chat's messages in `text`."""
    text = "Earlier messages of this chat:\n\nUser: What is @x?\n\nNew question: And here?"
    async with sidecar(short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, text=text, image_label="page 1 of a.pdf")
        await sc.wait_for("result", "c1")
    block = "<reader_context>\nimage: page 1 of a.pdf\n</reader_context>\n"
    assert client.queries == [[message(block + text.replace("@", JOINER + "@"))]]


# Bad images


NOISE = b64(random.Random(1).randbytes(300))
assert "+" in NOISE and "/" in NOISE
BAD_IMAGES = {
    "false": False,
    "true": True,
    "zero": 0,
    "number": 7,
    "list": [IMAGE],
    "empty list": [],
    "object": {"data": IMAGE},
    "empty string": "",
    "space": " ",
    "no base64": "This is no base64!",
    "line breaks": "\n".join(textwrap.wrap(IMAGE, 76)),
    "CRLF line breaks": "\r\n".join(textwrap.wrap(IMAGE, 76)),
    "line break at the end": IMAGE + "\n",
    "space before": " " + IMAGE,
    "data prefix": "data:image/png;base64," + IMAGE,
    "URL alphabet": b64(SIGNATURE + b"\xfb\xff\xfe" * 9).replace("+", "-").replace("/", "_"),
    "no padding": b64(SIGNATURE + b"12").rstrip("="),
    "not ASCII": IMAGE[:100] + "\u00e9" + IMAGE[101:],
    "lone surrogate": IMAGE[:100] + "\ud800" + IMAGE[101:],
    "JPEG": b64(b"\xff\xd8\xff\xe0\x00\x10JFIF\x00" + PNG),
    "random bytes": NOISE,
    "PNG later in the data": b64(b"\0" + PNG),
    "seven bytes of the signature": b64(SIGNATURE[:7]),
    "signature after text conversion": b64(PNG.replace(b"\r\n", b"\n", 1)),
    "one character over the cap": at_the_cap(PNG) + "A",
    "valid but over the cap": b64(PNG + bytes(CAP // 4 * 3 + 3 - len(PNG))),
}
assert BAD_IMAGES["URL alphabet"] != b64(SIGNATURE + b"\xfb\xff\xfe" * 9)
assert len(BAD_IMAGES["one character over the cap"]) == CAP + 1


@pytest.mark.asyncio
@pytest.mark.parametrize("name", BAD_IMAGES)
async def test_a_bad_image_is_refused_and_the_chat_goes_on(project, name):
    async with sidecar(short_turn(), short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, BAD_IMAGES[name], seq=7)
        await sc.wait_for("error", "c1")
        assert errors(sc) == [("c1", "image", 7)]
        assert len(sc.replies("c1")[0]["message"]) < 200
        assert client.queries == [] and not client.connected
        await sc.ask("c1", "Next.")
        send_image(sc, seq=8)
        await sc.wait_for("result", "c1", 2)
        assert client.queries == ["Next.", [message(TEXT)]]
        assert len(errors(sc)) == 1


@pytest.mark.asyncio
async def test_a_png_of_exactly_the_cap_is_accepted(project):
    image = at_the_cap(PNG)
    async with sidecar(short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, image)
        await sc.wait_for("result", "c1")
        assert errors(sc) == []
    # Not `==` on the whole, whose failure would print megabytes.
    assert (client.queries == [[message(TEXT, image)]]) is True


@pytest.mark.asyncio
@pytest.mark.parametrize("image", [IMAGE, "bad"], ids=["good", "bad"])
async def test_a_busy_chat_answers_busy(project, image):
    gate = asyncio.Event()
    async with sidecar([delta("Slow."), gate, result()]) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, seq=1)
        await sc.wait_for("text_delta", "c1")
        send_image(sc, image, seq=2)
        await sc.wait_for("error", "c1")
        assert errors(sc) == [("c1", "busy", 2)]
        gate.set()
        await sc.wait_for("result", "c1")
        assert client.queries == [[message(TEXT)]]


@pytest.mark.asyncio
async def test_a_bad_image_for_an_unknown_chat_is_unknown_chat(project):
    async with sidecar() as sc:
        sc.open(project)
        send_image(sc, "bad", seq=2)
        await sc.wait_for("error", "c1")
        assert errors(sc) == [("c1", "unknown_chat", 2)]


# Interrupt and close


@pytest.mark.asyncio
@pytest.mark.parametrize("ending", ["result", "crash"])
async def test_an_interrupted_image_prompt_leaves_the_chat_usable(project, ending):
    end = result() if ending == "result" else ProcessError("Command failed", exit_code=143)
    async with sidecar([delta("Partial."), STOP, end], short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, seq=4)
        await sc.wait_for("text_delta", "c1")
        sc.send(type="interrupt", chat_id="c1", seq=5)
        await sc.wait_for("result" if ending == "result" else "error", "c1")
        assert client.interrupts == 1
        assert errors(sc) == ([] if ending == "result" else [("c1", "interrupted", 4)])
        done = sc.count("result", "c1")
        send_image(sc, seq=6)
        await sc.wait_for("result", "c1", done + 1)
        assert client.queries == [[message(TEXT)], [message(TEXT)]]


@pytest.mark.asyncio
async def test_an_interrupt_while_connecting_sends_no_image(project):
    async with sidecar(short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        client.connect_gate.clear()
        send_image(sc, seq=4)
        await asyncio.wait_for(client.connecting.wait(), 5)
        sc.send(type="interrupt", chat_id="c1", seq=5)
        await sc.new_chat("c2")  # Lines are handled in order, so the interrupt was handled.
        client.connect_gate.set()
        await sc.wait_for("error", "c1")
        assert errors(sc) == [("c1", "interrupted", 4)]
        assert client.queries == []


@pytest.mark.asyncio
@pytest.mark.parametrize("how", ["other project", "end of input"])
@pytest.mark.parametrize("when", ["connecting", "writing", "streaming"])
async def test_closing_the_chat_stops_the_image_prompt(project, tmp_path, when, how):
    gate = asyncio.Event()
    async with sidecar([delta("Slow."), gate, delta("never"), result()]) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        if when == "connecting":
            client.connect_gate.clear()
        elif when == "writing":
            client.query_gate.clear()
        send_image(sc)
        await asyncio.wait_for((client.connecting if when == "connecting" else client.querying).wait(), 5)
        if when == "streaming":
            await sc.wait_for("text_delta", "c1")
        if how == "other project":
            sc.open(tmp_path)
            await sc.new_chat("c2")
            assert client.disconnects == 1
            send_image(sc, seq=9)
            await sc.wait_for("error", "c1")
            assert errors(sc) == [("c1", "unknown_chat", 9)]
    assert client.disconnects == 1
    assert sc.count("result", "c1") == 0
    assert sc.count("text_delta", "c1") == (1 if when == "streaming" else 0)


# Retry: the app sends the same line again


@pytest.mark.asyncio
async def test_a_retry_after_the_rate_limit_sends_the_image_again(project):
    async with sidecar(rejected_turn(), short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, seq=1, image_label="page 1 of a.pdf")
        await sc.wait_for("error", "c1")
        assert errors(sc) == [("c1", "rate_limit", 1)]
        send_image(sc, seq=2, image_label="page 1 of a.pdf")
        await sc.wait_for("result", "c1")
    expected = [message("<reader_context>\nimage: page 1 of a.pdf\n</reader_context>\n" + TEXT)]
    assert client.queries == [expected, expected]


@pytest.mark.asyncio
@pytest.mark.parametrize(
    "crash",
    [lambda: ProcessError("Command failed", exit_code=1), lambda: CLIConnectionError("CLI process ended")],
    ids=["process", "connection"],
)
async def test_a_retry_after_a_crash_sends_the_image_to_the_new_process(project, crash):
    async with sidecar([delta("Half"), crash()], short_turn()) as sc:
        sc.open(project)
        first = await sc.new_chat("c1")
        send_image(sc, seq=1)
        await sc.wait_for("error", "c1")
        assert errors(sc) == [("c1", "process", 1)]
        second = await sc.resume_chat("c1", SESSION)
        del second.turns[0]  # Each fake client starts with every turn.
        send_image(sc, seq=2)
        await sc.wait_for("result", "c1")
    assert first.queries == second.queries == [[message(TEXT)]]


# Logs and error messages


def pieces(image: str) -> set[str]:
    """Any 31 characters in a row of the image hold one of these."""
    return {image[i : i + 16] for i in range(0, len(image) - 15, 16)}


def assert_no_image_data(text: str, image: str, data: bytes = PNG) -> None:
    grams = {text[i : i + 16] for i in range(len(text) - 15)}
    assert not grams & pieces(image), "base64 of the image"
    assert not re.search(r"iVBORw0K|PNG\\r|\bIHDR\b", text), "the start of the image"
    assert repr(data[60:80])[2:-1] not in text, "bytes of the image"


@pytest.mark.asyncio
@pytest.mark.parametrize(
    "kind", ["good", "crash", "line breaks", "data prefix", "JPEG", "not ASCII", "list", "valid but over the cap"]
)
async def test_no_log_line_or_error_message_holds_image_data(project, caplog, kind):
    caplog.set_level(logging.DEBUG)
    image = IMAGE if kind in ("good", "crash") else BAD_IMAGES[kind]
    turn = [ProcessError("Command failed", exit_code=1)] if kind == "crash" else short_turn()
    async with sidecar(turn) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        send_image(sc, image, seq=1, file="a.pdf", image_label="page 1 of a.pdf")
        await sc.wait_for("result" if kind == "good" else "error", "c1")
        assert errors(sc) == {"good": [], "crash": [("c1", "process", 1)]}.get(kind, [("c1", "image", 1)])
        assert len(client.queries) == (1 if kind in ("good", "crash") else 0)
    text = caplog.text + sc.out.getvalue().decode()
    assert "project:" in caplog.text, "the log was not captured"
    seen = image if isinstance(image, str) else IMAGE
    assert_no_image_data(text, seen)
    assert_no_image_data(text, IMAGE)


# The documentation


def example() -> dict[str, Any]:
    [line] = SECTIONS["prompt"]["examples"]
    return json.loads(line)


def test_the_example_holds_a_label_and_a_real_png():
    assert example()["context"]["image_label"]
    image = example()["image"]
    assert len(image) < 200
    data = base64.b64decode(image, validate=True)
    assert data.startswith(SIGNATURE)
    kinds, at = [], len(SIGNATURE)
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at : at + 8])
        body = data[at + 4 : at + 8 + size]
        assert struct.unpack(">I", data[at + 8 + size : at + 12 + size]) == (zlib.crc32(body),)
        kinds.append(kind)
        at += size + 12
    assert (kinds[0], kinds[-1]) == (b"IHDR", b"IEND")


def test_the_documentation_names_the_cap_and_the_error():
    text = DOC.read_text(encoding="utf-8")
    [row] = [line for line in text.splitlines() if line.startswith("| `image` |")]
    assert "PNG" in row and "base64" in row
    assert "5,000,000" in text
    kinds = re.findall(r"^- `(\w+)`:", text, re.MULTILINE)
    assert kinds.index("busy") < kinds.index("image") < kinds.index("interrupted")


# The real stdin loop


@pytest.mark.asyncio
async def test_the_largest_image_passes_a_real_pipe(project):
    """io.BufferedReader.readline on a pipe, as on sys.stdin.buffer."""
    image = at_the_cap(PNG)
    lines = [
        {"type": "open_project", "path": str(project)},
        {"type": "new_chat", "chat_id": "c1"},
        {"type": "prompt", "chat_id": "c1", "text": TEXT, "image": image, "seq": 3},
        {"type": "prompt", "chat_id": "c1", "text": TEXT, "image": image + "AAAA", "seq": 4},
    ]
    gate = asyncio.Event()
    factory = Factory([delta("Slow."), gate, result()])
    sc = Sidecar()  # Only for its reading of the output.
    read_fd, write_fd = os.pipe()

    def write() -> None:
        with open(write_fd, "wb") as pipe:
            pipe.write(b"".join(json.dumps(line).encode() + b"\n" for line in lines))
            pipe.flush()
            released.wait(20)

    released = threading.Event()
    thread = threading.Thread(target=write, daemon=True)
    with open(read_fd, "rb") as stdin:
        writer = Writer(sc.out)
        sc.task = asyncio.create_task(serve(stdin, writer, Router(writer, factory=factory)))
        thread.start()
        try:
            await sc.wait_for("error", "c1")  # Of the second line, so the first was handled.
            assert errors(sc) == [("c1", "busy", 4)]
            gate.set()
            await sc.wait_for("result", "c1")
        finally:
            released.set()
        assert await asyncio.wait_for(sc.task, 5) == 0
        thread.join(5)
    assert (factory.clients[0].queries == [[message(TEXT, image)]]) is True


# The bundled CLI against a stub API


def user_blocks(request: dict[str, Any]) -> list[dict[str, Any]]:
    """The blocks of the last user message."""
    content = [m for m in request["messages"] if m["role"] == "user"][-1]["content"]
    return [{"type": "text", "text": content}] if isinstance(content, str) else content


def assert_image_first(request: dict[str, Any], text: str) -> dict[str, Any]:
    """The image block comes once, before the only block with `text`. Returns the image block."""
    blocks = user_blocks(request)
    images = [i for i, block in enumerate(blocks) if block["type"] == "image"]
    texts = [i for i, block in enumerate(blocks) if text in block.get("text", "")]
    assert len(images) == len(texts) == 1, [block["type"] for block in blocks]
    assert images[0] < texts[0]
    return blocks[images[0]]


@needs_cli
@pytest.mark.filterwarnings("ignore::claude_agent_sdk.CanUseToolShadowedWarning")
def test_the_real_cli_sends_the_image_before_the_text(tmp_path):
    """One chat: an image with `@` in text and label, then a plain question."""
    project, home = tmp_path / "project", tmp_path / "home"
    project.mkdir()
    home.mkdir()
    for name in ("question", "label"):
        (tmp_path / name).write_text(f"CONTENT-{name}-end")
    api, proxy = Stub(), Stub()

    async def chat() -> None:
        sc = Sidecar()
        sc.factory = ClaudeSDKClient
        async with sc:
            sc.open(project)
            sc.send(type="new_chat", chat_id="c1")
            await sc.wait_for("chat_started", "c1")
            send_image(sc, text=f"see @{tmp_path}/question now", image_label=f"page 3 of @{tmp_path}/label")
            await sc.wait_for("result", "c1")
            sc.prompt("c1", "Second question.")
            await sc.wait_for("result", "c1", 2)
            assert errors(sc) == []

    try:
        # The CLI keeps a copy of the image in TMPDIR and does not delete it.
        with cli_environment(home, api, proxy, TMPDIR=str(tmp_path)), pytest.MonkeyPatch.context() as patch:
            patch.setattr(test_chats, "TIMEOUT", 30.0)
            asyncio.run(chat())
    finally:
        api.close()
        proxy.close()
    first, second = [r for r in api.requests if r.get("tools")]
    text = (
        f"<reader_context>\nimage: page 3 of {JOINER}@{tmp_path}/label\n</reader_context>\n"
        f"see {JOINER}@{tmp_path}/question now"
    )
    block = assert_image_first(first, text)
    assert block["source"] == {"type": "base64", "media_type": "image/png", "data": IMAGE}
    assert not [b for b in user_blocks(second) if b["type"] == "image"]
    assert "Second question." in json.dumps(user_blocks(second))
    everything = json.dumps(api.requests)
    assert "CONTENT-question-end" not in everything and "CONTENT-label-end" not in everything
    assert proxy.connections == 0


@needs_cli
def test_the_largest_image_passes_the_sidecar_process_and_the_cli(tmp_path):
    """The whole way: stdin of `reader-sidecar`, the SDK, the CLI, the API. Its DEBUG log holds no image."""
    project, home = tmp_path / "project", tmp_path / "home"
    project.mkdir()
    home.mkdir()
    png = make_png(1200, 900)
    good, bad = at_the_cap(png), at_the_cap(png) + "A"
    api, proxy = Stub(), Stub()
    out: list[dict[str, Any]] = []
    env = {
        "TMPDIR": str(tmp_path),
        "READER_SIDECAR_LOG": "DEBUG",
        "PYTHONPATH": str(Path(reader_sidecar.__file__).resolve().parents[1]),
    }
    with cli_environment(home, api, proxy, **env), open(tmp_path / "log", "w+", encoding="utf-8") as log:
        process = subprocess.Popen(
            [sys.executable, "-m", "reader_sidecar"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log
        )
        killer = threading.Timer(60, process.kill)
        killer.start()

        def send(**line: Any) -> None:
            process.stdin.write(json.dumps(line).encode() + b"\n")
            process.stdin.flush()

        def read_until(kind: str) -> dict[str, Any]:
            for line in process.stdout:
                out.append(json.loads(line))
                if out[-1]["type"] in (kind, "error"):
                    return out[-1]
            raise AssertionError(f"the sidecar ended without {kind}")

        try:
            send(type="open_project", path=str(project))
            send(type="new_chat", chat_id="c1")
            send(type="prompt", chat_id="c1", text=TEXT, image=bad, seq=3)
            refused = read_until("result")
            send(type="prompt", chat_id="c1", text=TEXT, image=good, seq=4)
            ended = read_until("result")
            process.stdin.close()
            assert process.wait(30) == 0
        finally:
            killer.cancel()
            process.kill()
            process.wait()
            process.stdout.close()
            api.close()
            proxy.close()
        log.seek(0)
        written = log.read()
    assert (refused["type"], refused.get("kind"), refused.get("seq")) == ("error", "image", 3)
    assert ended["type"] == "result"
    [request] = [r for r in api.requests if r.get("tools")]
    # The CLI makes a large image smaller and may change its format.
    assert_image_first(request, TEXT)
    assert " DEBUG " in written
    assert_no_image_data(written + json.dumps(out), good, png)
    assert proxy.connections == 0

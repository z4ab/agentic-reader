"""Spec tests for the cost of one reply (task M18.3).

What the CLI does, checked on claude-agent-sdk 0.2.164 with CLI 2.1.292 and a
local stub API that makes every request cost 0.006:

- `total_cost_usd` adds up over the replies of a process.
- An interrupted reply and an API error end with `is_error` and the total so
  far. It includes the requests that ended before the interrupt or the error.
- A CLI that exits writes its total to the session file (`cost-state`), also
  on SIGTERM or when it is stopped during a reply. A resume goes on from the
  newest total saved there, also when another chat ran in between.
- A killed CLI saves nothing. The resume goes on from an older saved total, or
  from zero when there is none.

So the first total after a resume does not show what it started from: after a
kill at 0.018, with 0.012 saved, the next reply of 0.006 ends at 0.018 again.
A chat that is resumed in a new sidecar has no old total to compare with at
all. The CLI has to be asked. Both of these control requests answer with the
restored total between connect and the first prompt, without an API request
for the model:

- `{"subtype": "get_session_cost"}` answers `{"text": "Total cost:   $0.0120\\n..."}`,
  with 4 decimals. It is local.
- `{"subtype": "get_usage", "skip_behaviors": true}` answers
  `{"session": {"total_cost_usd": 0.012, ...}, ...}`. With a subscription
  login it also fetches the plan limits, so it can be slow.

Interfaces chosen where the spec is silent:

1. After each connect the sidecar asks for the total with
   `client._query._send_control_request(request)`, before it sends the prompt.
   ClaudeSDKClient has no public method for it. Either request passes here.
2. When the CLI does not answer within a short time (under 4 seconds), or the
   answer is an error or holds no cost, the reply goes on. Its cost is a guess that is
   not negative, and the replies after it are right.
3. An interrupt during that request ends the reply as one during connect does:
   an `interrupted` error, and the prompt is not sent.
4. A result without a total has cost 0 and does not change the total.
"""

import asyncio
import dataclasses
import shlex
import sys
from collections.abc import Callable
from pathlib import Path
from typing import Any

import pytest
from claude_agent_sdk import ClaudeAgentOptions, ClaudeSDKClient, ProcessError, ResultMessage

from fakes import Turn
from test_chats import SESSION, Sidecar, delta, result
from test_errors import AUTH_TEXT, error_result
from test_permissions import STOP, InterruptibleClient, InterruptibleFactory

posix_only = pytest.mark.skipif(sys.platform == "win32", reason="runs a shell script")


@pytest.fixture
def project(tmp_path: Path) -> Path:
    path = tmp_path / "project"
    path.mkdir()
    return path


# A client that keeps a total as the CLI does


class Control:
    """Stands in for ClaudeSDKClient._query."""

    def __init__(self, client: "CostClient") -> None:
        self._client = client

    async def _send_control_request(self, request: dict[str, Any], timeout: float = 60.0) -> dict[str, Any]:
        return await self._client.answer(request)


class CostClient(InterruptibleClient):
    """InterruptibleClient that answers the two cost requests.

    `restored` holds the total each connect starts from. Later connects start
    from the last one.
    """

    def __init__(self, options: ClaudeAgentOptions, turns: list[Turn], restored: list[float]) -> None:
        super().__init__(options, turns)
        self.restored = list(restored)
        self.total = 0.0
        self._query: Control | None = None

    async def connect(self, prompt: Any = None) -> None:
        await super().connect(prompt)
        self.total = self.restored.pop(0) if len(self.restored) > 1 else self.restored[0]
        self._query = Control(self)

    async def disconnect(self) -> None:
        await super().disconnect()
        self._query = None

    async def answer(self, request: dict[str, Any]) -> dict[str, Any]:
        if request["subtype"] == "get_session_cost":
            return {"text": f"Total cost:            ${self.total:.4f}\nTotal duration (API):  0s\n"}
        if request["subtype"] == "get_usage":
            return {"session": {"total_cost_usd": self.total, "model_usage": {}}, "rate_limits": None}
        raise Exception(f"Unsupported control request subtype: {request['subtype']}")

    async def receive_response(self):
        async for message in super().receive_response():
            if isinstance(message, ResultMessage) and message.total_cost_usd is not None:
                self.total = message.total_cost_usd
            yield message


class CostFactory(InterruptibleFactory):
    """Gives client n the turns and restored totals of `chats[n]`."""

    def __init__(self, *chats: tuple[list[float], list[Turn]], make: Callable[..., CostClient] = CostClient) -> None:
        super().__init__()
        self.chats = list(chats)
        self.make = make

    def __call__(self, options: ClaudeAgentOptions) -> CostClient:
        restored, turns = self.chats.pop(0)
        client = self.make(options, turns, restored)
        self.clients.append(client)
        return client


def sidecar(*chats: tuple[list[float], list[Turn]], make: Callable[..., CostClient] = CostClient) -> Sidecar:
    sc = Sidecar()
    sc.factory = CostFactory(*chats, make=make)
    return sc


def turn(total: float | None) -> Turn:
    return [delta("Done."), result(cost=total)]


def failed(total: float, status: int = 500, text: str = "API Error: 500 Internal server error") -> Turn:
    return [delta("Partial "), dataclasses.replace(error_result(status, text), total_cost_usd=total)]


def stopped(total: float) -> Turn:
    """An interrupted reply, with the result the CLI gives it."""
    ending = dataclasses.replace(
        result(cost=total), subtype="error_during_execution", is_error=True, result=None, stop_reason=None
    )
    return [delta("Partial "), STOP, ending]


def costs(sc: Sidecar, chat_id: str = "c1") -> list[float]:
    return [m["cost_usd"] for m in sc.replies(chat_id) if m["type"] == "result"]


def near(*values: float) -> Any:
    # get_session_cost has 4 decimals.
    return pytest.approx(list(values), abs=1e-4)


async def fail_reply(sc: Sidecar, chat_id: str = "c1") -> str:
    """Send a prompt whose reply ends with an error. Returns the error's kind."""
    before = sc.count("error", chat_id)
    sc.prompt(chat_id)
    await sc.wait_for("error", chat_id, before + 1)
    return [m for m in sc.replies(chat_id) if m["type"] == "error"][-1]["kind"]


async def stop_reply(sc: Sidecar, ending: str, chat_id: str = "c1") -> None:
    """Send a prompt, interrupt its reply and wait for the `ending` message."""
    texts, endings = sc.count("text_delta", chat_id), sc.count(ending, chat_id)
    sc.prompt(chat_id)
    await sc.wait_for("text_delta", chat_id, texts + 1)
    sc.send(type="interrupt", chat_id=chat_id)
    await sc.wait_for(ending, chat_id, endings + 1)


# One process


@pytest.mark.asyncio
async def test_each_result_has_the_cost_of_its_reply(project):
    async with sidecar(([0.0], [turn(0.01), turn(0.03), turn(0.06)])) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        for _ in range(3):
            await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.02, 0.03)


@pytest.mark.asyncio
@pytest.mark.parametrize(
    ("error_turn", "kind"),
    [(failed(0.03), "result"), (failed(0.03, 401, AUTH_TEXT), "auth")],
    ids=["api_error", "auth"],
)
async def test_the_next_reply_does_not_carry_the_cost_of_an_error(project, error_turn, kind):
    async with sidecar(([0.0], [turn(0.01), error_turn, turn(0.06)])) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        await sc.ask("c1")
        assert await fail_reply(sc) == kind
        await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.03)


@pytest.mark.asyncio
async def test_an_error_as_the_first_reply_counts(project):
    async with sidecar(([0.0], [failed(0.01), turn(0.03)])) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        await fail_reply(sc)
        await sc.ask("c1")
        assert costs(sc) == near(0.02)


@pytest.mark.asyncio
async def test_an_interrupted_reply_has_its_own_cost(project):
    async with sidecar(([0.0], [turn(0.01), stopped(0.03), turn(0.06)])) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        await sc.ask("c1")
        await stop_reply(sc, "result")
        await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.02, 0.03)


@pytest.mark.asyncio
async def test_two_chats_keep_their_own_totals(project):
    first = ([0.0], [turn(0.01), turn(0.03), turn(0.06)])
    second = ([0.0], [turn(0.1), turn(0.3), turn(0.6)])
    async with sidecar(first, second) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        await sc.new_chat("c2")
        for _ in range(3):
            done = sc.count("result", "c1")
            sc.prompt("c1")
            sc.prompt("c2")
            await sc.wait_for("result", "c1", done + 1)
            await sc.wait_for("result", "c2", done + 1)
        assert costs(sc, "c1") == near(0.01, 0.02, 0.03)
        assert costs(sc, "c2") == near(0.1, 0.2, 0.3)


@pytest.mark.asyncio
async def test_the_cost_is_never_negative(project):
    async with sidecar(([0.0], [turn(0.05), turn(0.02), turn(0.03)])) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        for _ in range(3):
            await sc.ask("c1")
        first, second, third = costs(sc)
        assert second >= 0
        assert [first, third] == near(0.05, 0.01)


@pytest.mark.asyncio
async def test_a_result_without_a_total_changes_nothing(project):
    async with sidecar(([0.0], [turn(0.01), turn(None), turn(0.03)])) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        for _ in range(3):
            await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.0, 0.02)


# A resume, a crash and a reconnect


@pytest.mark.asyncio
@pytest.mark.parametrize("restored", [0.06, 0.0], ids=["goes_on", "starts_again"])
async def test_the_first_reply_after_a_resume(project, restored):
    turns = [turn(restored + 0.01), turn(restored + 0.03)]
    async with sidecar(([restored], turns)) as sc:
        sc.open(project)
        await sc.resume_chat("c1", SESSION)
        await sc.ask("c1")
        await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.02)


# The total was 0.03 when the CLI ended. It restores what it saved last.
RESTORED = [
    pytest.param(0.03, id="saved_at_the_end"),
    pytest.param(0.05, id="saved_with_the_lost_reply"),
    pytest.param(0.01, id="saved_earlier"),
    pytest.param(0.0, id="never_saved"),
]


@pytest.mark.asyncio
@pytest.mark.parametrize("restored", RESTORED)
async def test_the_first_reply_after_a_crash(project, restored):
    crash = [delta("Partial "), ProcessError("Command failed with exit code 1", exit_code=1)]
    before = ([0.0], [turn(0.01), turn(0.03), crash])
    after = ([restored], [turn(restored + 0.02), turn(restored + 0.05)])
    async with sidecar(before, after) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        await sc.ask("c1")
        await sc.ask("c1")
        assert await fail_reply(sc) == "process"
        await sc.resume_chat("c1", SESSION)
        await sc.ask("c1")
        await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.02, 0.02, 0.03)


@pytest.mark.asyncio
@pytest.mark.parametrize("restored", RESTORED)
async def test_the_first_reply_after_a_reconnect(project, restored):
    # The CLI dies after an interrupt, and the same client connects again.
    dies = [delta("Partial "), STOP, ProcessError("Command failed with exit code 143", exit_code=143)]
    turns = [turn(0.01), turn(0.03), dies, turn(restored + 0.02), turn(restored + 0.05)]
    async with sidecar(([0.0, restored], turns)) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        await sc.ask("c1")
        await sc.ask("c1")
        await stop_reply(sc, "error")
        await sc.ask("c1")
        await sc.ask("c1")
        assert client.disconnects == 1
        assert costs(sc) == near(0.01, 0.02, 0.02, 0.03)


# The CLI does not say what it starts from


class SilentClient(CostClient):
    async def answer(self, request: dict[str, Any]) -> dict[str, Any]:
        await asyncio.Event().wait()
        raise AssertionError("not reached")


class RefusingClient(CostClient):
    async def answer(self, request: dict[str, Any]) -> dict[str, Any]:
        raise Exception(f"Unsupported control request subtype: {request['subtype']}")


class OddClient(CostClient):
    async def answer(self, request: dict[str, Any]) -> dict[str, Any]:
        return {"text": "Cost is not available", "session": None}


@pytest.mark.asyncio
@pytest.mark.parametrize("make", [SilentClient, RefusingClient, OddClient], ids=["silent", "refuses", "odd"])
async def test_a_reply_does_not_need_the_answer(project, make):
    async with sidecar(([0.06], [turn(0.07), turn(0.09)]), make=make) as sc:
        sc.open(project)
        await sc.resume_chat("c1", SESSION)
        await sc.ask("c1")
        await sc.ask("c1")
        assert sc.count("error", "c1") == 0
        first, second = costs(sc)
        assert first >= 0
        assert [second] == near(0.02)


class GatedClient(CostClient):
    """Answers once `released` is set. `asked` is set by the first request."""

    def __init__(self, *args: Any) -> None:
        super().__init__(*args)
        self.asked, self.released = asyncio.Event(), asyncio.Event()

    async def answer(self, request: dict[str, Any]) -> dict[str, Any]:
        self.asked.set()
        await self.released.wait()
        return await super().answer(request)


@pytest.mark.asyncio
async def test_an_interrupt_during_the_request_stops_the_prompt(project):
    async with sidecar(([0.06], [turn(0.07)]), ([0.0], []), make=GatedClient) as sc:
        sc.open(project)
        client = await sc.resume_chat("c1", SESSION)
        sc.prompt("c1", "First.", seq=4)
        await asyncio.wait_for(client.asked.wait(), 2)
        assert client.queries == []
        sc.send(type="interrupt", chat_id="c1", seq=5)
        await sc.new_chat("c2")  # serve handles lines in order, so the interrupt was handled.
        client.released.set()
        await sc.wait_for("error", "c1")
        assert client.queries == []
        assert [(m["type"], m["kind"], m["seq"]) for m in sc.replies("c1")] == [("error", "interrupted", 4)]

        await sc.ask("c1", "Second.", seq=6)
        assert client.queries == ["Second."]
        assert costs(sc) == near(0.01)


# The real SDK client. The fake above would hide a change to its `_query`.


FAKE_CLI = '''
import json, sys

total = 0.06

def send(message):
    print(json.dumps(message), flush=True)

for line in sys.stdin:
    message = json.loads(line)
    if message["type"] == "control_request":
        answers = {
            "initialize": {},
            "get_session_cost": {"text": f"Total cost:            ${total:.4f}\\nTotal duration (API):  0s"},
            "get_usage": {"session": {"total_cost_usd": total, "model_usage": {}}, "rate_limits": None},
        }
        subtype, request = message["request"]["subtype"], {"request_id": message["request_id"]}
        if subtype in answers:
            response = {"subtype": "success", **request, "response": answers[subtype]}
        else:
            response = {"subtype": "error", **request, "error": "Unsupported control request subtype"}
        send({"type": "control_response", "response": response})
    elif message["type"] == "user":
        total += 0.01
        send({"type": "result", "subtype": "success", "duration_ms": 1, "duration_api_ms": 1, "is_error": False,
              "num_turns": 1, "session_id": "s", "total_cost_usd": total, "usage": {}})
'''


@posix_only
@pytest.mark.asyncio
@pytest.mark.filterwarnings("ignore::claude_agent_sdk.CanUseToolShadowedWarning")
async def test_the_real_sdk_client_asks_the_cli(project, tmp_path, monkeypatch):
    monkeypatch.setenv("CLAUDE_AGENT_SDK_SKIP_VERSION_CHECK", "1")
    script, cli = tmp_path / "fake_cli.py", tmp_path / "claude"
    script.write_text(FAKE_CLI)
    cli.write_text(f'#!/bin/sh\nexec {shlex.join([sys.executable, str(script)])} "$@"\n')
    cli.chmod(0o755)
    sc = Sidecar()
    sc.factory = lambda options: ClaudeSDKClient(dataclasses.replace(options, cli_path=cli))
    async with sc:
        sc.open(project)
        sc.send(type="resume_chat", chat_id="c1", session_id=SESSION)
        await sc.wait_for("chat_started", "c1")
        await sc.ask("c1")
        await sc.ask("c1")
        assert costs(sc) == near(0.01, 0.01)

"""Spec tests for the smaller fixed prompt and scripts/usage_check.py (M18.1).

Two groups of tests. The first checks what the options hold and what the real
SDK passes to the CLI. A small script stands in for the CLI and records its
arguments, its environment and the messages it gets, so nothing reaches the
network. The second runs scripts/usage_check.py against a fake sidecar.

Checked on claude-agent-sdk 0.2.164 with CLI 2.1.292 and a local stub API:

- `tools` becomes `--tools A,B`. Only those definitions are in the request.
- `ToolSearch` is in the list because the CLI loads connector (MCP) tools on
  demand only when it is there. Without it every connector tool definition is
  sent in full (found in review 1, sizes in the task's notes). These tests
  check only that the CLI is given ToolSearch. The deferral itself needs the
  real CLI, a stub API and ENABLE_TOOL_SEARCH=true, which is too fragile here.
- Without `permission_mode` the CLI picks a mode itself. It picked `auto` in
  some environments and then ran a tool without asking (found in review 2). So
  the mode must be given, as `--permission-mode default`.
- `skills=[]` is sent in the `initialize` message and hides every skill. The
  default, None, hides nothing.
- `options.env` overrides the inherited environment. So a value set there
  without looking at os.environ would beat the user's own.
- ResultMessage.usage covers one reply. total_cost_usd is a running total for
  the chat. The sidecar turns it into the cost of one reply (M18.3,
  test_chat_cost.py).

Interfaces chosen where the spec is silent:

1. `reader_sidecar.chats.READER_TOOLS` is a list in the spec's order.
2. The environment is read when chat_options is called, as READER_MODEL is.
3. When the user has set one of the three variables, `options.env` does not
   ask for `1h`, and the user's variable reaches the CLI unchanged. Empty
   values and `0` are not covered.
4. `--sidecar CMD` is one string, split like a shell command. It runs through
   scripts/clean-env.sh, as in live_smoke.py.
5. usage_check.py sends each prompt after the reply to the one before. The
   three prompts carry the same `context`, and it names a page.
6. It prints one stdout line per reply:

       reply 1: input=12 cache_write=3400 cache_read=13500 output=210 cost=$0.0123 tools=Glob,Read

   Counts are plain integers, and a count missing from `usage` is 0. The
   cost has at least 4 decimals. Tools are in the order used, and `-` stands
   for none. More text may follow on the line, and other lines may be printed.
7. `cost` is `cost_usd` as the sidecar sends it, the cost of that reply (M18.3).
8. It exits 0 after three results. It exits non-zero, without waiting for the
   timeout, when a reply ends with an error or the sidecar stops. Wrong
   arguments exit 2, before a sidecar starts.
"""

import asyncio
import copy
import dataclasses
import json
import re
import shlex
import subprocess
import sys
from pathlib import Path
from typing import Any

import pytest
from claude_agent_sdk import ClaudeAgentOptions, ClaudeSDKClient, PermissionResultDeny

from reader_sidecar import chats
from reader_sidecar.chats import chat_options
from reader_sidecar.prompts import READER_PROMPT
from test_chats import SESSION, Sidecar, short_turn

REPO = Path(__file__).resolve().parents[2]
USAGE_CHECK = REPO / "scripts" / "usage_check.py"
TOOLS = ["Read", "Glob", "Grep", "Bash", "Edit", "Write", "WebFetch", "WebSearch", "ToolSearch"]
TTL = "CLAUDE_CODE_PROMPT_CACHE_TTL"
USER_VARIABLES = {TTL: "5m", "FORCE_PROMPT_CACHING_5M": "1", "DISABLE_PROMPT_CACHING": "1"}

posix_only = pytest.mark.skipif(sys.platform == "win32", reason="runs shell scripts")


async def deny(*args: Any) -> PermissionResultDeny:
    return PermissionResultDeny(message="User denied")


@pytest.fixture(autouse=True)
def clean_environment(monkeypatch):
    for name in (*USER_VARIABLES, "READER_MODEL"):
        monkeypatch.delenv(name, raising=False)


@pytest.fixture
def project(tmp_path: Path) -> Path:
    path = tmp_path / "project"
    path.mkdir()
    (path / "sample.pdf").write_bytes(b"%PDF-1.4\n%%EOF\n")
    return path


def snapshot(options: ClaudeAgentOptions) -> dict[str, Any]:
    """Every option except the two that belong to one chat, copied."""
    return {
        f.name: copy.deepcopy(getattr(options, f.name))
        for f in dataclasses.fields(options)
        if f.name not in ("resume", "can_use_tool", "debug_stderr")
    }


# The options


@pytest.mark.parametrize("session", [None, SESSION], ids=["new", "resume"])
def test_options_hold_the_small_fixed_prompt(project, session):
    options = chat_options(project, session, deny)
    assert chats.READER_TOOLS == TOOLS
    assert options.tools == TOOLS
    assert options.allowed_tools == ["Read", "Glob", "Grep"]
    assert options.skills == []
    assert options.permission_mode == "default"
    assert options.env.get(TTL) == "1h"
    assert options.system_prompt == {"type": "preset", "preset": "claude_code", "append": READER_PROMPT}


@pytest.mark.parametrize("name", USER_VARIABLES)
def test_the_users_cache_variable_wins(project, monkeypatch, name):
    # The other half: without the variable the 1-hour lifetime is requested.
    assert chat_options(project, None, deny).env.get(TTL) == "1h"
    monkeypatch.setenv(name, USER_VARIABLES[name])
    env = chat_options(project, None, deny).env
    assert env.get(TTL) != "1h"
    assert env.get(name, USER_VARIABLES[name]) == USER_VARIABLES[name]


def test_new_chat_and_resume_differ_only_in_resume_and_callback(project):
    async def other(*args: Any) -> PermissionResultDeny:
        return PermissionResultDeny()

    new, resumed = chat_options(project, None, deny), chat_options(project, SESSION, other)
    assert snapshot(new) == snapshot(resumed)
    assert (new.resume, resumed.resume) == (None, SESSION)
    assert (new.can_use_tool, resumed.can_use_tool) == (deny, other)


@pytest.mark.asyncio
async def test_options_stay_the_same_over_prompts_and_a_resume(project):
    async with Sidecar(short_turn(), short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        first = snapshot(client.options)
        for text in ("What is on page 1?", "And on page 2?"):
            await sc.ask("c1", text)
            assert snapshot(client.options) == first
        resumed = await sc.resume_chat("c2", SESSION)
        assert snapshot(resumed.options) == first
        assert len(sc.clients) == 2


# What the SDK passes to the CLI


FAKE_CLI = '''
import json, os, sys

log = open(sys.argv[1], "a")

def record(**entry):
    log.write(json.dumps(entry) + "\\n")
    log.flush()

def send(message):
    print(json.dumps(message), flush=True)

record(argv=sys.argv[2:], env=dict(os.environ))
for line in sys.stdin:
    message = json.loads(line)
    record(message=message)
    if message["type"] == "control_request":
        send({"type": "control_response", "response": {
            "subtype": "success", "request_id": message["request_id"], "response": {}}})
    elif message["type"] == "user":
        send({"type": "control_request", "request_id": "ask-1", "request": {
            "subtype": "can_use_tool", "tool_name": "Bash", "input": {"command": "ls"},
            "permission_suggestions": [], "tool_use_id": "toolu_1"}})
    elif message["type"] == "control_response":
        send({"type": "result", "subtype": "success", "duration_ms": 1, "duration_api_ms": 1,
              "is_error": False, "num_turns": 1, "session_id": "s", "total_cost_usd": 0.0, "usage": {}})
'''


async def talk_to_cli(tmp_path: Path, options: ClaudeAgentOptions) -> tuple[list[str], dict[str, str], list[Any]]:
    """Send one prompt through the real SDK. Returns the CLI's argv, environment and input."""
    script, cli, log = tmp_path / "fake_cli.py", tmp_path / "claude", tmp_path / "cli.log"
    script.write_text(FAKE_CLI)
    cli.write_text(f'#!/bin/sh\nexec {shlex.join([sys.executable, str(script), str(log)])} "$@"\n')
    cli.chmod(0o755)

    async def run() -> None:
        async with ClaudeSDKClient(dataclasses.replace(options, cli_path=cli)) as client:
            await client.query("List the files.")
            async for _ in client.receive_response():
                pass

    await asyncio.wait_for(run(), 20)
    start, *rest = [json.loads(line) for line in log.read_text().splitlines()]
    return start["argv"], start["env"], [entry["message"] for entry in rest]


@pytest.fixture
def no_version_check(monkeypatch):
    # The check starts the CLI once more, with -v.
    monkeypatch.setenv("CLAUDE_AGENT_SDK_SKIP_VERSION_CHECK", "1")


def flag(argv: list[str], name: str) -> str:
    assert name in argv, f"{name} is not in {argv}"
    return argv[argv.index(name) + 1]


@posix_only
@pytest.mark.asyncio
@pytest.mark.filterwarnings("ignore::claude_agent_sdk.CanUseToolShadowedWarning")
async def test_the_cli_gets_the_tools_no_skills_and_the_cache_lifetime(project, tmp_path, no_version_check):
    argv, env, messages = await talk_to_cli(tmp_path, chat_options(project, None, deny))
    assert flag(argv, "--tools").split(",") == TOOLS
    # No Skill entry here, which other values of `skills` add.
    assert flag(argv, "--allowedTools").split(",") == ["Read", "Glob", "Grep"]
    assert flag(argv, "--append-system-prompt") == READER_PROMPT
    assert "--system-prompt" not in argv
    [initialize] = [m["request"] for m in messages if m["type"] == "control_request"]
    assert initialize["subtype"] == "initialize"
    assert initialize.get("skills") == []
    assert env.get(TTL) == "1h"


@posix_only
@pytest.mark.asyncio
@pytest.mark.filterwarnings("ignore::claude_agent_sdk.CanUseToolShadowedWarning")
@pytest.mark.parametrize("name", USER_VARIABLES)
async def test_the_cli_gets_the_users_cache_variable(project, tmp_path, no_version_check, monkeypatch, name):
    monkeypatch.setenv(name, USER_VARIABLES[name])
    _, env, _ = await talk_to_cli(tmp_path, chat_options(project, None, deny))
    assert env[name] == USER_VARIABLES[name]
    assert env.get(TTL) != "1h"


@posix_only
@pytest.mark.asyncio
@pytest.mark.filterwarnings("ignore::claude_agent_sdk.CanUseToolShadowedWarning")
@pytest.mark.parametrize("session", [None, SESSION], ids=["new", "resume"])
async def test_the_cli_is_told_to_ask(project, tmp_path, no_version_check, session):
    argv, _, _ = await talk_to_cli(tmp_path, chat_options(project, session, deny))
    assert argv.count("--permission-mode") == 1, argv
    assert flag(argv, "--permission-mode") == "default"
    # The SDK writes --resume=<id> or --resume <id>.
    assert any(SESSION in arg for arg in argv) == (session is not None)


@posix_only
@pytest.mark.asyncio
@pytest.mark.filterwarnings("ignore::claude_agent_sdk.CanUseToolShadowedWarning")
async def test_a_tool_outside_the_read_only_ones_still_asks(project, tmp_path, no_version_check):
    asked = []

    async def can_use_tool(tool: str, tool_input: dict[str, Any], context: Any) -> PermissionResultDeny:
        asked.append((tool, tool_input))
        return PermissionResultDeny(message="User denied")

    argv, _, messages = await talk_to_cli(tmp_path, chat_options(project, None, can_use_tool))
    assert flag(argv, "--permission-prompt-tool") == "stdio"
    assert "--dangerously-skip-permissions" not in argv
    assert asked == [("Bash", {"command": "ls"})]
    [answer] = [m["response"] for m in messages if m["type"] == "control_response"]
    assert answer["response"]["behavior"] == "deny"


# scripts/usage_check.py


FAKE_SIDECAR = '''
import json, os, select, sys

log, mode = open(sys.argv[1], "a"), sys.argv[2]
USAGE = [
    {"input_tokens": 11, "cache_creation_input_tokens": 2202, "cache_read_input_tokens": 33003,
     "output_tokens": 404, "service_tier": "standard", "cache_creation": {"ephemeral_1h_input_tokens": 2202}},
    {"input_tokens": 15, "cache_creation_input_tokens": 606, "cache_read_input_tokens": 37007, "output_tokens": 88},
    {"input_tokens": 19, "output_tokens": 121},
]
COST = [0.05, 0.0125, 0.0075]  # of each reply, as PROTOCOL.md defines it
TOOLS = [["Glob", "Read"], [], ["Grep"]]

def send(**message):
    print(json.dumps(message), flush=True)

def lines():
    rest = b""
    while data := os.read(0, 65536):
        *done, rest = (rest + data).split(b"\\n")
        yield from done

send(type="ready", version="0")
prompts = 0
for line in lines():
    message = json.loads(line)
    log.write(json.dumps(message) + "\\n")
    log.flush()
    chat = message.get("chat_id")
    if message["type"] == "new_chat":
        send(type="chat_started", chat_id=chat, session_id=None)
    if message["type"] != "prompt":
        continue
    n, prompts = prompts, prompts + 1
    if n == 1 and mode == "error":
        send(type="error", chat_id=chat, kind="auth", message="no login", seq=message.get("seq"))
        continue
    if n == 1 and mode == "exit":
        sys.exit(3)
    send(type="rate_limits", five_hour={"utilization": 0.1, "resets_at": 1}, seven_day=None)
    for tool in TOOLS[n]:
        send(type="tool_use", chat_id=chat, name=tool, input={"file_path": "sample.pdf"})
    send(type="text_delta", chat_id=chat, text="Page 1 says input=999.")
    if select.select([0], [], [], 0.2)[0]:
        log.write(json.dumps({"type": "early"}) + "\\n")
    send(type="result", chat_id=chat, session_id="s", usage=USAGE[n], cost_usd=COST[n])
'''

REPLY = re.compile(
    r"^reply (\d+): input=(\d+) cache_write=(\d+) cache_read=(\d+) output=(\d+)"
    r" cost=\$(\d+\.\d{4,}) tools=(\S+)",
    re.MULTILINE,
)


def usage_check(*args: str, timeout: float = 30) -> subprocess.CompletedProcess[str]:
    assert USAGE_CHECK.is_file(), "scripts/usage_check.py does not exist"
    return subprocess.run(
        [sys.executable, str(USAGE_CHECK), *args], capture_output=True, text=True, timeout=timeout
    )


@pytest.fixture
def fake_sidecar(tmp_path):
    """Returns `command(mode)`, a --sidecar value, and the log of what the sidecar got."""
    folder = tmp_path / "with space"
    folder.mkdir()
    script, log = folder / "fake_sidecar.py", folder / "sidecar.log"
    script.write_text(FAKE_SIDECAR)

    def command(mode: str) -> str:
        return shlex.join([sys.executable, str(script), str(log), mode])

    return command, log


@posix_only
def test_usage_check_prints_the_usage_of_each_reply(project, fake_sidecar):
    command, _ = fake_sidecar
    done = usage_check(str(project), "--sidecar", command("ok"))
    assert done.returncode == 0, done.stderr
    replies = [(*map(int, m[:5]), pytest.approx(float(m[5]), abs=1e-4), m[6]) for m in REPLY.findall(done.stdout)]
    assert replies == [
        (1, 11, 2202, 33003, 404, 0.05, "Glob,Read"),
        (2, 15, 606, 37007, 88, 0.0125, "-"),
        (3, 19, 0, 0, 121, 0.0075, "Grep"),
    ], done.stdout


@posix_only
def test_usage_check_asks_three_questions_about_one_page_in_one_chat(project, fake_sidecar):
    command, log = fake_sidecar
    done = usage_check(str(project), "--sidecar", command("ok"))
    assert done.returncode == 0, done.stderr
    sent = [json.loads(line) for line in log.read_text().splitlines()]
    # "early" would mark a prompt sent while a reply was running.
    assert [m["type"] for m in sent] == ["open_project", "new_chat", "prompt", "prompt", "prompt"]
    assert Path(sent[0]["path"]) == project.resolve()
    prompts = sent[2:]
    assert {m["chat_id"] for m in sent[1:]} == {sent[1]["chat_id"]}
    assert all(p["text"].strip() for p in prompts)
    assert prompts[0]["context"] == prompts[1]["context"] == prompts[2]["context"]
    assert isinstance(prompts[0]["context"]["page"], int)


@posix_only
@pytest.mark.parametrize("mode", ["error", "exit"])
def test_usage_check_fails_when_a_reply_fails(project, fake_sidecar, mode):
    command, _ = fake_sidecar
    done = usage_check(str(project), "--sidecar", command(mode))
    assert done.returncode != 0
    assert "Traceback" not in done.stderr
    # The reply that did end is still reported.
    assert [m[0] for m in REPLY.findall(done.stdout)] == ["1"]


@posix_only
@pytest.mark.parametrize("case", ["no project", "unknown option", "empty --sidecar value"])
def test_usage_check_refuses_wrong_arguments(project, fake_sidecar, case):
    command, log = fake_sidecar
    good = ["--sidecar", command("ok")]
    args = {
        "no project": good,
        "unknown option": [str(project), *good, "--no-such-option"],
        "empty --sidecar value": [str(project), "--sidecar"],
    }[case]
    done = usage_check(*args)
    assert done.returncode == 2
    assert "usage:" in done.stderr
    assert not log.exists()

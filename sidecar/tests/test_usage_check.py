"""Spec tests for `scripts/usage_check.py --check` (M18.2), without live calls.

A fake sidecar answers each prompt from a list of turns. The plain run without
--check is covered in test_chat_options.py.

Interface:

1. `--check NAME` with reuse (3 prompts), selection (1), next-page (1) or all
   (5). Each check is one new chat, in that order.
2. A reply line ends with `reads=`, the pages of each Read of the PDF joined by
   `;`, `all` for a Read without pages, and `-` for none.
3. Each check prints `check NAME: PASS` or `check NAME: FAIL, <reason>`. The
   exit code is 0 only when every check passed. A failed check does not stop
   the next one. A failed reply does.
4. Bash fails `reuse` and `selection`, because it can run pdftotext. A
   permission request is denied at once, so a run never waits for the user.
"""

import json
import re
import shlex
import subprocess
import sys
from pathlib import Path

import pytest

USAGE_CHECK = Path(__file__).resolve().parents[2] / "scripts" / "usage_check.py"
PAGE = 7

pytestmark = pytest.mark.skipif(sys.platform == "win32", reason="runs shell scripts")

FAKE_SIDECAR = '''
import json, sys

log, turns = open(sys.argv[1], "a"), json.loads(sys.argv[2])

def send(**message):
    print(json.dumps(message), flush=True)

def receive():
    line = sys.stdin.readline()
    if not line:
        sys.exit(0)
    log.write(line)
    log.flush()
    return json.loads(line)

send(type="ready", version="0")
while True:
    message = receive()
    if message["type"] != "prompt":
        continue
    chat, turn = message["chat_id"], turns.pop(0)
    if turn == "error":
        send(type="error", chat_id=chat, kind="internal", message="broken", seq=message["seq"])
        continue
    for name, tool_input in turn["tools"]:
        send(type="tool_use", chat_id=chat, name=name, input=tool_input)
        if name == "Bash":
            send(type="permission_request", req_id="r1", chat_id=chat, tool=name, input=tool_input)
            answer = receive()
            assert (answer["type"], answer["req_id"], answer["allow"]) == ("permission_reply", "r1", False)
    send(type="text_delta", chat_id=chat, text=turn["text"])
    send(type="result", chat_id=chat, session_id="s", usage={"input_tokens": 1}, cost_usd=0.01)
'''


@pytest.fixture
def run(tmp_path):
    """Returns `run(turns, *args)`, which gives the finished process and what the sidecar got."""
    project = tmp_path / "project"
    project.mkdir()
    (project / "sample.pdf").write_bytes(b"%PDF-1.4\n%%EOF\n")
    script, log = tmp_path / "fake_sidecar.py", tmp_path / "sidecar.log"
    script.write_text(FAKE_SIDECAR)

    def start(turns, *args):
        sidecar = shlex.join([sys.executable, str(script), str(log), json.dumps(turns)])
        done = subprocess.run(
            [sys.executable, str(USAGE_CHECK), str(project), "--sidecar", sidecar, "--page", str(PAGE), *args],
            capture_output=True,
            text=True,
            timeout=30,
        )
        sent = [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
        return done, sent

    start.project = project
    return start


def turn(*pages, text="It says so (p. 7).", file="sample.pdf", tools=()):
    """A reply that reads `pages` of `file`, one Read each. None reads without pages."""
    reads = [["Read", {"file_path": file} | ({"pages": p} if p else {})] for p in pages]
    return {"tools": [*reads, *tools], "text": text}


BASH = ["Bash", {"command": "pdftotext sample.pdf -"}]
NEXT = "It says so (p. 8)."


def verdicts(done):
    return dict(re.findall(r"^check (\S+): (PASS|FAIL)\b", done.stdout, re.MULTILINE))


def test_all_runs_five_prompts_in_three_chats(run):
    done, sent = run([turn("7"), turn(), turn(), turn(), turn("8", text=NEXT)], "--check", "all")
    assert done.returncode == 0, done.stdout + done.stderr
    assert verdicts(done) == {"reuse": "PASS", "selection": "PASS", "next-page": "PASS"}
    assert [m["type"] for m in sent] == ["open_project", "new_chat"] + ["prompt"] * 3 + ["new_chat", "prompt"] * 2
    prompts = [m for m in sent if m["type"] == "prompt"]
    chats = [m["chat_id"] for m in prompts]
    assert chats[0] == chats[1] == chats[2]
    assert len(set(chats)) == 3
    assert all(p["context"]["file"] == "sample.pdf" and p["context"]["page"] == PAGE for p in prompts)
    assert [bool(p["context"].get("selection")) for p in prompts] == [False, False, False, True, False]
    assert "next page" in prompts[4]["text"]


@pytest.mark.parametrize(
    ("turns", "verdict"),
    [
        ([turn("7"), turn(), turn()], "PASS"),
        ([turn("6-8"), turn(), turn()], "PASS"),
        ([turn(None), turn(), turn()], "PASS"),
        ([turn("7"), turn("8"), turn()], "PASS"),
        ([turn("7"), turn("7", file="other.pdf"), turn()], "PASS"),
        ([turn("7"), turn(), turn("7")], "FAIL"),
        ([turn("7"), turn("5-9"), turn()], "FAIL"),
        ([turn("7"), turn(None), turn()], "FAIL"),
        ([turn("7", "7"), turn(), turn()], "FAIL"),
        ([turn(), turn(), turn()], "FAIL"),
        ([turn("8"), turn(), turn()], "FAIL"),
        ([turn("7"), turn(tools=[BASH]), turn()], "FAIL"),
    ],
)
def test_reuse(run, turns, verdict):
    done, _ = run(turns, "--check", "reuse")
    assert verdicts(done) == {"reuse": verdict}, done.stdout + done.stderr
    assert done.returncode == (0 if verdict == "PASS" else 1)


def test_an_absolute_path_counts_as_the_same_file(run):
    path = str(run.project.resolve() / "sample.pdf")
    done, _ = run([turn("7"), turn("7", file=path), turn()], "--check", "reuse")
    assert verdicts(done) == {"reuse": "FAIL"}


@pytest.mark.parametrize(
    ("reply", "verdict"),
    [
        (turn(), "PASS"),
        (turn("7"), "FAIL"),
        (turn("7", file="other.pdf"), "FAIL"),
        (turn(tools=[BASH]), "FAIL"),
    ],
)
def test_selection(run, reply, verdict):
    done, _ = run([reply], "--check", "selection")
    assert verdicts(done) == {"selection": verdict}, done.stdout + done.stderr


@pytest.mark.parametrize(
    ("reply", "verdict"),
    [
        (turn("8", text=NEXT), "PASS"),
        (turn("7", "8", text=NEXT), "PASS"),
        (turn("7-8", text=NEXT), "PASS"),
        (turn("7", text=NEXT), "FAIL"),
        (turn(text=NEXT), "FAIL"),
        (turn("8", text="It says so (p. 7)."), "FAIL"),
        (turn("8", text="It says so (p. 80)."), "FAIL"),
        (turn("8", text="It says so."), "FAIL"),
    ],
)
def test_next_page(run, reply, verdict):
    done, _ = run([reply], "--check", "next-page")
    assert verdicts(done) == {"next-page": verdict}, done.stdout + done.stderr


def test_reads_are_printed_for_each_reply(run):
    turns = [turn("7", "8-9"), turn(None), turn("7", file="other.pdf")]
    done, _ = run(turns, "--check", "reuse")
    replies = re.findall(r"^reply (\d): input=1 .* tools=(\S+) reads=(\S+)$", done.stdout, re.MULTILINE)
    assert replies == [("1", "Read,Read", "7;8-9"), ("2", "Read", "all"), ("3", "Read", "-")]


def test_a_failed_check_does_not_stop_the_next(run):
    done, _ = run([turn("7"), turn("8", text=NEXT)], "--check", "selection", "--check", "next-page")
    assert verdicts(done) == {"selection": "FAIL", "next-page": "PASS"}
    assert done.returncode == 1


def test_a_failed_reply_stops_the_run_without_a_verdict(run):
    done, sent = run([turn("7"), "error"], "--check", "all")
    assert done.returncode == 1
    assert verdicts(done) == {}
    assert "broken" in done.stderr and "Traceback" not in done.stderr
    assert sum(m["type"] == "prompt" for m in sent) == 2


def test_an_unknown_check_is_refused_before_a_sidecar_starts(run):
    done, sent = run([], "--check", "nothing")
    assert done.returncode == 2
    assert sent == []

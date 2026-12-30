"""The sidecar notices when `pdftoppm`, which Claude needs for PDF pages, is missing (M13.1).

Interfaces chosen where the spec is silent, each with its reason:

- `reader_sidecar.pdf_tools.MACOS_DIRS` holds the two Homebrew folders, in order.
  `ensure_available` reads it, `sys.platform` and `os.environ["PATH"]` at each call,
  so a test can replace them. /usr/local/bin may hold a real pdftoppm.
- The Homebrew folders go at the end of PATH, as the spec's "appended" says. An empty
  PATH becomes the two folders, because an empty entry means the current folder. A folder
  that is on PATH already is not added again.
- `protocol.PdfTools(available=..., bundled=...)` is the message. `bundled` is what
  `cli.is_frozen()` says.
- The `Router` belongs to one sidecar process, so its state starts at "available" there
  and lasts over a project switch.
- A `true` or `false` goes out before the reply of the prompt that found it.
- An `open_project` that fails checks nothing. When a refused prompt (`busy`,
  `unknown_chat`) checks is left open, because the spec does not say.

M8.3 puts the `tools` folder of a frozen sidecar first on PATH in `main.run()`. The check
must see it. `test_path_is_read_at_the_check_and_not_before` covers this without M8.3.
The tests named test_frozen_* run both together.
"""

import importlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

import pytest

from fakes import FakeClient
from test_chats import Sidecar, short_turn

ROOT = Path(__file__).resolve().parents[2]
TOOL = "pdftoppm.exe" if sys.platform == "win32" else "pdftoppm"
posix_only = pytest.mark.skipif(sys.platform == "win32", reason="POSIX paths and permissions")

MISSING = {"type": "pdf_tools", "available": False, "bundled": False}
FOUND = {"type": "pdf_tools", "available": True, "bundled": False}


def install(folder: Path) -> Path:
    folder.mkdir(parents=True, exist_ok=True)
    tool = folder / TOOL
    tool.write_text("#!/bin/sh\nexit 99\n")
    tool.chmod(0o755)
    return tool


class Machine:
    """A PATH of one empty folder, and empty stand-ins for the Homebrew folders."""

    def __init__(self, root: Path, monkeypatch: pytest.MonkeyPatch) -> None:
        self.module = importlib.import_module("reader_sidecar.pdf_tools")
        self.bin, self.arm, self.intel = root / "bin", root / "homebrew", root / "local"
        for folder in (self.bin, self.arm, self.intel):
            folder.mkdir()
        self._patch = monkeypatch
        monkeypatch.setattr(self.module, "MACOS_DIRS", (str(self.arm), str(self.intel)))
        monkeypatch.setenv("PATH", str(self.bin))
        self.platform("linux")

    def platform(self, name: str) -> None:
        # Not on Windows, where shutil.which depends on sys.platform.
        if sys.platform != "win32":
            self._patch.setattr(sys, "platform", name)

    def available(self) -> bool:
        return self.module.ensure_available()

    @property
    def path(self) -> list[str]:
        return os.environ["PATH"].split(os.pathsep)


@pytest.fixture
def machine(tmp_path, monkeypatch) -> Machine:
    return Machine(tmp_path, monkeypatch)


# ensure_available


def test_found_on_path(machine):
    install(machine.bin)
    assert machine.available() is True
    assert machine.path == [str(machine.bin)]


def test_missing(machine):
    assert machine.available() is False
    assert machine.path == [str(machine.bin)]


def test_each_call_looks_again(machine):
    assert machine.available() is False
    tool = install(machine.bin)
    assert machine.available() is True
    tool.unlink()
    assert machine.available() is False


def test_no_subprocess_is_run(machine, monkeypatch):
    def refuse(*args, **kwargs):
        raise AssertionError(f"started {args}")

    monkeypatch.setattr(subprocess, "Popen", refuse)
    monkeypatch.setattr(os, "system", refuse)
    assert machine.available() is False
    install(machine.bin)
    assert machine.available() is True


@posix_only
def test_a_file_that_cannot_run_is_missing(machine):
    install(machine.bin).chmod(0o644)
    assert machine.available() is False


@posix_only
def test_homebrew_folders_are_ignored_on_linux(machine):
    install(machine.arm)
    install(machine.intel)
    assert machine.available() is False
    assert machine.path == [str(machine.bin)]


def test_the_macos_folders():
    module = importlib.import_module("reader_sidecar.pdf_tools")
    assert [str(folder) for folder in module.MACOS_DIRS] == ["/opt/homebrew/bin", "/usr/local/bin"]


@posix_only
@pytest.mark.parametrize("name", ["arm", "intel"])
def test_macos_finds_the_tool_and_adds_both_folders_once(machine, name):
    machine.platform("darwin")
    install(getattr(machine, name))
    for _ in range(3):
        assert machine.available() is True
        assert machine.path == [str(machine.bin), str(machine.arm), str(machine.intel)]


@posix_only
def test_macos_adds_the_folders_before_the_tool_is_there(machine):
    machine.platform("darwin")
    machine.arm.rmdir()  # Homebrew itself is not installed yet
    want = [str(machine.bin), str(machine.arm), str(machine.intel)]
    for _ in range(2):
        assert machine.available() is False
        assert machine.path == want
    install(machine.arm)
    assert machine.available() is True
    assert machine.path == want


@posix_only
def test_macos_does_not_repeat_a_folder_on_path(machine, monkeypatch):
    machine.platform("darwin")
    monkeypatch.setenv("PATH", os.pathsep.join([str(machine.intel), str(machine.bin)]))
    assert machine.available() is False
    assert machine.path == [str(machine.intel), str(machine.bin), str(machine.arm)]


@posix_only
def test_macos_skips_a_file_that_cannot_run(machine):
    machine.platform("darwin")
    install(machine.arm).chmod(0o644)
    install(machine.intel)
    assert machine.available() is True


@posix_only
def test_macos_keeps_path_when_it_has_the_tool(machine):
    machine.platform("darwin")
    install(machine.bin)
    install(machine.arm)
    assert machine.available() is True
    assert machine.path == [str(machine.bin)]


@posix_only
def test_macos_adds_no_empty_entry(machine, monkeypatch):
    machine.platform("darwin")
    monkeypatch.setenv("PATH", "")
    install(machine.arm)
    assert machine.available() is True
    assert machine.path == [str(machine.arm), str(machine.intel)]


# Router, through main.serve


def reports(sc: Sidecar) -> list[dict]:
    return [m for m in sc.sent() if m["type"] == "pdf_tools"]


@pytest.fixture
def project(tmp_path: Path) -> Path:
    path = tmp_path / "project"
    path.mkdir()
    return path


@pytest.mark.asyncio
async def test_nothing_is_sent_when_available(machine, project):
    install(machine.bin)
    async with Sidecar(short_turn(), short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        await sc.ask("c1", "one")
        await sc.ask("c1", "two")
        assert reports(sc) == []
        assert len(client.queries) == 2


@pytest.mark.asyncio
async def test_missing_is_sent_once_and_prompts_go_on(machine, project, tmp_path):
    async with Sidecar(short_turn("One."), short_turn("Two.")) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        # After open_project, and with no chat_id.
        assert [m["type"] for m in sc.sent()] == ["ready", "pdf_tools", "chat_started"]
        assert reports(sc) == [MISSING]
        await sc.ask("c1", "first question")
        await sc.ask("c1", "second question")
        assert [m["text"] for m in sc.replies("c1") if m["type"] == "text_delta"] == ["One.", "Two."]
        assert ["first question" in client.queries[0], "second question" in client.queries[1]] == [True, True]
        # Another project and another chat are no change.
        other = tmp_path / "other"
        other.mkdir()
        sc.open(other)
        await sc.new_chat("c2")
        assert reports(sc) == [MISSING]


@pytest.mark.asyncio
async def test_nothing_is_sent_before_a_project_is_open(machine, project):
    async with Sidecar() as sc:
        sc.send(type="new_chat", chat_id="c1", seq=1)
        await sc.wait_for("error", "c1")
        sc.send(type="open_project", path=5, seq=2)
        await sc.wait_for("error", None)
        assert reports(sc) == []
        sc.open(project)
        await sc.new_chat("c1")
        assert reports(sc) == [MISSING]


@pytest.mark.asyncio
async def test_each_change_is_sent_at_the_next_prompt(machine, project):
    async with Sidecar(*[short_turn() for _ in range(5)]) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        tool = install(machine.bin)
        await sc.new_chat("c2")
        assert reports(sc) == [MISSING]  # only open_project and prompt check
        await sc.ask("c1", "after the install")
        await sc.ask("c1", "again")
        assert reports(sc) == [MISSING, FOUND]
        types = [m["type"] for m in sc.sent()]
        assert types.index("pdf_tools", types.index("chat_started")) < types.index("text_delta")
        tool.unlink()
        await sc.ask("c1", "after the removal")
        await sc.ask("c1", "again")
        assert reports(sc) == [MISSING, FOUND, MISSING]


@pytest.mark.asyncio
async def test_path_is_read_at_the_check_and_not_before(machine, project, tmp_path, monkeypatch):
    async with Sidecar() as sc:
        await sc.wait_for("ready", None)  # the Router exists
        monkeypatch.setenv("PATH", os.pathsep.join([str(install(tmp_path / "tools").parent), str(machine.bin)]))
        sc.open(project)
        await sc.new_chat("c1")
        assert reports(sc) == []


@posix_only
@pytest.mark.asyncio
@pytest.mark.parametrize("installed", [True, False])
async def test_macos_path_is_ready_when_the_cli_starts(machine, project, monkeypatch, installed):
    # A CLI keeps its PATH, so a later `brew install` must need no new one.
    machine.platform("darwin")
    if installed:
        install(machine.arm)
    seen = []
    connect = FakeClient.connect

    async def recording(self, prompt=None):
        seen.append(os.environ["PATH"])
        await connect(self, prompt)

    monkeypatch.setattr(FakeClient, "connect", recording)
    async with Sidecar(short_turn()) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        await sc.ask("c1")
        assert reports(sc) == ([] if installed else [MISSING])
    assert seen == [os.pathsep.join(map(str, [machine.bin, machine.arm, machine.intel]))]


@pytest.mark.asyncio
async def test_the_frozen_build_says_that_it_is_bundled(machine, project, monkeypatch, tmp_path):
    monkeypatch.setattr(sys, "frozen", True, raising=False)
    monkeypatch.setattr(sys, "_MEIPASS", str(tmp_path), raising=False)
    async with Sidecar(short_turn()) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        assert reports(sc) == [{**MISSING, "bundled": True}]
        install(machine.bin)
        await sc.ask("c1")
        assert reports(sc) == [{**MISSING, "bundled": True}, {**FOUND, "bundled": True}]


# The real entry point, in its own process

# Homebrew folders come from the test, because this machine may have a real pdftoppm.
DRIVER = """
import sys
platform, homebrew, exe = sys.argv[1:]
from reader_sidecar import main, pdf_tools
pdf_tools.MACOS_DIRS = (homebrew,)
if platform:
    sys.platform = platform
if exe:
    sys.executable, sys.frozen, sys._MEIPASS = exe, True, exe + "-internal"
code = main.run()
import os
print("PATH=" + os.environ["PATH"], file=sys.stderr)
sys.exit(code)
"""


def run_sidecar(
    project: Path, path: Path, homebrew: Path, platform: str = "", exe: Path | None = None
) -> tuple[list[dict], str]:
    """Open `project` with this PATH. Returns the messages and the PATH at the end."""
    env = dict(os.environ, PATH=str(path), PYTHONPATH=os.pathsep.join(p for p in sys.path if p))
    proc = subprocess.run(
        [sys.executable, "-c", DRIVER, platform, str(homebrew), str(exe or "")],
        input=json.dumps({"type": "open_project", "path": str(project)}).encode() + b"\n",
        capture_output=True,
        env=env,
        timeout=60,
    )
    log = proc.stderr.decode(errors="replace")
    assert proc.returncode == 0, log
    return [json.loads(line) for line in proc.stdout.splitlines()], log.rsplit("PATH=", 1)[1].strip()


def test_process_reports_the_missing_tool(project, tmp_path):
    lines, _ = run_sidecar(project, tmp_path / "empty", tmp_path / "none")
    assert lines[1:] == [MISSING]


def test_process_is_silent_with_the_tool(project, tmp_path):
    lines, _ = run_sidecar(project, install(tmp_path / "bin").parent, tmp_path / "none")
    assert [m["type"] for m in lines] == ["ready"]


@posix_only
def test_frozen_finds_its_own_tools_folder(project, tmp_path):
    folder = tmp_path / "reader-sidecar"
    install(folder / "tools")
    install(tmp_path / "homebrew")
    empty = tmp_path / "empty"
    lines, path = run_sidecar(project, empty, tmp_path / "homebrew", "darwin", folder / "reader-sidecar")
    assert [m["type"] for m in lines] == ["ready"]
    # The shipped tool is found first, so the user's Homebrew folder is not added.
    assert path == os.pathsep.join([str(folder / "tools"), str(empty)])


@posix_only
def test_frozen_without_the_tool_reports_it(project, tmp_path):
    folder = tmp_path / "reader-sidecar"
    (folder / "tools").mkdir(parents=True)
    lines, _ = run_sidecar(project, tmp_path / "empty", tmp_path / "none", exe=folder / "reader-sidecar")
    assert lines[1:] == [{**MISSING, "bundled": True}]


# README


def test_readme_run_section_names_the_tool():
    text = (ROOT / "README.md").read_text(encoding="utf-8")
    [run] = re.findall(r"^## Run\n(.*?)(?=^## )", text, re.MULTILINE | re.DOTALL)
    for words in ("pdftoppm", "Poppler", "poppler-utils", "brew install poppler"):
        assert words in run, words
    assert re.search(r"\bview[^.]*\b(not|without)\b", run, re.IGNORECASE), "viewing PDFs does not need it"

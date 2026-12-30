"""A frozen sidecar puts its own `tools` folder first on the CLI's PATH (M8.3).

Interfaces chosen where the spec is silent, each with its reason:

- `tools` is beside the sidecar executable (`sys.executable`), because the spec
  puts it in the sidecar folder. It is not in `_internal` (`sys._MEIPASS`), which
  PyInstaller owns.
- No function is named here. The tests run the real `main.run()` with a stand-in
  CLI that records its PATH, so it does not matter whether the sidecar changes its
  own environment or passes `env` to the SDK.
- With an empty PATH the result is the folder alone. An empty entry would mean
  the project folder on Linux and macOS.

The stand-in is a script, so these tests need a POSIX system.
"""

import json
import os
import subprocess
import sys
import time
from pathlib import Path

import pytest

pytestmark = pytest.mark.skipif(sys.platform == "win32", reason="the stand-in CLI is a script")

FAKE_CLI = """#!{python} -I
import json, os, shutil
with open({record!r} + ".part", "w") as file:
    json.dump({{"PATH": os.environ.get("PATH"), "pdftoppm": shutil.which("pdftoppm")}}, file)
os.replace({record!r} + ".part", {record!r})
"""

# Sets what PyInstaller sets, then starts the sidecar as its entry point does.
DRIVER = """
import sys
frozen, exe, meipass, cli = sys.argv[1:]
sys.executable = exe
if frozen == "yes":
    sys.frozen = True
    sys._MEIPASS = meipass
from reader_sidecar import chats, main
if frozen == "no":
    # Unfrozen, the SDK would run the real CLI from its wheel.
    real = chats.ClaudeAgentOptions
    chats.ClaudeAgentOptions = lambda **options: real(**{**options, "cli_path": cli})
sys.exit(main.run())
"""


class Package:
    def __init__(self, root: Path):
        self.root = root
        self.folder = root / "with space" / "reader-sidecar"
        self.exe = self.folder / "reader-sidecar"
        self.internal = self.folder / "_internal"
        self.tools = self.folder / "tools"
        self.cli = self.internal / "claude_agent_sdk" / "_bundled" / "claude"
        self.record = root / "record.json"
        self.project = root / "project"
        self.project.mkdir()
        self.add(self.exe, "")
        self.add(self.cli, FAKE_CLI.format(python=sys.executable, record=str(self.record)))

    @staticmethod
    def add(path: Path, text: str = "#!/bin/sh\n") -> Path:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        path.chmod(0o755)
        return path

    def cli_environment(self, path: str, frozen: bool = True) -> dict:
        """What the CLI sees when the sidecar is started with this PATH."""
        script = [
            {"type": "open_project", "path": str(self.project), "seq": 1},
            {"type": "new_chat", "chat_id": "c1", "seq": 2},
            {"type": "prompt", "chat_id": "c1", "text": "hi", "context": None, "seq": 3},
        ]
        drop = ("ANTHROPIC_", "CLAUDE", "LD_LIBRARY_PATH")
        env = {key: value for key, value in os.environ.items() if not key.startswith(drop)}
        env.update(PATH=path, HOME=str(self.root), PYTHONPATH=os.pathsep.join(p for p in sys.path if p))
        proc = subprocess.Popen(
            [sys.executable, "-c", DRIVER, "yes" if frozen else "no", self.exe, self.internal, self.cli],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=env,
            cwd=self.project,
        )
        try:
            proc.stdin.write("".join(json.dumps(message) + "\n" for message in script))
            proc.stdin.flush()
            # The SDK waits a minute for an answer the stand-in never gives.
            end = time.monotonic() + 30
            while not self.record.is_file() and proc.poll() is None and time.monotonic() < end:
                time.sleep(0.05)
            out, log = proc.communicate(timeout=60)
        finally:
            proc.kill()
        assert self.record.is_file(), f"the CLI did not start: {out} {log[-3000:]}"
        return json.loads(self.record.read_text())


@pytest.fixture
def package(tmp_path) -> Package:
    return Package(tmp_path)


def assert_path_unchanged(seen: str, path: str) -> None:
    allowed = [path]
    if sys.platform == "darwin":
        # On macOS the check for a missing pdftoppm adds Homebrew's folders (M13.1).
        allowed.append(f"{path}:/opt/homebrew/bin:/usr/local/bin")
    assert seen in allowed


def test_frozen_cli_finds_the_shipped_pdftoppm_first(package):
    shipped = package.add(package.tools / "pdftoppm")
    other = package.add(package.root / "bin" / "pdftoppm").parent
    path = f"{other}{os.pathsep}/usr/bin"
    seen = package.cli_environment(path)
    assert seen["PATH"] == f"{package.tools}{os.pathsep}{path}"
    assert seen["pdftoppm"] == str(shipped)


def test_frozen_with_an_empty_path_adds_no_empty_entry(package):
    package.add(package.tools / "pdftoppm")
    assert package.cli_environment("")["PATH"] == str(package.tools)


def test_frozen_without_the_folder_changes_nothing(package):
    # `tools` inside _internal is not the sidecar's own folder.
    package.add(package.internal / "tools" / "pdftoppm")
    assert_path_unchanged(package.cli_environment("/opt/x:/usr/bin")["PATH"], "/opt/x:/usr/bin")


def test_a_file_named_tools_is_not_added(package):
    package.add(package.tools)
    assert_path_unchanged(package.cli_environment("/opt/x:/usr/bin")["PATH"], "/opt/x:/usr/bin")


def test_unfrozen_changes_nothing(package):
    package.add(package.tools / "pdftoppm")
    assert_path_unchanged(package.cli_environment("/opt/x:/usr/bin", frozen=False)["PATH"], "/opt/x:/usr/bin")

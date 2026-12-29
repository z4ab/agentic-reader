"""Where the sidecar finds the Claude CLI, frozen and unfrozen (M8.1).

Interfaces chosen where the spec is silent, each with its reason:

- `reader_sidecar.cli.bundled_cli_path() -> Path | None`. A function in its own
  module, because it can be tested without starting a client.
- Frozen (`sys.frozen` true): returns
  `<sys._MEIPASS>/claude_agent_sdk/_bundled/claude` (`claude.exe` when
  `sys.platform == "win32"`). This is the wheel's own layout, so the SDK's
  lookup and ours agree on one copy of a 250 MB file.
- Frozen with the file missing: still returns that path. The SDK then raises
  CLINotFoundError, which the app shows as `cli_missing`. Returning None would
  let the SDK silently run some other `claude` from PATH.
- Unfrozen: returns None, even if `sys._MEIPASS` is set. The SDK already finds
  the CLI in its wheel, so development behaviour does not change.
- `chats.chat_options()` calls it on every use and passes the result as
  `cli_path`. chat_options is the one place that makes ClaudeAgentOptions, and
  a value read at import time could not be tested in both modes.
- cli_path is always set when frozen, although the spec asks for it only if the
  SDK's lookup fails. That lookup is private and may change with an SDK update.
"""

import platform
import sys
from pathlib import Path

import pytest

from reader_sidecar.chats import chat_options


async def allow(*args):
    raise AssertionError("not called")


def resolve():
    from reader_sidecar.cli import bundled_cli_path

    return bundled_cli_path()


def options_cli_path(root: Path):
    return chat_options(root, None, allow).cli_path


@pytest.fixture
def freeze(monkeypatch):
    def apply(meipass: Path, os_name: str = "linux") -> None:
        monkeypatch.setattr(sys, "frozen", True, raising=False)
        monkeypatch.setattr(sys, "_MEIPASS", str(meipass), raising=False)
        monkeypatch.setattr(sys, "platform", os_name)
        system = {"linux": "Linux", "darwin": "Darwin", "win32": "Windows"}[os_name]
        monkeypatch.setattr(platform, "system", lambda: system)

    return apply


def add_cli(meipass: Path, name: str) -> Path:
    cli = meipass / "claude_agent_sdk" / "_bundled" / name
    cli.parent.mkdir(parents=True)
    cli.write_bytes(b"")
    cli.chmod(0o755)
    return cli


@pytest.mark.parametrize(
    ("os_name", "name"), [("linux", "claude"), ("darwin", "claude"), ("win32", "claude.exe")]
)
def test_frozen_uses_the_cli_in_the_bundle(freeze, tmp_path, os_name, name):
    meipass = tmp_path / "with space" / "_internal"
    cli = add_cli(meipass, name)
    freeze(meipass, os_name)
    assert resolve() == cli


def test_frozen_missing_cli_does_not_fall_back(freeze, tmp_path):
    freeze(tmp_path)
    assert resolve() == tmp_path / "claude_agent_sdk" / "_bundled" / "claude"


def test_unfrozen_leaves_the_lookup_to_the_sdk(monkeypatch, tmp_path):
    monkeypatch.delattr(sys, "frozen", raising=False)
    add_cli(tmp_path, "claude")
    monkeypatch.setattr(sys, "_MEIPASS", str(tmp_path), raising=False)
    assert resolve() is None


def test_frozen_chat_options_carry_the_path(freeze, tmp_path):
    first, second = tmp_path / "a", tmp_path / "b"
    for meipass in (first, second):
        cli = add_cli(meipass, "claude")
        freeze(meipass)
        path = options_cli_path(tmp_path)
        assert path is not None, "chat_options must set cli_path when frozen"
        assert Path(path) == cli


def test_unfrozen_chat_options_set_no_path(monkeypatch, tmp_path):
    monkeypatch.delattr(sys, "frozen", raising=False)
    assert options_cli_path(tmp_path) is None

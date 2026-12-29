"""Implementer tests for the system prompt file and for reading CLAUDE.md (M4.6).

Who can open the file, when it is deleted, and files that are not regular.
"""

import os
import signal
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

import pytest
from claude_agent_sdk import ProcessError

from reader_sidecar import instructions
from reader_sidecar.chats import PROMPT_FILE_ARG, chat_options
from reader_sidecar.instructions import project_instructions, remove_prompt_file, write_prompt_file
from reader_sidecar.prompts import READER_PROMPT
from test_chats import SESSION, Sidecar, delta, short_turn
from test_permissions import STOP, interruptible

posix_only = pytest.mark.skipif(sys.platform == "win32", reason="needs POSIX files and signals")


@pytest.fixture
def temp(tmp_path: Path, monkeypatch) -> Path:
    """An empty folder in place of the system's temporary folder."""
    path = tmp_path / "temp"
    path.mkdir()
    monkeypatch.setattr(tempfile, "tempdir", None)
    for name in ("TMPDIR", "TEMP", "TMP"):
        monkeypatch.setenv(name, str(path))
    return path


@pytest.fixture
def project(tmp_path: Path, temp: Path) -> Path:
    path = tmp_path / "project"
    path.mkdir()
    (path / "CLAUDE.md").write_text("Answer in French.")
    return path


def prompt_file(client) -> Path:
    return Path(client.options.extra_args[PROMPT_FILE_ARG])


# The file


def test_the_text_is_in_the_file_and_not_in_an_argument(project, temp):
    options = chat_options(project, None, None)
    path = Path(options.extra_args[PROMPT_FILE_ARG])
    assert path.is_absolute() and path.is_relative_to(temp)
    assert path.read_text(encoding="utf-8") == READER_PROMPT + project_instructions(project)
    # Both flags would send READER_PROMPT twice.
    assert options.system_prompt == {"type": "preset", "preset": "claude_code"}


def test_without_instructions_there_is_no_file(project, temp):
    (project / "CLAUDE.md").unlink()
    assert chat_options(project, None, None).extra_args == {}
    assert list(temp.iterdir()) == []


@posix_only
def test_only_the_user_can_open_the_file(temp):
    old = os.umask(0)
    try:
        path = write_prompt_file("text")
    finally:
        os.umask(old)
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    assert stat.S_IMODE(path.parent.stat().st_mode) == 0o700


def test_line_ends_are_kept_and_a_byte_order_mark_is_not(project, temp):
    (project / "CLAUDE.md").write_bytes(b"\xef\xbb\xbfOne.\r\nTwo.")
    path = write_prompt_file(project_instructions(project))
    assert path.read_bytes().endswith(b":\n\nOne.\r\nTwo.")


def test_a_failed_write_leaves_nothing(temp, monkeypatch):
    def full(*args):
        raise OSError(28, "No space left on device")

    monkeypatch.setattr(Path, "write_bytes", full)
    with pytest.raises(OSError):
        write_prompt_file("text")
    assert list(temp.iterdir()) == []


def test_removing_twice_is_fine(temp, caplog):
    path = write_prompt_file("text")
    remove_prompt_file(path)
    remove_prompt_file(path)
    assert list(temp.iterdir()) == []
    assert caplog.records == []


# When it is deleted


@pytest.mark.asyncio
async def test_it_lasts_as_long_as_the_chat(project, temp, tmp_path):
    other = tmp_path / "other"
    other.mkdir()
    async with Sidecar(short_turn(), short_turn()) as sc:
        sc.open(project)
        paths = [prompt_file(await sc.new_chat("c1")), prompt_file(await sc.resume_chat("c2", SESSION))]
        await sc.ask("c1")
        assert all(path.is_file() for path in paths) and paths[0] != paths[1]
        sc.open(other)
        await sc.new_chat("c3")
        assert list(temp.iterdir()) == []
        sc.open(project)
        await sc.new_chat("c4")
        assert len(list(temp.iterdir())) == 1
    assert list(temp.iterdir()) == []


@pytest.mark.asyncio
async def test_it_is_deleted_when_the_cli_crashes(project, temp):
    async with interruptible([ProcessError("gone", exit_code=1)]) as sc:
        sc.open(project)
        await sc.new_chat("c1")
        sc.prompt("c1")
        await sc.wait_for("error", "c1")
        assert list(temp.iterdir()) == []
        # The app reopens the chat, which writes a new file.
        assert prompt_file(await sc.resume_chat("c1", SESSION)).is_file()


@pytest.mark.asyncio
async def test_a_reconnect_after_an_interrupt_still_has_it(project, temp):
    async with interruptible([delta("Partial "), STOP, ProcessError("gone", exit_code=1)], short_turn()) as sc:
        sc.open(project)
        client = await sc.new_chat("c1")
        path, text = prompt_file(client), prompt_file(client).read_bytes()
        sc.prompt("c1")
        await sc.wait_for("text_delta", "c1")
        sc.send(type="interrupt", chat_id="c1")
        await sc.wait_for("error", "c1")
        assert prompt_file(client) == path and path.read_bytes() == text
        await sc.ask("c1")
        assert client.options.resume == SESSION


@posix_only
@pytest.mark.parametrize("stop", ["stdin closed", "SIGTERM"])
def test_the_process_leaves_nothing_behind(project, temp, stop):
    process = subprocess.Popen(
        [sys.executable, "-m", "reader_sidecar"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    try:
        # A chat starts no CLI before its first prompt.
        process.stdin.write(f'{{"type":"open_project","path":"{project}"}}\n{{"type":"new_chat","chat_id":"c1"}}\n')
        process.stdin.flush()
        assert "ready" in process.stdout.readline()
        assert "chat_started" in process.stdout.readline()
        assert len(list(temp.iterdir())) == 1
        if stop == "SIGTERM":
            process.send_signal(signal.SIGTERM)
        else:
            process.stdin.close()
        assert process.wait(10) == 0
    finally:
        process.kill()
        process.wait()
        process.stdout.close()
    assert list(temp.iterdir()) == []


# Files that are not regular


@posix_only
def test_a_device_is_not_opened(monkeypatch):
    # Only root can make a device in a folder, so this skips the check of the path.
    monkeypatch.setattr(os, "open", lambda *args: pytest.fail("the device was opened"))
    with pytest.raises(OSError, match="not a regular file"):
        instructions._read("/dev/zero")


@posix_only
def test_a_link_that_takes_the_place_of_the_file_is_not_followed(project, tmp_path, monkeypatch, caplog):
    path, real_open = project / "CLAUDE.md", os.open
    (tmp_path / "private.md").write_text("Secret rules.")

    def swap_then_open(name, flags, *rest):
        path.unlink()
        path.symlink_to(tmp_path / "private.md")
        return real_open(name, flags, *rest)

    monkeypatch.setattr(instructions.os, "open", swap_then_open)
    assert project_instructions(project) == ""
    assert "CLAUDE.md" in caplog.text and "Secret" not in caplog.text


@posix_only
def test_a_link_loop_adds_nothing(project, caplog):
    (project / "CLAUDE.md").unlink()
    (project / "CLAUDE.md").symlink_to("CLAUDE.md")
    assert project_instructions(project) == ""
    assert "CLAUDE.md" in caplog.text


@posix_only
def test_a_fifo_that_takes_the_place_of_the_file_does_not_block(project, monkeypatch):
    path = project / "CLAUDE.md"
    real_open = os.open

    def swap_then_open(name, flags, *rest):
        path.unlink()
        os.mkfifo(path)
        # Fail here, because a test cannot leave a blocked open().
        assert flags & os.O_NONBLOCK
        return real_open(name, flags, *rest)

    monkeypatch.setattr(instructions.os, "open", swap_then_open)
    assert project_instructions(project) == ""

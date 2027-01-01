"""Implementation tests for reader_sidecar/logs.py (M15.1)."""

import asyncio
import gc
import importlib
import logging
import pkgutil
import subprocess
import sys
from pathlib import Path

import pytest

import claude_agent_sdk
from claude_agent_sdk import CLIJSONDecodeError

import reader_sidecar
from reader_sidecar import chats  # noqa: F401  (it calls guard_logs)
from reader_sidecar.logs import _hide_text, safe_traceback

SECRET = "iVBORw0KGgoAAAA"


def test_every_sdk_logger_has_the_filter():
    """Fails when an SDK update adds a module that is imported later than guard_logs runs."""
    for module in pkgutil.walk_packages(claude_agent_sdk.__path__, "claude_agent_sdk."):
        importlib.import_module(module.name)
    names = [n for n in logging.root.manager.loggerDict if n.split(".")[0] == "claude_agent_sdk"]
    loggers = [logging.getLogger(n) for n in names if isinstance(logging.root.manager.loggerDict[n], logging.Logger)]
    assert len(loggers) > 5
    assert [log.name for log in loggers if _hide_text not in log.filters] == []


def test_an_sdk_line_keeps_its_place_numbers_and_error_type(caplog):
    caplog.set_level(logging.DEBUG)
    log = logging.getLogger("claude_agent_sdk._internal.query")
    try:
        raise CLIJSONDecodeError(SECRET, ValueError(SECRET))
    except CLIJSONDecodeError as exc:
        log.error(f"Fatal: {exc}")
        log.debug("Skipped %d lines: %s", 3, SECRET, exc_info=True)
    assert SECRET not in caplog.text
    first, second = [record.getMessage() for record in caplog.records]
    assert first.startswith("[text withheld] (test_log_guard.py:") and first.endswith(", CLIJSONDecodeError)")
    assert second.startswith("Skipped 3 lines: [text withheld] (test_log_guard.py:")
    assert "in test_an_sdk_line_keeps_its_place" in caplog.text


def test_a_traceback_names_the_causes_without_their_text():
    try:
        try:
            raise ValueError(SECRET)
        except ValueError as exc:
            raise RuntimeError(SECRET) from exc
    except RuntimeError as exc:
        text = safe_traceback(exc)
    assert SECRET not in text
    assert "RuntimeError" in text and text.endswith("ValueError")
    assert text.count("test_log_guard.py") == 2


def test_a_group_names_its_inner_types():
    inner = ExceptionGroup(SECRET, [KeyError(SECRET), OSError(SECRET)])
    text = safe_traceback(ExceptionGroup(SECRET, [ValueError(SECRET), inner]))
    assert text == "ExceptionGroup(ValueError, ExceptionGroup(KeyError, OSError))"


class Unprintable(int):
    def __str__(self) -> str:
        raise RuntimeError(SECRET)


@pytest.mark.parametrize(
    "args",
    [("%d lines", SECRET), ("%s", 1, 2), ("%s", Unprintable(1)), ("%s and %s", 1), ("%q", 1)],
    ids=["wrong type", "too many", "unprintable", "too few", "bad format"],
)
def test_a_line_that_cannot_be_formatted_does_not_raise(caplog, args):
    caplog.set_level(logging.DEBUG)
    logging.getLogger("claude_agent_sdk._internal.query").debug(*args)
    [record] = caplog.records
    assert record.getMessage().startswith("[text withheld] (test_log_guard.py:")


class MultiLine(Exception):
    def __repr__(self) -> str:
        return f"first\n{SECRET}"


@pytest.mark.parametrize("error", [ValueError(SECRET), MultiLine()], ids=["one line", "more lines"])
def test_asyncio_does_not_quote_the_exception_of_a_task(caplog, error):
    async def fail() -> None:
        raise error

    async def main() -> None:
        task = asyncio.create_task(fail(), name="reply c1")
        await asyncio.wait([task])
        del task
        gc.collect()

    asyncio.run(main())
    error.__traceback__ = None
    [record] = [r for r in caplog.records if r.name == "asyncio" and r.levelno == logging.ERROR]
    assert "never retrieved" in record.getMessage() and "reply c1" in record.getMessage()
    assert SECRET not in caplog.text
    assert "in fail" in caplog.text and type(error).__name__ in caplog.text


def test_asyncio_does_not_quote_a_result(caplog):
    async def main() -> None:
        future = asyncio.get_running_loop().create_future()
        future.set_result(SECRET)
        asyncio.get_running_loop().call_exception_handler({"message": "Odd.", "future": future})

    asyncio.run(main())
    [record] = [r for r in caplog.records if r.levelno == logging.ERROR]
    assert record.getMessage() == "Odd.\nfuture: <Future finished result=[text withheld]"
    assert SECRET not in caplog.text


def test_the_last_error_of_the_process_is_logged_without_its_texts():
    """As when the app closes stdout while a reply fails on a broken line."""
    code = f"""
import sys
from claude_agent_sdk import CLIJSONDecodeError
from reader_sidecar import main

async def fail(stdin, stdout):
    try:
        raise CLIJSONDecodeError("{SECRET}", ValueError("{SECRET}"))
    except CLIJSONDecodeError:
        raise BrokenPipeError("{SECRET}")

main._main = fail
sys.exit(main.run())
"""
    root = str(Path(reader_sidecar.__file__).resolve().parents[1])
    process = subprocess.run(
        [sys.executable, "-c", f"import sys; sys.path.insert(0, {root!r})\n{code}"],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=30,
    )
    log = process.stderr.replace(f'"{SECRET}"', "")  # A traceback can show the lines of `code`.
    assert process.returncode == 1
    assert "sidecar stopped on an error" in log and "in fail" in log
    assert "BrokenPipeError" in log and "CLIJSONDecodeError" in log
    assert SECRET not in log

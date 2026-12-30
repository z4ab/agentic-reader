"""Keeps the text that the Agent SDK quotes from the CLI out of the log.

Broken CLI output can hold the user's page image or files. The SDK puts pieces
of it in its log lines and in the text of its exceptions.
"""

import logging
import re
import sys
import traceback
from typing import Any

SDK = "claude_agent_sdk"
WITHHELD = "[text withheld]"
# In the repr of a finished task or future, which asyncio logs. A repr can hold
# line breaks, so all that follows goes.
_OUTCOME = re.compile(r"\b(exception|result)=.*", re.DOTALL)


def _type_name(exc: BaseException) -> str:
    """The type of `exc`, and in brackets the types in an exception group."""
    name = type(exc).__name__
    if isinstance(exc, BaseExceptionGroup):
        name += f"({', '.join(_type_name(inner) for inner in exc.exceptions)})"
    return name


def safe_traceback(exc: BaseException) -> str:
    """The traceback of `exc` and its causes with each exception's type in place of its text."""
    parts: list[str] = []
    seen: set[int] = set()
    current: BaseException | None = exc
    while current is not None and id(current) not in seen:
        seen.add(id(current))
        frames = "".join(traceback.format_tb(current.__traceback__))
        parts.append(f"{frames}{_type_name(current)}")
        current = current.__cause__ or (None if current.__suppress_context__ else current.__context__)
    return "\nwhile handling or caused by:\n".join(parts)


def _hide_exception(record: logging.LogRecord) -> bool:
    if record.exc_info and record.exc_info[1] is not None:
        try:
            text = safe_traceback(record.exc_info[1])
        except Exception:
            text = WITHHELD
        record.exc_text = text  # What a formatter prints.
        record.exc_info = None
    return True


def _hide_outcome(record: logging.LogRecord) -> bool:
    """For asyncio, which quotes the exception or the result of a task."""
    try:
        text = _OUTCOME.sub(rf"\1={WITHHELD}", record.getMessage())
    except Exception:
        text = WITHHELD
    record.msg, record.args = text, None
    return _hide_exception(record)


def _hide_text(record: logging.LogRecord) -> bool:
    """Keep the constant part of the line, the numbers, the place and the type of the error.

    A line without arguments may be an f-string, so nothing in it is known to
    be constant. A failure here would end the SDK's reader, and the chat with it.
    """
    args: Any = record.args
    text = WITHHELD
    if args and isinstance(args, tuple):
        record.args = tuple(arg if isinstance(arg, (int, float)) else WITHHELD for arg in args)
        try:
            text = record.getMessage()
        except Exception:
            pass  # Such as a wrong number of arguments.
    place = f"{record.filename}:{record.lineno}"
    error = sys.exc_info()[0]
    record.msg = f"{text} ({place}{', ' + error.__name__ if error else ''})"
    record.args = None
    return _hide_exception(record)


def guard_logs() -> None:
    """Filter what the SDK and asyncio log, at every level. Call it after the SDK's import.

    A filter does not apply to child loggers, so each logger gets it.
    """
    for name in list(logging.root.manager.loggerDict):
        if name == SDK or name.startswith(SDK + "."):
            logging.getLogger(name).addFilter(_hide_text)
    # It logs a task that failed unseen, with its exception and traceback.
    logging.getLogger("asyncio").addFilter(_hide_outcome)

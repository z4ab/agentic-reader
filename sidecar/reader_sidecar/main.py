"""The reader-sidecar entry point: read app messages from stdin and route them."""

import asyncio
import logging
import os
import signal
import sys
import threading
from typing import Any, BinaryIO, Callable

from claude_agent_sdk import ClaudeSDKClient

from . import __version__, pdf_tools
from .chats import ChatError, Chats, ClientFactory
from .cli import add_tools_to_path, is_frozen, restore_library_path
from .io import READER_THREAD, Writer, setup_streams, start_reader
from .logs import safe_traceback
from .protocol import (
    ChatStarted,
    Error,
    Interrupt,
    NewChat,
    OpenProject,
    PdfTools,
    PermissionReply,
    Prompt,
    ProtocolError,
    Ready,
    ResumeChat,
    decode,
)

LOG_ENV = "READER_SIDECAR_LOG"

log = logging.getLogger(__name__)


class Router:
    """One handler per inbound message type.

    `factory` makes each chat's client. Tests pass a fake.
    """

    def __init__(self, writer: Writer, factory: ClientFactory = ClaudeSDKClient) -> None:
        self._writer = writer
        self._chats = Chats(writer, factory)
        # What the app believes. It assumes the tool is there until told.
        self._pdf_tools_available = True

    async def open_project(self, msg: OpenProject) -> None:
        await self._chats.open_project(msg.path)
        await self._report_pdf_tools()

    async def prompt(self, msg: Prompt) -> None:
        await self._report_pdf_tools()
        self._chats.prompt(msg.chat_id, msg.text, msg.context, msg.seq, msg.image)

    async def new_chat(self, msg: NewChat) -> None:
        self._chats.add(msg.chat_id, session_id=None)
        await self._writer.send(ChatStarted(chat_id=msg.chat_id, session_id=None))

    async def resume_chat(self, msg: ResumeChat) -> None:
        self._chats.add(msg.chat_id, session_id=msg.session_id)
        await self._writer.send(ChatStarted(chat_id=msg.chat_id, session_id=msg.session_id))

    async def interrupt(self, msg: Interrupt) -> None:
        await self._chats.interrupt(msg.chat_id)

    async def permission_reply(self, msg: PermissionReply) -> None:
        self._chats.permission_reply(msg.req_id, msg.allow)

    async def _report_pdf_tools(self) -> None:
        """Tell the app when `pdftoppm` went missing or came back."""
        available = pdf_tools.ensure_available()
        if available != self._pdf_tools_available:
            self._pdf_tools_available = available
            await self._writer.send(PdfTools(available=available, bundled=is_frozen()))

    async def close(self) -> None:
        """Close all chats and their CLI processes.

        This is the only cleanup. After SIGTERM, run() exits with os._exit,
        which skips atexit handlers.
        """
        await self._chats.close()


async def serve(stdin: BinaryIO, writer: Writer, router: Any) -> int:
    """Send `ready`, then handle stdin lines until EOF. Returns the exit code.

    Each line is handled to completion before the next. `router.close()` runs
    on EOF and when the loop is cancelled.
    """
    lines: asyncio.Queue[bytes] = asyncio.Queue()
    await writer.send(Ready(version=__version__))
    start_reader(stdin, asyncio.get_running_loop(), lines)
    try:
        while line := await lines.get():
            await _handle(line, writer, router)
        log.info("stdin closed")
    finally:
        await router.close()
    return 0


async def _handle(line: bytes, writer: Writer, router: Any) -> None:
    try:
        msg = decode(line.decode("utf-8"))
    except ProtocolError as exc:
        await writer.send(Error(kind="protocol", message=str(exc), seq=exc.seq))
        return
    except (ValueError, RecursionError) as exc:
        # Not UTF-8, an integer too long to convert, or nesting too deep.
        await writer.send(Error(kind="protocol", message=f"invalid line: {exc}"))
        return

    try:
        await getattr(router, msg.type)(msg)
    except ChatError as exc:
        await writer.send(
            Error(chat_id=getattr(msg, "chat_id", None), kind=exc.kind, message=str(exc), seq=msg.seq)
        )
    except Exception as exc:
        log.error("%s handler failed\n%s", msg.type, safe_traceback(exc))
        await writer.send(
            Error(
                chat_id=getattr(msg, "chat_id", None),
                kind="internal",
                message=f"{msg.type} failed",
                seq=msg.seq,
            )
        )


def _setup_logging() -> None:
    name = os.environ.get(LOG_ENV, "INFO").strip().upper()
    level = logging.getLevelNamesMapping().get(name)
    logging.basicConfig(
        stream=sys.stderr,
        level=logging.INFO if level is None else level,
        format="%(asctime)s %(levelname)s %(name)s: %(message)s",
    )
    if level is None:
        log.warning("%s=%r is not a log level, using INFO", LOG_ENV, name)


def _on_sigterm(loop: asyncio.AbstractEventLoop, callback: Callable[[], None]) -> None:
    try:
        loop.add_signal_handler(signal.SIGTERM, callback)
    except NotImplementedError:  # Windows event loops
        signal.signal(signal.SIGTERM, lambda signum, frame: loop.call_soon_threadsafe(callback))


async def _main(stdin: BinaryIO, stdout: BinaryIO) -> int:
    writer = Writer(stdout)
    task = asyncio.create_task(serve(stdin, writer, Router(writer)))

    def terminate() -> None:
        # A second SIGTERM must not interrupt router.close().
        if not task.cancelling():
            log.info("SIGTERM received")
            task.cancel()

    _on_sigterm(asyncio.get_running_loop(), terminate)
    try:
        return await task
    except asyncio.CancelledError:
        current = asyncio.current_task()
        if current is not None and current.cancelling():
            raise
        return 0


def run() -> int:
    """Console script `reader-sidecar`. Returns the process exit code."""
    restore_library_path()
    add_tools_to_path()
    setup_streams(sys.stdin, sys.stdout)
    _setup_logging()
    code = 1
    try:
        code = asyncio.run(_main(sys.stdin.buffer, sys.stdout.buffer))
    except Exception as exc:
        # Such as BrokenPipeError when the app closed stdout.
        log.error("sidecar stopped on an error\n%s", safe_traceback(exc))
    finally:
        if any(thread.name == READER_THREAD for thread in threading.enumerate()):
            # After SIGTERM or an error the reader thread is still in readline
            # and holds the lock of sys.stdin.buffer. Interpreter shutdown
            # would abort when it closes stdin, so skip it. Writer and the log
            # handler flush per line.
            logging.shutdown()
            os._exit(code)
    return code

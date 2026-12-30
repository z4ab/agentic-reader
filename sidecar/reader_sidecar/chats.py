"""Chat sessions on the Claude Agent SDK, one client per chat.

`Chats` holds the open project and its chats. Each `Chat` owns one client and
runs each reply in its own asyncio task, so the stdin loop keeps reading while
a reply streams.
"""

import asyncio
import base64
import json
import logging
import math
import os
import re
from collections.abc import AsyncIterable, AsyncIterator, Callable, Iterator
from pathlib import Path
from typing import Any

from claude_agent_sdk import (
    AssistantMessage,
    ClaudeAgentOptions,
    RateLimitEvent,
    ResultMessage,
    StreamEvent,
    ToolUseBlock,
)
from claude_agent_sdk.types import CanUseTool, SystemPromptPreset

from .cli import bundled_cli_path
from .context import build_prefix, disarm_mentions
from .errors import CRASH_TYPES, SESSION_MISSING, error_kind, error_message, redact, turn_kind, turn_message
from .instructions import project_instructions, remove_prompt_file, write_prompt_file
from .io import Writer
from .logs import guard_logs, safe_traceback
from .permissions import Permissions
from .prompts import READER_PROMPT
from .protocol import Context, Error, Outbound, RateLimits, Result, TextDelta, ToolUse

MODEL_ENV = "READER_MODEL"
READ_ONLY_TOOLS = ["Read", "Glob", "Grep"]
# Without ToolSearch the CLI sends every connector tool's definition in full.
READER_TOOLS = [*READ_ONLY_TOOLS, "Bash", "Edit", "Write", "WebFetch", "WebSearch", "ToolSearch"]
# The CLI approves some commands and hosts itself, such as `git status`, which runs
# the programs named in the folder's git config. An ask rule makes them all ask.
ASK_TOOLS = [tool for tool in READER_TOOLS if tool not in (*READ_ONLY_TOOLS, "ToolSearch")]
# What the CLI must not do by itself, whatever the user's environment says.
GUARD_ENV = {
    "CLAUDE_CODE_DISABLE_GIT_INSTRUCTIONS": "1",  # running git when a chat starts
    "CLAUDE_CODE_DISABLE_CRON": "1",  # sending the folder's scheduled prompts
    # Reading the memory folder that the folder's settings name, even with no setting sources.
    "CLAUDE_CODE_DISABLE_AUTO_MEMORY": "1",
}
# The CLI also takes a path or a URL as the session to resume.
SESSION_ID = re.compile(r"[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}")
CACHE_TTL_ENV = "CLAUDE_CODE_PROMPT_CACHE_TTL"
USER_CACHE_ENVS = (CACHE_TTL_ENV, "FORCE_PROMPT_CACHING_5M", "DISABLE_PROMPT_CACHING")
PROMPT_FILE_ARG = "append-system-prompt-file"
MAX_INPUT_CHARS = 500
TRUNCATED = " [truncated]"
MAX_IMAGE_CHARS = 5_000_000  # of base64 text
# The longest line of CLI output. The result of reading an image passes the SDK's 1 MiB.
MAX_LINE_CHARS = 32 * 1024 * 1024
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
COST_TIMEOUT = 2.0  # seconds
TOTAL_COST = re.compile(r"Total cost:\s+\$(\d+(?:\.\d+)?)")

ClientFactory = Callable[[ClaudeAgentOptions], Any]
"""Makes a client from options. claude_agent_sdk.ClaudeSDKClient in production."""

Query = str | AsyncIterable[dict[str, Any]]
"""What ClaudeSDKClient.query takes: the text, or the messages when there is an image."""

log = logging.getLogger(__name__)
guard_logs()


class ChatError(Exception):
    """A request the sidecar refuses. `kind` is the protocol error kind."""

    def __init__(self, kind: str, message: str) -> None:
        super().__init__(message)
        self.kind = kind


def cache_env() -> dict[str, str]:
    """Asks the CLI for the 1-hour cache, unless the user set the cache up themselves.

    A reading pause often outlasts the 5-minute cache. options.env overrides
    the inherited environment, so the user's variables are checked here.
    """
    if any(os.environ.get(name) for name in USER_CACHE_ENVS):
        return {}
    return {CACHE_TTL_ENV: "1h"}


def chat_options(root: Path, session_id: str | None, can_use_tool: CanUseTool) -> ClaudeAgentOptions:
    """Options for a chat in `root`. `session_id` resumes a saved session.

    The CLI runs READ_ONLY_TOOLS without asking and awaits `can_use_tool`
    for every other tool. ASK_TOOLS ask even for what the CLI finds harmless.
    Only READER_TOOLS and no skills are in the prompt, which keeps each request
    small. The tools, system prompt and model must not vary within a chat,
    because a change to them discards the prompt cache.

    The CLI loads no settings, because those in a PDF folder can run commands,
    allow tools and redirect the login. Only the text of its CLAUDE.md is used.
    That text goes to the CLI in a file, which the caller must delete with
    `drop_prompt_file`.
    """
    system_prompt: SystemPromptPreset = {"type": "preset", "preset": "claude_code"}
    extra_args: dict[str, str | None] = {}
    instructions = project_instructions(root)
    if instructions:
        extra_args[PROMPT_FILE_ARG] = str(write_prompt_file(READER_PROMPT + instructions))
    else:
        system_prompt["append"] = READER_PROMPT
    return ClaudeAgentOptions(
        cwd=root,
        cli_path=bundled_cli_path(),
        setting_sources=[],
        settings=json.dumps({"permissions": {"ask": ASK_TOOLS}}),
        system_prompt=system_prompt,
        extra_args=extra_args,
        include_partial_messages=True,
        tools=list(READER_TOOLS),
        allowed_tools=list(READ_ONLY_TOOLS),
        permission_mode="default",
        skills=[],
        env=cache_env() | GUARD_ENV,
        can_use_tool=can_use_tool,
        max_buffer_size=MAX_LINE_CHARS,
        resume=session_id,
        model=os.environ.get(MODEL_ENV) or None,
    )


def drop_prompt_file(options: ClaudeAgentOptions) -> None:
    """Delete the system prompt file of a chat that will not connect again."""
    path = options.extra_args.get(PROMPT_FILE_ARG)
    if path is not None:
        remove_prompt_file(Path(path))


def truncate_input(tool_input: dict[str, Any]) -> dict[str, Any]:
    """Cut top-level string values longer than MAX_INPUT_CHARS."""
    return {
        key: value[:MAX_INPUT_CHARS] + TRUNCATED
        if isinstance(value, str) and len(value) > MAX_INPUT_CHARS
        else value
        for key, value in tool_input.items()
    }


def check_image(image: Any) -> None:
    """Raise ChatError unless `image` is a PNG file as base64. The message holds none of its data."""
    if not isinstance(image, str):
        raise ChatError("image", "the image is not a string")
    if len(image) > MAX_IMAGE_CHARS:
        raise ChatError("image", "the image is too large")
    try:
        data = base64.b64decode(image, validate=True)
    except ValueError:
        raise ChatError("image", "the image is not valid base64") from None
    if not data.startswith(PNG_SIGNATURE):
        raise ChatError("image", "the image is not a PNG file")


async def image_message(image: str, text: str) -> AsyncIterator[dict[str, Any]]:
    """The one user message of a prompt with an image, which a string query cannot hold."""
    source = {"type": "base64", "media_type": "image/png", "data": image}
    content = [{"type": "image", "source": source}, {"type": "text", "text": text}]
    yield {"type": "user", "message": {"role": "user", "content": content}, "parent_tool_use_id": None}


def is_number(value: Any) -> bool:
    """Whether `value` is a finite JSON number. A bool is not one."""
    if isinstance(value, float):
        return math.isfinite(value)
    return isinstance(value, int) and not isinstance(value, bool)


def usage_window(window: Any) -> dict[str, Any] | None:
    """The protocol form of one unifiedWindows entry, or None when a value is missing or bad."""
    if not isinstance(window, dict):
        return None
    utilization, resets_at = window.get("utilization"), window.get("resetsAt")
    if not is_number(utilization) or not is_number(resets_at):
        return None
    return {"utilization": utilization, "resets_at": int(resets_at)}


def rate_limits(raw: dict[str, Any]) -> RateLimits | None:
    """The subscription usage in a raw rate_limit_info, or None when it has none.

    `unifiedWindows` is undocumented, so any shape is accepted. The SDK's own
    utilization field is not used: the CLI leaves it out.
    """
    windows = raw.get("unifiedWindows")
    if not isinstance(windows, dict):
        return None
    five_hour = usage_window(windows.get("five_hour"))
    seven_day = usage_window(windows.get("seven_day"))
    if five_hour is None and seven_day is None:
        return None
    return RateLimits(five_hour=five_hour, seven_day=seven_day)


async def session_cost(client: Any) -> float | None:
    """The chat's total cost that the CLI starts from, or None when it does not say.

    A resumed CLI goes on from the total it last saved, which can be older
    than the last one it reported. Only the CLI knows it. ClaudeSDKClient has
    no public method for this request, so it goes through the private `_query`.
    The CLI answers without a network call. The text has 4 decimals up to
    $0.50 and 2 above.
    """
    try:
        async with asyncio.timeout(COST_TIMEOUT):
            answer = await client._query._send_control_request({"subtype": "get_session_cost"})
        return float(TOTAL_COST.search(answer["text"])[1])
    except Exception as exc:
        # Any failure is fine here: the reply matters more than its cost.
        log.warning("the CLI did not give its total cost: %s", type(exc).__name__)
        return None


def to_outbound(chat_id: str, message: Any, cost_usd: float = 0.0) -> Iterator[Outbound]:
    """The protocol messages for one SDK message. Most SDK messages map to none.

    `cost_usd` is the cost of the reply that a ResultMessage ends.

    Reply text comes only from stream events. The TextBlocks of an
    AssistantMessage repeat text that already streamed.
    """
    if isinstance(message, StreamEvent):
        event = message.event
        delta = event.get("delta") if event.get("type") == "content_block_delta" else None
        if isinstance(delta, dict) and delta.get("type") == "text_delta":
            yield TextDelta(chat_id=chat_id, text=delta.get("text", ""))
    elif isinstance(message, AssistantMessage):
        for block in message.content:
            if isinstance(block, ToolUseBlock):
                yield ToolUse(chat_id=chat_id, name=block.name, input=truncate_input(block.input))
    elif isinstance(message, ResultMessage):
        yield Result(
            chat_id=chat_id,
            session_id=message.session_id,
            usage=message.usage or {},
            cost_usd=cost_usd,
        )
    elif isinstance(message, RateLimitEvent):
        limits = rate_limits(message.rate_limit_info.raw)
        if limits is not None:
            yield limits


class Chat:
    """One chat: a client and at most one running reply.

    The client connects at the first prompt, so a chat that is never used
    never starts the CLI.
    """

    def __init__(self, chat_id: str, client: Any, writer: Writer, on_crash: Callable[["Chat"], None]) -> None:
        self.chat_id = chat_id
        self.client = client
        self._writer = writer
        self._on_crash = on_crash
        self._connected = False
        self._interrupted = False
        self._reply: asyncio.Task[None] | None = None
        # The newest session_id the CLI reported, for a reconnect.
        self._session_id: str | None = None
        # The CLI's running total, which its next result is compared with.
        self._total_cost = 0.0

    @property
    def busy(self) -> bool:
        return self._reply is not None and not self._reply.done()

    def start_reply(self, query: Query, seq: int | None) -> None:
        self._reply = asyncio.create_task(self._run_reply(query, seq), name=f"reply {self.chat_id}")

    async def _run_reply(self, query: Query, seq: int | None) -> None:
        try:
            await self._reply_once(query, seq)
        finally:
            self._interrupted = False

    async def _reply_once(self, query: Query, seq: int | None) -> None:
        failure: str | None = None
        produced = False  # a text_delta or tool_use was sent
        try:
            if not self._connected:
                await self.client.connect()
                restored = await session_cost(self.client)
                if restored is not None:
                    self._total_cost = restored
                # Set last, so an interrupt until here only stops the query.
                self._connected = True
            if self._interrupted:
                # Interrupted while connecting, so the query is never sent.
                await self._send_error("reply interrupted", seq, kind="interrupted")
                return
            await self.client.query(query)
            ended = False
            async for message in self.client.receive_response():
                session_id = getattr(message, "session_id", None)
                if isinstance(session_id, str) and session_id:
                    self._session_id = session_id
                cost = self._reply_cost(message) if isinstance(message, ResultMessage) else 0.0
                failure = failure or turn_kind(message)
                if isinstance(message, ResultMessage) and failure is not None:
                    reported = message.is_error and not (self._interrupted and failure == "result")
                    # A rejected rate limit (or an auth failure) can end with a
                    # plain result. With no reply at all, the turn still failed.
                    silent = not message.is_error and not produced and not self._interrupted
                    if reported or silent:
                        log.error("chat %s: reply failed with an error result, kind %s", self.chat_id, failure)
                        gone = failure == SESSION_MISSING
                        if gone:
                            self._on_crash(self)
                        await self._send_error(turn_message(failure, message), seq, kind=failure)
                        if gone:
                            await self._disconnect_closed()
                        return
                for out in to_outbound(self.chat_id, message, cost):
                    await self._writer.send(out)
                    produced = produced or isinstance(out, (TextDelta, ToolUse))
                ended = isinstance(message, ResultMessage)
        except Exception as exc:
            if self._interrupted:
                log.info("chat %s: reply raised %s after an interrupt", self.chat_id, type(exc).__name__)
                if isinstance(exc, CRASH_TYPES):
                    await self._drop_connection()
                await self._send_error("reply interrupted", seq, kind="interrupted")
                return
            await self._fail(exc, seq)
            return
        if not ended:
            if self._interrupted:
                await self._send_error("reply interrupted", seq, kind="interrupted")
                return
            log.error("chat %s: reply ended without a result", self.chat_id)
            if failure is not None:
                await self._send_error(turn_message(failure, None), seq, kind=failure)
            else:
                await self._send_error("reply ended without a result", seq)

    def _reply_cost(self, message: ResultMessage) -> float:
        """The cost of the reply that `message` ends. Moves the total on, so call it once per result."""
        if message.total_cost_usd is None:
            return 0.0
        cost = max(0.0, message.total_cost_usd - self._total_cost)
        self._total_cost = message.total_cost_usd
        return cost

    async def _fail(self, exc: Exception, seq: int | None) -> None:
        """Send the error for `exc`. A chat whose CLI is gone leaves the registry first.

        The log and the message hold no environment values and no SDK text.
        """
        kind = error_kind(exc)
        message = error_message(exc, kind)
        log.error(
            "chat %s: reply failed, kind %s: %s\n%s", self.chat_id, kind, message, redact(safe_traceback(exc))
        )
        crashed = isinstance(exc, CRASH_TYPES)
        if crashed:
            self._on_crash(self)
        await self._send_error(message, seq, kind=kind)
        if crashed:
            await self._disconnect_closed()

    async def _disconnect_closed(self) -> None:
        """Disconnect the client of a chat that has left the registry."""
        try:
            await self.client.disconnect()
        except Exception as close_exc:
            log.info("chat %s: disconnect after a crash raised %s", self.chat_id, type(close_exc).__name__)

    async def _drop_connection(self) -> None:
        """Forget a CLI that died after an interrupt.

        The chat stays open. Its next prompt connects a new CLI process that
        resumes the session, so the user's next message is not lost.
        """
        self._connected = False
        if self._session_id:
            self.client.options.resume = self._session_id
        try:
            await self.client.disconnect()
        except Exception as close_exc:
            log.info("chat %s: disconnect after an interrupt raised %s", self.chat_id, type(close_exc).__name__)

    async def _send_error(self, message: str, seq: int | None, kind: str = "internal") -> None:
        await self._writer.send(Error(chat_id=self.chat_id, kind=kind, message=message, seq=seq))

    async def interrupt(self) -> None:
        """Ask the CLI to stop the running reply. Does nothing when idle.

        The reply task keeps running and ends with the CLI's result, or with
        an `interrupted` error if the SDK raises. While the client is still
        connecting, only the flag is set, and the reply stops before its query.
        """
        if not self.busy:
            log.info("chat %s: interrupt with no running reply", self.chat_id)
            return
        self._interrupted = True
        if self._connected:
            await self.client.interrupt()

    async def close(self) -> None:
        """Stop the running reply, then disconnect the client and its CLI."""
        if self.busy:
            self._reply.cancel()
            await asyncio.wait([self._reply])
        await self.client.disconnect()


class Chats:
    """The open project and its chats, keyed by the app's chat_id."""

    def __init__(self, writer: Writer, factory: ClientFactory) -> None:
        self._writer = writer
        self._factory = factory
        self._root: Path | None = None
        self._chats: dict[str, Chat] = {}
        self._permissions = Permissions(writer)

    async def open_project(self, path: str) -> None:
        """Make `path` the project. A different project closes every chat."""
        root = Path(path).resolve()
        if root != self._root:
            await self.close()
            self._root = root
            log.info("project: %s", root)

    def add(self, chat_id: str, session_id: str | None) -> None:
        """Create the chat's client. `session_id` resumes a saved session."""
        if self._root is None:
            raise ChatError("no_project", "no project is open")
        if chat_id in self._chats:
            raise ChatError("chat_exists", "chat is already open")
        if session_id is not None and not SESSION_ID.fullmatch(session_id):
            log.warning("chat %s: the session_id is not a UUID", chat_id)
            raise ChatError(SESSION_MISSING, "the saved session was not found")
        options = chat_options(self._root, session_id, self._permissions.handler(chat_id))
        client = self._factory(options)
        self._chats[chat_id] = Chat(chat_id, client, self._writer, self._forget)

    def _forget(self, chat: Chat) -> None:
        """Drop a crashed chat so resume_chat can recreate its chat_id."""
        if self._chats.get(chat.chat_id) is chat:
            del self._chats[chat.chat_id]
            self._permissions.deny_chat(chat.chat_id)
            drop_prompt_file(chat.client.options)
            log.info("chat %s: removed after its CLI failed", chat.chat_id)

    def prompt(
        self, chat_id: str, text: str, context: Context | None, seq: int | None, image: str | None = None
    ) -> None:
        """Start a reply in the background. Raises ChatError if the chat cannot take it.

        The query is the reader_context block for `context`, then `text`.
        No `@` in it attaches a file. `image` goes before it in the same message.
        """
        chat = self._get(chat_id)
        if chat.busy:
            raise ChatError("busy", "chat is busy")
        if image is not None:
            check_image(image)
        prefix = build_prefix(context, self._root)
        if prefix:
            # DEBUG only: the block holds what the user is reading.
            log.debug("chat %s: reader context\n%s", chat_id, prefix.rstrip("\n"))
        query = disarm_mentions(prefix + text)
        chat.start_reply(query if image is None else image_message(image, query), seq)

    async def interrupt(self, chat_id: str) -> None:
        await self._get(chat_id).interrupt()

    def permission_reply(self, req_id: str, allow: Any) -> None:
        self._permissions.reply(req_id, allow)

    def _get(self, chat_id: str) -> Chat:
        chat = self._chats.get(chat_id)
        if chat is None:
            raise ChatError("unknown_chat", "chat is not open")
        return chat

    async def close(self) -> None:
        """Deny the pending permission requests of every chat, then close and forget it."""
        chats = list(self._chats.values())
        self._chats.clear()
        for chat in chats:
            self._permissions.deny_chat(chat.chat_id)
            # Before the disconnect, which can outlast the app's patience.
            drop_prompt_file(chat.client.options)
        log.debug("closing %d chats", len(chats))
        outcomes = await asyncio.gather(*(chat.close() for chat in chats), return_exceptions=True)
        for chat, outcome in zip(chats, outcomes):
            if isinstance(outcome, Exception):
                log.error("chat %s: close failed\n%s", chat.chat_id, safe_traceback(outcome))

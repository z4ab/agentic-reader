"""The project's CLAUDE.md, and the file that passes the system prompt to the CLI.

The sidecar reads CLAUDE.md itself, because the CLI would also act on the
settings in the folder: its hooks, permissions, servers and environment.
"""

import logging
import os
import shutil
import stat
import tempfile
from pathlib import Path

NAME = "CLAUDE.md"
MAX_CHARS = 40_000
# A UTF-8 character takes at most 4 bytes. One more shows that the file is longer,
# and the last one makes up for a byte order mark.
MAX_BYTES = 4 * (MAX_CHARS + 2)
HEADING = f"\n# Project instructions\n\nFrom {NAME} in the project folder:\n\n"
CUT = f"\n\n[truncated: {NAME} has more than {MAX_CHARS} characters]\n"
# Without O_NONBLOCK, opening a FIFO waits for a writer. O_NOFOLLOW refuses a link
# that took the place of the resolved file. Windows lacks these flags.
_OPEN_FLAGS = getattr(os, "O_NONBLOCK", 0) | getattr(os, "O_NOCTTY", 0) | getattr(os, "O_NOFOLLOW", 0)

log = logging.getLogger(__name__)


def project_instructions(root: Path) -> str:
    """What goes after READER_PROMPT: a heading and the text of CLAUDE.md, or "".

    The text is cut at MAX_CHARS. The log never holds any of it.
    """
    try:
        data = _read(_resolve(root))
    except (FileNotFoundError, NotADirectoryError):
        return ""
    except OSError as exc:
        log.warning("%s was not read: %s", NAME, exc.strerror or type(exc).__name__)
        return ""
    text = data.decode("utf-8-sig", errors="replace")
    cut = len(text) > MAX_CHARS
    text = text[:MAX_CHARS].replace("\0", "")
    if not text.strip():
        return ""
    if cut:
        log.warning("%s has more than %d characters, the rest is not used", NAME, MAX_CHARS)
    return HEADING + text + (CUT if cut else "")


def _resolve(root: Path) -> str:
    """The real path of CLAUDE.md. Raises OSError when a link leads out of the project.

    A folder from someone else could link it to a private file, and the text
    is sent to the model.
    """
    path = os.path.realpath(root / NAME, strict=True)
    if not Path(path).is_relative_to(os.path.realpath(root, strict=True)):
        raise OSError(None, "it is a link out of the project folder")
    return path


def _read(path: str) -> bytes:
    """The first MAX_BYTES of a regular file. Raises OSError for anything else.

    The first check keeps devices from being opened, which can have effects.
    The second is on the open file, in case another one took its place.
    """
    _check_regular(os.stat(path))
    with open(path, "rb", opener=lambda name, flags: os.open(name, flags | _OPEN_FLAGS)) as file:
        _check_regular(os.fstat(file.fileno()))
        return file.read(MAX_BYTES) or b""


def _check_regular(info: os.stat_result) -> None:
    if not stat.S_ISREG(info.st_mode):
        raise OSError(None, "not a regular file")


def write_prompt_file(text: str) -> Path:
    """Write `text` to a file in a new temporary folder that only the user can open.

    A file, because Linux limits one argument to 128 KiB and Windows a whole
    command line to 32,767 characters.
    """
    folder = Path(tempfile.mkdtemp(prefix="agentic-reader-"))
    path = folder / "system-prompt.txt"
    try:
        path.touch(mode=0o600)
        path.write_bytes(text.encode("utf-8"))
    except OSError:
        shutil.rmtree(folder, ignore_errors=True)
        raise
    return path


def remove_prompt_file(path: Path) -> None:
    """Delete a file from write_prompt_file and its folder. Does nothing if they are gone."""
    try:
        shutil.rmtree(path.parent)
    except FileNotFoundError:
        pass
    except OSError as exc:
        log.warning("the system prompt file was not deleted: %s", exc.strerror)

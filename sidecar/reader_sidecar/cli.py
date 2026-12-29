"""The Claude CLI inside the PyInstaller build, and the environment it needs."""

import os
import sys
from pathlib import Path


def is_frozen() -> bool:
    """Whether this is the PyInstaller build."""
    return bool(getattr(sys, "frozen", False))


def bundled_cli_path() -> Path | None:
    """The CLI in the PyInstaller build. None from source, where the SDK finds its own.

    The path is returned even if the file is missing. The SDK then reports a
    missing CLI and does not run another `claude` from PATH.
    """
    if not is_frozen():
        return None
    name = "claude.exe" if sys.platform == "win32" else "claude"
    return Path(sys._MEIPASS) / "claude_agent_sdk" / "_bundled" / name


def restore_library_path() -> None:
    """Undo the bootloader's library path, so child processes do not inherit it.

    On Linux the bootloader points LD_LIBRARY_PATH at the bundle and keeps the
    old value in LD_LIBRARY_PATH_ORIG. The CLI and the commands it runs must
    use the system's libraries. This process has already loaded its own.
    """
    if not is_frozen():
        return
    original = os.environ.pop("LD_LIBRARY_PATH_ORIG", None)
    if original is not None:
        os.environ["LD_LIBRARY_PATH"] = original
    else:
        os.environ.pop("LD_LIBRARY_PATH", None)

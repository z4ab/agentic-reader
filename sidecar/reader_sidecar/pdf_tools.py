"""Whether the CLI can read PDF pages. Its Read tool needs `pdftoppm` for that."""

import os
import shutil
import sys

# Homebrew on Apple silicon, then on Intel. An app started from Finder has
# neither on PATH.
MACOS_DIRS = ("/opt/homebrew/bin", "/usr/local/bin")


def ensure_available() -> bool:
    """Whether `pdftoppm` is on PATH, which the CLI inherits. Runs nothing.

    On macOS a PATH without it gets the Homebrew folders at its end. They are
    added even when they do not hold it yet, because a CLI that already runs
    keeps its PATH and must find a later install.
    """
    if shutil.which("pdftoppm"):
        return True
    if sys.platform != "darwin":
        return False
    # An empty entry would mean the current folder.
    path = os.environ.get("PATH")
    entries = path.split(os.pathsep) if path else []
    missing = [folder for folder in MACOS_DIRS if folder not in entries]
    if not missing:
        return False
    os.environ["PATH"] = os.pathsep.join(entries + missing)
    return shutil.which("pdftoppm") is not None

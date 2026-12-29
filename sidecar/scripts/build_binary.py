#!/usr/bin/env python3
"""Build the sidecar into one folder that needs no Python.

Makes DIST/reader-sidecar/ with the executable and `_internal`, which holds the
Claude CLI from the installed SDK wheel. The last line on stdout is the
absolute path of the executable. PyInstaller logs to stderr.

Needs the `build` extra: pip install -e '.[build]'

usage: scripts/build_binary.py [--dist DIR] [--work DIR]
"""

import argparse
import importlib.util
import subprocess
import sys
from pathlib import Path

SIDECAR = Path(__file__).resolve().parent.parent
SPEC = SIDECAR / "reader-sidecar.spec"
EXE = ".exe" if sys.platform == "win32" else ""


def main() -> int:
    parser = argparse.ArgumentParser(description="Build the sidecar binary with PyInstaller.")
    parser.add_argument("--dist", type=Path, default=SIDECAR / "dist", help="output folder (default: %(default)s)")
    parser.add_argument("--work", type=Path, default=SIDECAR / "build", help="temporary files (default: %(default)s)")
    args = parser.parse_args()

    sdk = importlib.util.find_spec("claude_agent_sdk")
    if sdk is None or sdk.origin is None:
        sys.exit("claude_agent_sdk is not installed. Run: pip install -e '.[build]'")
    cli = Path(sdk.origin).parent / "_bundled" / f"claude{EXE}"
    if not cli.is_file():
        sys.exit(f"{cli} is missing. Install claude-agent-sdk from a platform wheel, not from source.")
    if importlib.util.find_spec("PyInstaller") is None:
        sys.exit("PyInstaller is not installed. Run: pip install -e '.[build]'")

    dist = args.dist.absolute()
    command = [sys.executable, "-m", "PyInstaller", "--noconfirm"]
    command += ["--distpath", str(dist), "--workpath", str(args.work.absolute()), str(SPEC)]
    code = subprocess.run(command, stdout=sys.stderr).returncode
    if code != 0:
        return code
    print(dist / "reader-sidecar" / f"reader-sidecar{EXE}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

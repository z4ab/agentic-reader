"""Entry point of the PyInstaller build and of `python -m reader_sidecar`."""

import sys

from reader_sidecar.main import run

if __name__ == "__main__":
    sys.exit(run())

"""Fixtures for every sidecar test."""

import os
import sys

import pytest

from reader_sidecar import chats
from reader_sidecar.instructions import remove_prompt_file


@pytest.fixture(scope="session", autouse=True)
def delete_prompt_files():
    """Delete the files of chat_options calls that no chat owns (M4.6)."""
    paths = []
    write = chats.write_prompt_file

    def write_and_remember(text):
        paths.append(write(text))
        return paths[-1]

    with pytest.MonkeyPatch.context() as patch:
        patch.setattr(chats, "write_prompt_file", write_and_remember)
        yield
    for path in paths:
        remove_prompt_file(path)


@pytest.fixture(scope="session")
def pdftoppm_stub(tmp_path_factory):
    """A folder with a stand-in `pdftoppm`, which nothing may run."""
    folder = tmp_path_factory.mktemp("pdf-tools")
    stub = folder / ("pdftoppm.exe" if sys.platform == "win32" else "pdftoppm")
    stub.write_text("#!/bin/sh\nexit 99\n")
    stub.chmod(0o755)
    return folder


@pytest.fixture(autouse=True)
def pdftoppm_on_path(pdftoppm_stub, monkeypatch):
    """The tests give the same result with and without Poppler installed (M13.1).

    The stub goes last on the real PATH, so subprocesses that inherit the
    environment see it too, and tests that read PDF pages use the real tool
    where there is one. A test of the missing tool sets its own PATH.
    """
    monkeypatch.setenv("PATH", os.pathsep.join([os.environ.get("PATH", os.defpath), str(pdftoppm_stub)]))

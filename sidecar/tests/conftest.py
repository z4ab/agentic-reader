"""Shared by every test module."""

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

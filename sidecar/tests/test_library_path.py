"""The frozen sidecar gives its children the library path it was started with."""

import os
import sys

import pytest

from reader_sidecar.cli import restore_library_path


@pytest.fixture
def frozen(monkeypatch):
    monkeypatch.setattr(sys, "frozen", True, raising=False)


def test_original_value_comes_back(frozen, monkeypatch):
    monkeypatch.setenv("LD_LIBRARY_PATH", "/bundle/_internal:/opt/lib")
    monkeypatch.setenv("LD_LIBRARY_PATH_ORIG", "/opt/lib")
    restore_library_path()
    assert os.environ["LD_LIBRARY_PATH"] == "/opt/lib"
    assert "LD_LIBRARY_PATH_ORIG" not in os.environ


def test_value_the_user_did_not_set_is_removed(frozen, monkeypatch):
    monkeypatch.setenv("LD_LIBRARY_PATH", "/bundle/_internal")
    monkeypatch.delenv("LD_LIBRARY_PATH_ORIG", raising=False)
    restore_library_path()
    assert "LD_LIBRARY_PATH" not in os.environ


def test_unfrozen_environment_is_left_alone(monkeypatch):
    monkeypatch.delattr(sys, "frozen", raising=False)
    monkeypatch.setenv("LD_LIBRARY_PATH", "/opt/lib")
    restore_library_path()
    assert os.environ["LD_LIBRARY_PATH"] == "/opt/lib"

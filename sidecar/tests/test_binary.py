"""The PyInstaller build and the binary it makes (M8.1).

The tests named test_binary_* need a real binary. They skip, with this reason,
unless READER_SIDECAR_BINARY is set. To run them, from sidecar/:

    .venv/bin/python scripts/build_binary.py
    READER_SIDECAR_BINARY=dist/reader-sidecar/reader-sidecar \
        .venv/bin/python -m pytest tests/test_binary.py -v

or, to build into a temporary folder and also check --dist, --work and the
printed path:

    READER_SIDECAR_BINARY=build .venv/bin/python -m pytest tests/test_binary.py -v

Interfaces chosen where the spec is silent, each with its reason:

- `scripts/build_binary.py [--dist DIR] [--work DIR]`. Two folders, so a test
  or a packaging task can build without touching the source tree. DIR defaults
  to `sidecar/dist` and `sidecar/build`, PyInstaller's own names, which
  .gitignore already covers. The defaults do not depend on the working folder.
- The build makes `DIR/reader-sidecar/reader-sidecar[.exe]` with PyInstaller's
  default `_internal` folder beside it, so M8.2 to M8.4 copy one folder.
- The last stdout line is the absolute path of the executable. CI can then use
  it on every OS without knowing about `.exe`.
- The build stops with a non-zero exit and names `_bundled` on stderr when the
  installed SDK has no CLI in it. An sdist install has none, and the build
  would otherwise succeed and fail only on the user's machine.
- READER_SIDECAR_BINARY is an environment variable, not a pytest option or
  marker, because it needs no pytest configuration. A value that names no file
  fails; it never skips.
- `scripts/live_smoke.py PROJECT --binary PATH` runs PATH in place of the venv
  sidecar, still through clean-env.sh, so both runs see the same environment.
  A PATH that is not a file exits non-zero and names it.

test_binary_starts_its_bundled_cli never reaches Anthropic. The CLI talks to a
loopback server that answers 401, with a dummy key and a dead proxy. An empty
HOME is not enough: a hosted container may still supply a login. The test ends at
the first API call, because the CLI retries a 401 for minutes.
The live prompt is a human check: scripts/live_smoke.py PROJECT --binary PATH.
"""

import http.server
import json
import os
import shutil
import subprocess
import sys
import threading
from pathlib import Path

import claude_agent_sdk
import pytest

SIDECAR = Path(__file__).resolve().parent.parent
BUILD = SIDECAR / "scripts" / "build_binary.py"
SPEC = SIDECAR / "reader-sidecar.spec"
LIVE_SMOKE = SIDECAR.parent / "scripts" / "live_smoke.py"
WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""
ENV = "READER_SIDECAR_BINARY"
SKIP = f"needs a built binary: set {ENV} to its path, or to 'build' (see the top of this file)"


# Build script, without building


def test_spec_file_exists():
    assert SPEC.is_file()


def test_build_script_help_lists_the_options():
    proc = subprocess.run(
        [sys.executable, str(BUILD), "--help"], capture_output=True, text=True, timeout=60
    )
    assert proc.returncode == 0, proc.stderr
    assert "--dist" in proc.stdout
    assert "--work" in proc.stdout


def test_build_fails_when_the_sdk_has_no_cli(tmp_path):
    package = tmp_path / "path" / "claude_agent_sdk"
    package.mkdir(parents=True)
    (package / "__init__.py").write_text("")
    dist = tmp_path / "dist"
    proc = subprocess.run(
        [sys.executable, str(BUILD), "--dist", str(dist), "--work", str(tmp_path / "work")],
        capture_output=True,
        text=True,
        env=dict(os.environ, PYTHONPATH=str(package.parent)),
        timeout=300,
    )
    assert proc.returncode != 0
    assert "_bundled" in proc.stderr
    assert not (dist / "reader-sidecar" / f"reader-sidecar{EXE}").exists()


# live_smoke.py --binary, with a stand-in for the binary

FAKE_BINARY = """#!{python}
import json, sys
print(json.dumps({{"type": "ready", "version": "fake"}}), flush=True)
for line in sys.stdin:
    msg = json.loads(line)
    if msg["type"] == "prompt":
        print(json.dumps({{"type": "result", "chat_id": msg["chat_id"]}}), flush=True)
"""


@pytest.mark.skipif(WINDOWS, reason="clean-env.sh needs a POSIX shell")
def test_live_smoke_runs_the_given_binary(tmp_path):
    fake = tmp_path / "reader-sidecar"
    fake.write_text(FAKE_BINARY.format(python=sys.executable))
    fake.chmod(0o755)
    proc = subprocess.run(
        [sys.executable, str(LIVE_SMOKE), str(tmp_path), "--binary", str(fake), "--timeout", "30"],
        capture_output=True,
        text=True,
        timeout=90,
    )
    assert proc.returncode == 0, proc.stderr
    assert json.loads(proc.stdout.splitlines()[0]) == {"type": "ready", "version": "fake"}


@pytest.mark.skipif(WINDOWS, reason="clean-env.sh needs a POSIX shell")
def test_live_smoke_rejects_a_missing_binary(tmp_path):
    missing = tmp_path / "missing-binary"
    proc = subprocess.run(
        [sys.executable, str(LIVE_SMOKE), str(tmp_path), "--binary", str(missing), "--timeout", "10"],
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert proc.returncode != 0
    assert str(missing) in proc.stderr
    assert "unrecognized arguments" not in proc.stderr


# The real binary


def build(root: Path) -> Path:
    dist = root / "dist"
    proc = subprocess.run(
        [sys.executable, str(BUILD), "--dist", str(dist), "--work", str(root / "work")],
        capture_output=True,
        text=True,
        cwd=root,
        timeout=1800,
    )
    assert proc.returncode == 0, proc.stderr[-4000:]
    exe = dist / "reader-sidecar" / f"reader-sidecar{EXE}"
    assert proc.stdout.splitlines()[-1] == str(exe)
    return exe


@pytest.fixture(scope="session")
def built(tmp_path_factory) -> Path:
    value = os.environ.get(ENV)
    if not value:
        pytest.skip(SKIP)
    exe = build(tmp_path_factory.mktemp("build")) if value == "build" else Path(value).absolute()
    if not exe.is_file():
        pytest.fail(f"{ENV}={value} is not a file")
    return exe


def link_or_copy(src: str, dst: str) -> None:
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


@pytest.fixture(scope="session")
def moved(built, tmp_path_factory) -> Path:
    """The binary in another folder, as after an install."""
    folder = tmp_path_factory.mktemp("installed") / "Agentic Reader"
    shutil.copytree(built.parent, folder, symlinks=True, copy_function=link_or_copy)
    return folder / built.name


@pytest.fixture
def bare_env(tmp_path) -> dict[str, str]:
    """No Python, no `claude`, no login variables, and an empty home."""
    empty, home = tmp_path / "empty", tmp_path / "home"
    empty.mkdir()
    home.mkdir()
    env = {key: os.environ[key] for key in ("SYSTEMROOT", "WINDIR", "COMSPEC") if key in os.environ}
    env.update(PATH=str(empty), HOME=str(home), USERPROFILE=str(home))
    env.update(TEMP=str(tmp_path), TMP=str(tmp_path), TMPDIR=str(tmp_path))
    assert shutil.which("python3", path=env["PATH"]) is None
    return env


def bundled_cli(exe: Path) -> Path:
    return exe.parent / "_internal" / "claude_agent_sdk" / "_bundled" / f"claude{EXE}"


def test_binary_is_a_onedir_build(built):
    assert built.name == f"reader-sidecar{EXE}"
    assert built.parent.name == "reader-sidecar"
    assert (built.parent / "_internal").is_dir()
    assert os.access(built, os.X_OK)
    # A one-file build would hold the CLI inside the executable.
    assert built.stat().st_size < 100_000_000


def test_binary_bundles_one_working_cli(moved, bare_env, tmp_path):
    cli = bundled_cli(moved)
    assert cli.is_file()
    assert os.access(cli, os.X_OK)
    copies = [path for path in moved.parent.rglob(cli.name) if path.is_file()]
    assert copies == [cli]

    def version(path: Path) -> bytes:
        proc = subprocess.run(
            [str(path), "--version"], capture_output=True, env=bare_env, cwd=tmp_path, timeout=120
        )
        assert proc.returncode == 0, proc.stderr
        return proc.stdout.strip()

    # Stripping can damage the CLI, which then reports another program's version.
    wheel_cli = Path(claude_agent_sdk.__file__).parent / "_bundled" / cli.name
    assert version(cli) == version(wheel_cli) != b""


def test_binary_prints_ready_and_exits_on_eof(moved, bare_env, tmp_path):
    from reader_sidecar import __version__

    proc = subprocess.run(
        [str(moved)], input=b"", capture_output=True, env=bare_env, cwd=tmp_path, timeout=120
    )
    assert proc.returncode == 0, proc.stderr.decode(errors="replace")
    assert [json.loads(line) for line in proc.stdout.splitlines()] == [
        {"type": "ready", "version": __version__}
    ]
    assert b"Traceback" not in proc.stderr


@pytest.fixture
def refusing_api():
    """A loopback API that answers 401 and sets an event on a messages call."""
    called = threading.Event()

    class Handler(http.server.BaseHTTPRequestHandler):
        def refuse(self) -> None:
            self.rfile.read(int(self.headers.get("Content-Length") or 0))
            if self.path.startswith("/v1/messages"):
                called.set()
            body = json.dumps(
                {"type": "error", "error": {"type": "authentication_error", "message": "invalid x-api-key"}}
            ).encode()
            self.send_response(401)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        do_GET = do_POST = do_HEAD = refuse

        def log_message(self, *args) -> None:
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield f"http://127.0.0.1:{server.server_port}", called
    server.shutdown()
    server.server_close()


def prompt_until_api_call(
    exe: Path, env: dict[str, str], project: Path, url: str, called: threading.Event
) -> str:
    """Send one prompt, wait for the CLI's API call, close stdin. Returns stderr."""
    env = dict(
        env,
        ANTHROPIC_API_KEY="dummy",
        ANTHROPIC_BASE_URL=url,
        HTTPS_PROXY="http://127.0.0.1:9",
        NO_PROXY="127.0.0.1",
        CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC="1",
    )
    script = [
        {"type": "open_project", "path": str(project), "seq": 1},
        {"type": "new_chat", "chat_id": "c1", "seq": 2},
        {"type": "prompt", "chat_id": "c1", "text": "hi", "context": None, "seq": 3},
    ]
    log = project / "stderr.txt"
    with open(log, "wb") as stderr, open(project / "stdout.txt", "wb") as stdout:
        proc = subprocess.Popen(
            [str(exe)], stdin=subprocess.PIPE, stdout=stdout, stderr=stderr, env=env, cwd=project
        )
        try:
            proc.stdin.write("".join(json.dumps(msg) + "\n" for msg in script).encode())
            proc.stdin.flush()
            called.wait(60)
            # EOF makes the sidecar stop its CLI. Killing it would orphan the CLI.
            proc.stdin.close()
            code = proc.wait(timeout=60)
        finally:
            proc.kill()
            proc.wait()
    text = log.read_text(errors="replace")
    assert code == 0, text
    return text


def test_binary_starts_its_bundled_cli(moved, bare_env, refusing_api, tmp_path):
    url, called = refusing_api
    log = prompt_until_api_call(moved, bare_env, tmp_path, url, called)
    # PATH has no other `claude`, so only the bundled CLI can have called.
    assert called.is_set(), log + (tmp_path / "stdout.txt").read_text(errors="replace")

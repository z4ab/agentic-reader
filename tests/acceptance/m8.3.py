#!/usr/bin/env python3
"""M8.3 check of the built Windows installer. Runs on Windows, in CI.

usage: python tests/acceptance/m8.3.py INSTALLER [--signed true|false] [--sample PDF] [--seconds N]

Exit status: 0 pass, 1 a check failed, 2 it could not run (not Windows, bad
arguments, or Agentic Reader is already installed). It needs Python 3.11 and
Windows PowerShell, nothing else.

It installs for the current user into a temporary folder and uninstalls again,
twice: first with the defaults, then with the .pdf association. Use a CI runner
or a throwaway VM: the app starts and writes to the current user's settings.
It sends nothing to Claude. sidecar/tests/test_windows_installer.py checks the
.iss file and the workflow without Windows.

Interfaces chosen where the spec is silent, each with its reason:

- INSTALLER is named agentic-reader-<version>-setup.exe, and <version> is the
  one in CMakeLists.txt. Windows shows the same version in its list of apps.
- The app is agentic-reader.exe, directly in the install folder.
- The sidecar folder is installed whole as reader-sidecar\\. The app's own log
  shows whether the app found it.
- pdftoppm.exe and the DLLs it needs are in reader-sidecar\\tools\\. That the
  sidecar puts this folder on the CLI's PATH is checked on Linux, in
  sidecar/tests/test_tools_path.py, because the CLI here is the real one.
- `--signed true` also checks that the app, the uninstaller and the installer have
  an intact signature. CI passes whether it has a certificate. The certificate's
  issuer is not checked, so a self-signed one works for a trial run.
- After a failure, the setup, uninstall and sidecar logs stay in TEMP\\m83-*\\*.log,
  where CI can upload them from. After a pass that folder is removed.
- While the app is open, a silent setup or uninstall may refuse, or close the app
  and finish. Anything in between, a half-removed install, fails.
- A check for something that must be absent first proves that its query works: the
  process list must hold this script, and the registry scan must find the install.
- The association is the Inno Setup task `associatepdf`. It adds a ProgID with
  "agentic" in its name to .pdf\\OpenWithProgids and never sets the default value
  of .pdf, because the uninstaller could not give that back to another program.
- The Visual C++ runtime counts as a needed DLL even though CI's System32 has it.
  A clean Windows has none, and installing it there needs admin rights. Linking
  it statically passes as well.
- A DLL counts as part of Windows when it is in System32 and its version info says
  Microsoft, because CI images put other programs' DLLs there.
- User data is %APPDATA%\\agentic-reader and HKCU\\Software\\agentic-reader, the
  wxWidgets defaults for this executable name. The uninstaller keeps both.
"""

import argparse
import contextlib
import ctypes
import json
import os
import queue
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NAME = "Agentic Reader"
TASK = "associatepdf"
UNINSTALL = r"Software\Microsoft\Windows\CurrentVersion\Uninstall"
CLASSES = r"Software\Classes"
SETTINGS = r"Software\agentic-reader"
OPEN_WITH = CLASSES + r"\.pdf\OpenWithProgids"
MARKER = "m8.3-marker"
VC_RUNTIME = re.compile(r"(concrt|mfc|msvcp|vcamp|vccorlib|vcomp|vcruntime)1[0-9]{2}(?!\w*_win).*\.dll|ucrtbased\.dll", re.I)
DEBUG_RUNTIME = re.compile(r"(concrt|mfc|msvcp|vcruntime)1[0-9]{2}(_\w+)?d\.dll|ucrtbased\.dll", re.I)
API_SET = re.compile(r"(api|ext)-ms-", re.I)

failures = []


def check(ok, message):
    print(f"m8.3: {'ok  ' if ok else 'FAIL'} {message}", flush=True)
    if not ok:
        failures.append(message)
    return bool(ok)


class Stop(Exception):
    """Later checks make no sense after this failure."""


def need(ok, message):
    if not check(ok, message):
        raise Stop


# PE files. The same information as `dumpbin /dependents`, without Visual Studio.


def imports(path):
    """(names loaded at start, names loaded on first use) of a 64-bit PE file."""
    data = Path(path).read_bytes()
    if data[:2] != b"MZ":
        raise ValueError("not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe : pe + 4] != b"PE\0\0":
        raise ValueError("not a PE file")
    machine, count = struct.unpack_from("<HH", data, pe + 4)
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    if machine != 0x8664 or struct.unpack_from("<H", data, optional)[0] != 0x20B:
        raise ValueError("not an x64 executable")
    sections = [struct.unpack_from("<4I", data, optional + optional_size + 40 * i + 8) for i in range(count)]
    directories = struct.unpack_from("<I", data, optional + 108)[0]

    def offset(rva):
        for virtual_size, address, raw_size, raw in sections:
            if address <= rva < address + max(virtual_size, raw_size):
                return raw + rva - address
        raise ValueError(f"address {rva:#x} is in no section")

    def names(index, size, field):
        if index >= directories:
            return []
        table = struct.unpack_from("<I", data, optional + 112 + 8 * index)[0]
        found = []
        position = offset(table) if table else 0
        while table:
            name = struct.unpack_from("<I", data, position + field)[0]
            if not name:
                break
            start = offset(name)
            found.append(data[start : data.index(b"\0", start)].decode("ascii"))
            position += size
        return found

    return names(1, 20, 12), names(13, 32, 4)


def walk(exe, folders, is_system):
    """Problems found when following every DLL that `exe` loads at start.

    `folders` are the installed folders this program loads DLLs from.
    """
    problems, seen, todo = [], set(), [Path(exe)]
    while todo:
        path = todo.pop()
        try:
            at_start, _ = imports(path)
        except ValueError as error:
            problems.append(f"{path.name}: {error}")
            continue
        if not at_start and path == Path(exe):
            problems.append(f"{path.name}: no needed DLL found, not even one of Windows")
        for name in at_start:
            if name.lower() in seen or API_SET.match(name):
                continue
            seen.add(name.lower())
            shipped = [folder / name for folder in folders if (folder / name).is_file()]
            if DEBUG_RUNTIME.fullmatch(name):
                problems.append(f"{path.name} needs {name}, a debug runtime that may not be shipped")
            elif shipped:
                todo.append(shipped[0])
            elif VC_RUNTIME.fullmatch(name):
                problems.append(f"{path.name} needs {name} (Visual C++ runtime), which a clean Windows does not have")
            elif not is_system(name):
                problems.append(f"{path.name} needs {name}, which is neither installed nor part of Windows")
    return problems


# Windows helpers


def powershell(script, **variables):
    """The output of Windows PowerShell 5.1. Any error in it stops this script."""
    # pwsh 7, the CI shell, sets PSModulePath to modules that 5.1 cannot load.
    env = {key: value for key, value in os.environ.items() if key.upper() != "PSMODULEPATH"}
    env.update(variables)
    exe = system32() / "WindowsPowerShell" / "v1.0" / "powershell.exe"
    # Progress messages would also go to stderr.
    setup = (
        "$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'; "
        "try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }; "
    )
    proc = subprocess.run(
        [str(exe), "-NoProfile", "-NonInteractive", "-OutputFormat", "Text", "-Command", setup + script],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        env=env,
        timeout=120,
    )
    errors = proc.stderr.decode("utf-8", "replace").strip()
    if proc.returncode != 0 or errors:
        need(False, f"PowerShell runs `{script}` (exit code {proc.returncode}): {errors[-2000:]}")
    return proc.stdout.decode("utf-8", "replace").strip()


def system32():
    return Path(os.environ["SystemRoot"]) / "System32"


def is_windows_dll(name, known={}):
    key = name.lower()
    if key not in known:
        path = system32() / name
        known[key] = path.is_file() and "Microsoft" in powershell(
            "(Get-Item -LiteralPath $env:M83_FILE).VersionInfo.CompanyName", M83_FILE=str(path)
        )
    return known[key]


def clean_env(work):
    """What a user without developer tools has: PATH holds Windows folders only."""
    drop = ("READER_", "VCPKG", "PYTHON", "ANTHROPIC", "CLAUDE")
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(drop) and k.upper() != "PATH"}
    root = os.environ["SystemRoot"]
    env["PATH"] = os.pathsep.join([rf"{root}\System32", root, rf"{root}\System32\Wbem"])
    return env


def inside(path, folder):
    path, folder = (os.path.normcase(os.path.realpath(p)) for p in (path, folder))
    return path == folder or path.startswith(folder.rstrip("\\") + "\\")


def wait_for(condition, seconds):
    end = time.monotonic() + seconds
    while True:
        value = condition()
        if value or time.monotonic() > end:
            return value
        time.sleep(0.5)


def running_from(folder):
    out = powershell("Get-Process | Where-Object Path | ForEach-Object { \"$($_.Id)|$($_.Path)\" }")
    pairs = [line.split("|", 1) for line in out.splitlines() if "|" in line]
    need(os.getpid() in [int(pid) for pid, _ in pairs], "the process list is complete enough to hold this script")
    return [(int(pid), path) for pid, path in pairs if inside(path, folder)]


def windows_of(pid):
    """(class, title) of the process's visible top-level windows."""
    from ctypes import wintypes

    user32 = ctypes.WinDLL("user32")
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(handle, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(handle, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(handle):
            title, kind = ctypes.create_unicode_buffer(512), ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(handle, title, 512)
            user32.GetClassNameW(handle, kind, 256)
            found.append((kind.value, title.value))
        return True

    user32.EnumWindows.argtypes = [type(visit), wintypes.LPARAM]
    user32.EnumWindows(visit, 0)
    return found


# Registry


def registry():
    import winreg

    return winreg


def values(key_path, hive=None):
    """{value name: data} of a key, or None when there is no such key."""
    reg = registry()
    try:
        with reg.OpenKey(hive or reg.HKEY_CURRENT_USER, key_path) as key:
            found = [reg.EnumValue(key, i) for i in range(reg.QueryInfoKey(key)[1])]
            return {name: data for name, data, _ in found}
    except FileNotFoundError:
        return None


def subkeys(key_path, hive=None):
    reg = registry()
    try:
        with reg.OpenKey(hive or reg.HKEY_CURRENT_USER, key_path) as key:
            return [reg.EnumKey(key, i) for i in range(reg.QueryInfoKey(key)[0])]
    except FileNotFoundError:
        return []


def traces(key_path, needles, hive=None):
    """Keys and values below `key_path` that mention one of `needles`."""

    def hit(text):
        return any(needle in str(text).lower() for needle in needles)

    found = [f"{key_path} [{n}] = {d}" for n, d in (values(key_path, hive) or {}).items() if hit(n) or hit(d)]
    for name in subkeys(key_path, hive):
        # Windows' own cache of programs it has seen, not written by installers.
        if key_path == CLASSES and name.lower() == "local settings":
            continue
        child = f"{key_path}\\{name}"
        found += [child] if hit(name) else traces(child, needles, hive)
    return found


def install_traces(folder):
    needles = ("agentic", str(folder).lower())
    found = []
    for key in (
        CLASSES,
        UNINSTALL,
        r"Software\Microsoft\Windows\CurrentVersion\App Paths",
        r"Software\Microsoft\Windows\CurrentVersion\Run",
        r"Software\RegisteredApplications",
    ):
        found += traces(key, needles)
    own = SETTINGS.split("\\")[1]
    found += [f"Software\\{n}" for n in subkeys("Software") if "agentic" in n.lower() and n.lower() != own]
    return found


def machine_traces():
    """The same for all users. A per-user installer leaves nothing here."""
    reg = registry()
    need(subkeys(UNINSTALL, reg.HKEY_LOCAL_MACHINE), "the list of apps for all users can be read")
    found = traces(UNINSTALL, ("agentic",), reg.HKEY_LOCAL_MACHINE)
    wow = r"Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall"
    found += traces(wow, ("agentic",), reg.HKEY_LOCAL_MACHINE)
    common = Path(os.environ["ProgramData"], "Microsoft", "Windows", "Start Menu", "Programs")
    need(common.is_dir(), "the Start menu for all users can be read")
    return found + [str(p) for p in common.rglob("*Agentic Reader*")]


def set_value(key_path, name, data):
    reg = registry()
    with reg.CreateKey(reg.HKEY_CURRENT_USER, key_path) as key:
        reg.SetValueEx(key, name, 0, reg.REG_SZ, data)


def drop_value(key_path, name):
    reg = registry()
    try:
        with reg.OpenKey(reg.HKEY_CURRENT_USER, key_path, 0, reg.KEY_SET_VALUE) as key:
            reg.DeleteValue(key, name)
    except OSError:
        pass


# Checks


def shortcuts():
    programs = Path(os.environ["APPDATA"], "Microsoft", "Windows", "Start Menu", "Programs")
    return [p for p in programs.rglob("*.lnk") if NAME in p.stem and "uninstall" not in p.stem.lower()]


def uninstall_entry(folder):
    for name in subkeys(UNINSTALL):
        entry = values(f"{UNINSTALL}\\{name}") or {}
        if str(entry.get("DisplayName", "")).startswith(NAME) and inside(entry.get("InstallLocation") or "?", folder):
            return entry
    return None


def install(installer, folder, log, *options):
    command = [str(installer), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/SP-", f"/LOG={log}"]
    proc = subprocess.run([*command, *options, f"/DIR={folder}"], timeout=900)
    if proc.returncode != 0 and log.is_file():
        print(log.read_text(encoding="utf-8", errors="replace")[-4000:])
    need(proc.returncode == 0, f"silent install exits 0 (got {proc.returncode})")


def uninstaller(folder):
    entry = uninstall_entry(folder)
    need(entry and entry.get("UninstallString"), "the app is in this user's list of installed apps")
    exe = Path(re.match(r'"([^"]+)"|(.+)', entry["UninstallString"]).group(0).strip('"'))
    need(inside(exe, folder) and exe.is_file(), f"the uninstaller is in the install folder ({exe})")
    return exe


def uninstall_silently(folder, log):
    exe = uninstaller(folder)
    command = [str(exe), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", f"/LOG={log}"]
    return subprocess.run(command, timeout=600).returncode


def is_removed(folder):
    return not folder.exists() and not uninstall_entry(folder)


def uninstall(folder, log):
    need(install_traces(folder), "the registry scan finds the installed app")
    code = uninstall_silently(folder, log)
    check(code == 0, f"silent uninstall exits 0 (got {code})")
    check_removed(folder)


def check_removed(folder):
    # The uninstaller goes on in a copy of itself after the first process ends.
    wait_for(lambda: is_removed(folder), 120)
    left = [str(p.relative_to(folder)) for p in folder.rglob("*")] if folder.exists() else []
    check(not folder.exists(), f"uninstall removes the install folder (left: {left[:20]})")
    found = install_traces(folder)
    check(not found, f"uninstall leaves nothing in the registry (left: {found[:20]})")
    check(not shortcuts(), "uninstall removes the Start menu shortcut")


def at(folder, *parts):
    """The one installed file of this name, which must be at this place."""
    path = folder.joinpath(*parts)
    found = [str(p.relative_to(folder)) for p in folder.rglob(parts[-1]) if p.is_file()]
    need(found == [str(path.relative_to(folder))], f"{path.relative_to(folder)} is installed, once (found {found})")
    return path


def check_signed(*paths):
    for path in paths:
        status = powershell(
            "$s = Get-AuthenticodeSignature -LiteralPath $env:M83_FILE; \"$($s.Status)|$($s.SignerCertificate.Subject)\"",
            M83_FILE=str(path),
        )
        state, _, subject = status.partition("|")
        # UnknownError and NotTrusted: intact, but from an issuer this computer does not know.
        good = subject and state in ("Valid", "UnknownError", "NotTrusted")
        check(good, f"{path.name} is signed ({status})")


def check_dependencies(app, sidecar, pdftoppm, cli):
    internal = sidecar.parent / "_internal"
    pythons = list(internal.glob("python3[0-9]*.dll"))
    need(pythons, "the sidecar folder has its Python DLL")
    for exe, folders in [
        (app, [app.parent]),
        (pdftoppm, [pdftoppm.parent]),
        (sidecar, [sidecar.parent]),
        (pythons[0], [internal]),
        (cli, [cli.parent]),
    ]:
        problems = walk(exe, folders, is_windows_dll)
        check(not problems, f"{exe.name}: every DLL it needs is installed or part of Windows {problems or ''}")


def check_pdftoppm(exe, sample, work, env):
    def run(*args):
        return subprocess.run([str(exe), *args], capture_output=True, env=env, cwd=work, timeout=60)

    proc = run("-v")
    check(proc.returncode == 0 and b"pdftoppm" in proc.stderr + proc.stdout, "pdftoppm -v works")
    # The bundled CLI calls it with these options.
    proc = run("-jpeg", "-r", "100", "-f", "1", "-l", "1", str(sample), "page")
    pages = list(work.glob("page*.jpg"))
    check(
        proc.returncode == 0 and len(pages) == 1 and pages[0].read_bytes()[:3] == b"\xff\xd8\xff",
        f"pdftoppm makes a JPEG of page 1 {proc.stderr.decode(errors='replace')}",
    )
    # The plain format needs no decoder, so the text on the page can be checked.
    proc = run("-gray", "-r", "50", "-f", "1", "-l", "1", str(sample), "plain")
    plain = list(work.glob("plain*.pgm"))
    dark = 0
    if plain:
        header = re.match(rb"P5\s+(\d+)\s+(\d+)\s+255\s", plain[0].read_bytes())
        dark = sum(byte < 128 for byte in plain[0].read_bytes()[header.end() :]) if header else 0
    check(dark > 50, f"the page has dark pixels, so its text is drawn ({dark})")


def check_sidecar(exe, work, env):
    proc = subprocess.Popen(
        [str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=work
    )
    lines, errors = queue.Queue(), []
    out = threading.Thread(target=lambda: [lines.put(line) for line in proc.stdout], daemon=True)
    err = threading.Thread(target=lambda: errors.extend(proc.stderr), daemon=True)
    out.start()
    err.start()
    try:
        try:
            first = lines.get(timeout=60)
            message = json.loads(first)
        except (queue.Empty, ValueError):
            first = message = None
        good = isinstance(message, dict) and message.get("type") == "ready" and message.get("version")
        check(good, f"the sidecar's first line is ready (got {first!r})")
        check(proc.poll() is None, "the sidecar keeps running until its input ends")
        proc.stdin.close()
        try:
            code = proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            code = "no exit in 30 s"
        check(code == 0, f"the sidecar exits 0 when its input ends (got {code})")
    finally:
        proc.kill()
    err.join(10)
    log = b"".join(errors).decode(errors="replace")
    check(log and not err.is_alive(), "the sidecar's log can be read to its end")
    check("Traceback" not in log, f"the sidecar logs no traceback {log[-2000:] if 'Traceback' in log else ''}")


def sidecar_log():
    return Path(os.environ["APPDATA"], "agentic-reader", "logs", "sidecar.log")


def log_text():
    log = sidecar_log()
    return log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""


@contextlib.contextmanager
def open_app(exe, folder, sample, env, logs):
    """The app, with its window shown and its sidecar ready. Closed at the end."""
    sidecar_log().unlink(missing_ok=True)
    proc = subprocess.Popen([str(exe), str(sample)], env=env, cwd=os.environ["SystemRoot"])
    taskkill = str(system32() / "taskkill.exe")
    try:
        shown = wait_for(lambda: proc.poll() is not None or any(NAME in t for _, t in windows_of(proc.pid)), 60)
        need(shown and proc.poll() is None, f"the app shows its window (exit code {proc.poll()})")
        ready = wait_for(lambda: "ready, sidecar version" in log_text(), 60)
        check(ready, f"the app starts the installed sidecar (log: {log_text()[-1000:]!r})")
        yield proc
    finally:
        if proc.poll() is None:
            # Ask it to close, so that it can stop its sidecar.
            subprocess.run([taskkill, "/PID", str(proc.pid)], capture_output=True)
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                check(False, "the app closes within 30 s when asked")
                subprocess.run([taskkill, "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        with open(logs / "sidecar.log", "a", encoding="utf-8") as file:
            file.write(log_text() + "\n")
    wait_for(lambda: not running_from(folder), 20)
    left = running_from(folder)
    check(not left, f"nothing from the install folder keeps running after the app closed {left or ''}")
    for pid, _ in left:
        subprocess.run([taskkill, "/F", "/PID", str(pid)], capture_output=True)


def check_app(exe, folder, sample, seconds, env, logs):
    with open_app(exe, folder, sample, env, logs) as proc:
        time.sleep(seconds)
        need(proc.poll() is None, f"the app is still up after {seconds} s (exit code {proc.poll()})")
        started = [path for _, path in running_from(folder)]
        check(
            any(Path(p).name.lower() == "reader-sidecar.exe" for p in started),
            f"the running sidecar is the installed one (running: {started})",
        )
        dialogs = [title for kind, title in windows_of(proc.pid) if kind == "#32770"]
        check(not dialogs, f"the app shows no error box {dialogs or ''}")
        modules = powershell(
            "(Get-Process -Id $env:M83_PID).Modules | ForEach-Object "
            "{ \"$($_.FileName)|$($_.FileVersionInfo.CompanyName)\" }",
            M83_PID=str(proc.pid),
        ).splitlines()
        check(len(modules) > 5, f"the app's loaded DLLs can be listed ({len(modules)})")
        foreign = []
        for path, _, company in (line.partition("|") for line in modules):
            if not inside(path, folder) and ("Microsoft" not in company or "vcpkg" in path.lower()):
                foreign.append(path)
        check(not foreign, f"every loaded DLL is installed or part of Windows {foreign or ''}")


def contents(folder):
    """The installed files with their sizes, without the uninstaller's own data."""
    files = [p for p in folder.rglob("*") if p.is_file() and not re.fullmatch(r"unins\d+\.\w+", p.name)]
    return {str(p.relative_to(folder)): p.stat().st_size for p in files}


def check_while_open(what, act, folder, before):
    """Run setup or the uninstaller over the open app: all or nothing."""
    code = act()
    # Time for a copy of the uninstaller that goes on alone.
    wait_for(lambda: is_removed(folder), 20)
    if contents(folder) != before:
        wait_for(lambda: is_removed(folder), 100)
    if what == "uninstall" and is_removed(folder):
        check(code == 0, f"{what} over the open app finished (exit code {code})")
        return
    after = contents(folder)
    changed = sorted(name for name in before.keys() | after.keys() if before.get(name) != after.get(name))
    check(not changed, f"{what} over the open app (exit code {code}) damages no file {changed[:20] or ''}")
    check((folder / "unins000.exe").is_file(), f"{what} over the open app keeps the uninstaller")
    check(uninstall_entry(folder), f"{what} over the open app keeps the entry in the list of apps")
    check(len(shortcuts()) == 1, f"{what} over the open app keeps the Start menu shortcut")


def check_open_app(installer, folder, sample, env, logs):
    app = folder / "agentic-reader.exe"
    before = contents(folder)
    need(len(before) > 5, f"the installed files can be listed ({len(before)})")
    setup = [str(installer), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/SP-"]
    setup += [f"/LOG={logs / 'setup-open.log'}", f"/DIR={folder}"]
    with open_app(app, folder, sample, env, logs):
        check_while_open("setup", lambda: subprocess.run(setup, timeout=900).returncode, folder, before)
    with open_app(app, folder, sample, env, logs):
        log = logs / "uninstall-open.log"
        check_while_open("uninstall", lambda: uninstall_silently(folder, log), folder, before)


def first_round(installer, folder, sample, seconds, version, signed, work):
    env = clean_env(work)
    install(installer, folder, work / "install-1.log")
    app = folder / "agentic-reader.exe"
    need(app.is_file(), "agentic-reader.exe is in the install folder")
    check(not running_from(folder), "a silent install starts nothing")
    uninstaller(folder)
    entry = uninstall_entry(folder)
    check(entry.get("DisplayVersion") == version, f"its version is {version} (got {entry.get('DisplayVersion')!r})")
    found = machine_traces()
    check(not found, f"nothing is installed for all users {found or ''}")
    links = shortcuts()
    check(len(links) == 1, f"one Start menu shortcut ({[str(p) for p in links]})")
    for link in links:
        data = link.read_bytes().lower()
        check(b"agentic-reader.exe" in data or "agentic-reader.exe".encode("utf-16-le") in data, "it starts the app")
    found = traces(CLASSES, ("agentic", str(folder).lower()))
    check(not found, f"the .pdf association is off by default {found or ''}")

    if signed:
        check_signed(installer, app, folder / "unins000.exe")

    sidecar = at(folder, "reader-sidecar", "reader-sidecar.exe")
    need((sidecar.parent / "_internal").is_dir(), "the sidecar's _internal folder is beside it")
    cli = sidecar.parent / "_internal" / "claude_agent_sdk" / "_bundled" / "claude.exe"
    need(cli.is_file(), "the sidecar folder has the bundled CLI")
    pdftoppm = at(folder, "reader-sidecar", "tools", "pdftoppm.exe")
    check_dependencies(app, sidecar, pdftoppm, cli)
    check_pdftoppm(pdftoppm, sample, work, env)
    check_sidecar(sidecar, work, env)
    check_app(app, folder, sample, seconds, env, work)
    uninstall(folder, work / "uninstall-1.log")


def second_round(installer, folder, sample, work):
    before = (values(CLASSES + r"\.pdf") or {}).get("")
    install(installer, folder, work / "install-2.log", f"/MERGETASKS={TASK}")
    ids = [name for name in values(OPEN_WITH) or {} if "agentic" in name.lower()]
    if check(len(ids) == 1, f"with /MERGETASKS={TASK} the app is one of the programs for .pdf (found {ids})"):
        command = (values(rf"{CLASSES}\{ids[0]}\shell\open\command") or {}).get("")
        expected = f'"{folder}\\agentic-reader.exe" "%1"'
        check(str(command).lower() == expected.lower(), f"its open command is {expected} (got {command!r})")
    check((values(CLASSES + r"\.pdf") or {}).get("") == before, "another program's default for .pdf is not replaced")
    check_open_app(installer, folder, sample, clean_env(work), work)
    if is_removed(folder):
        check_removed(folder)
    else:
        uninstall(folder, work / "uninstall-2.log")
    check((values(CLASSES + r"\.pdf") or {}).get("") == before, "uninstall does not change the default for .pdf")


def run(installer, sample, seconds, version, signed, work):
    folder = work / "install" / NAME  # a space, as in the real folder
    project = work / "My project"
    project.mkdir()
    document = project / "sample.pdf"
    shutil.copy2(sample, document)
    kept = [document, project / "notes.md", Path(os.environ["APPDATA"], "agentic-reader", MARKER)]
    for path in kept[1:]:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(MARKER, encoding="utf-8")
    set_value(SETTINGS, MARKER, "kept")
    set_value(OPEN_WITH, MARKER, "")
    try:
        first_round(installer, folder, document, seconds, version, signed, work)
        second_round(installer, folder, document, work)
        for path in kept:
            check(path.is_file(), f"uninstall keeps {path}")
        check((values(SETTINGS) or {}).get(MARKER) == "kept", f"uninstall keeps HKCU\\{SETTINGS}")
        check(MARKER in (values(OPEN_WITH) or {}), "uninstall keeps other programs' .pdf entries")
    finally:
        kept[-1].unlink(missing_ok=True)
        drop_value(SETTINGS, MARKER)
        drop_value(OPEN_WITH, MARKER)


def main():
    parser = argparse.ArgumentParser(description="Install, check and uninstall the built Windows installer.")
    parser.add_argument("installer", type=Path, metavar="INSTALLER")
    parser.add_argument("--sample", type=Path, default=ROOT / "tests" / "data" / "sample.pdf", metavar="PDF")
    parser.add_argument("--seconds", type=float, default=10, metavar="N", help="how long the app must stay up")
    parser.add_argument("--signed", choices=("true", "false"), default="false", help="whether to expect signatures")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("needs Windows")
    for path in (args.installer, args.sample):
        if not path.is_file():
            parser.error(f"{path} is not a file")
    if any("agentic reader" in str((values(f"{UNINSTALL}\\{n}") or {}).get("DisplayName", "")).lower() for n in subkeys(UNINSTALL)):
        parser.error("Agentic Reader is already installed for this user")

    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(\s*agentic-reader\s+VERSION\s+([0-9.]+)", cmake)[1]
    check(args.installer.name == f"agentic-reader-{version}-setup.exe", f"the installer is agentic-reader-{version}-setup.exe")
    # realpath, because TEMP on CI is a short name such as RUNNER~1.
    work = Path(os.path.realpath(tempfile.mkdtemp(prefix="m83-")))
    try:
        run(args.installer.resolve(), args.sample.resolve(), args.seconds, version, args.signed == "true", work)
    except Stop:
        print("m8.3: stopped, the remaining checks did not run")
    if failures:
        print(f"m8.3: {len(failures)} failed. Logs and files are in {work}")
        return 1
    shutil.rmtree(work, ignore_errors=True)
    print("m8.3: OK")
    return 0


if __name__ == "__main__":
    # Before any output: paths can hold characters the console code page lacks.
    sys.stdout.reconfigure(errors="backslashreplace")
    sys.exit(main())

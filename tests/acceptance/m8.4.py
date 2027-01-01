#!/usr/bin/env python3
"""M8.4 check of the built .dmg. Runs on an Apple silicon Mac, in CI.

usage: python tests/acceptance/m8.4.py DMG [--signed true|false] [--sample PDF] [--seconds N]

Exit status: 0 pass, 1 a check failed, 2 it could not run (not such a Mac, or
bad arguments). It needs Python 3.11 and what macOS itself has, no Xcode, except
that `--signed true` uses `xcrun stapler`.

It copies the app into a temporary folder and starts it there twice: directly
with a small PATH, and through `open` with a PDF, as Finder does. The second one
gets more PDFs while it runs. The app writes to the current user's settings and log, so use a CI runner or a test account. It
sends nothing to Claude. sidecar/tests/test_macos_app.py checks the scripts and the
workflow without a Mac.

Interfaces chosen where the spec is silent, each with its reason:

- DMG is named agentic-reader-<version>-macos-arm64.dmg, with the version from
  CMakeLists.txt. The name says which Macs it runs on, because it is not universal.
- It holds `Agentic Reader.app` and a link to /Applications, nothing else.
- The executable is Contents/MacOS/agentic-reader. wxWidgets names the settings
  and the log folder after it, so they match the other systems.
- The bundle ID is the `id:` of the Flatpak manifest, so a new ID cannot be
  forgotten here.
- LSMinimumSystemVersion is 13.0, and no shipped file was built for a newer macOS.
  Otherwise macOS 13 starts the app and it crashes. A file that does not say what it
  was built for fails.
- Every Mach-O file has its own valid signature, made after linking. `codesign
  --deep` does not look into Contents/Resources, so each file is checked.
- Every program has the hardened runtime, also with an ad hoc signature. Missing
  entitlements then fail here, and not on the day the certificate arrives.
- The Claude CLI has the signature it came with: Developer ID, a team, the hardened
  runtime and its JIT rights. Only the sidecar has an exception of ours, for its
  Python library. The app and pdftoppm read files from strangers and have none.
- `--signed true` also wants one team for all other files, a stapled
  ticket on the .dmg, and Gatekeeper's yes.
- The opened document is read from .reader/project.json, which the app writes for a
  saved project. Window titles need a permission that a runner may not give.
- The window list comes from CoreGraphics through osascript, which needs no
  permission. No answer, or an empty list, is a failure.
- The app is asked to quit as the Dock does it. A signal would skip its own cleanup.
- Time: every command has a limit, and all of them share BUDGET seconds.
- Logs stay in TMPDIR/m84-*/*.log after a failure, with any crash reports. After a
  pass that folder is removed. TMPDIR/m84-window.png is always left for a person to
  look at. No check reads it, because a runner may only show the wallpaper.
"""

import argparse
import contextlib
import json
import os
import platform
import plistlib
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
BUDGET = 150
SIDECAR = "Contents/Resources/reader-sidecar"
OLDEST = (13, 0)
# Only a Developer ID certificate has this field.
DEVELOPER_ID = "anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.13] exists"
PAGE = 1  # the second page of the sample
LIBRARY_RIGHT = "com.apple.security.cs.disable-library-validation"
CLI = f"{SIDECAR}/_internal/claude_agent_sdk/_bundled/claude"
SYSTEM = ("/usr/lib/", "/System/")
# Data of macOS that it maps into every app and does not let this script read: the settings of
# its log, whose file is already deleted, and the list of events that it counts.
SYSTEM_DATA = re.compile(r"/Library/Preferences/Logging/\.plist-cache\.\w+|/private/var/db/analyticsd/events\.allowlist")
TOOLS = {
    "codesign": "/usr/bin/codesign",
    "ditto": "/usr/bin/ditto",
    "hdiutil": "/usr/bin/hdiutil",
    "lsof": "/usr/sbin/lsof",
    "open": "/usr/bin/open",
    "osascript": "/usr/bin/osascript",
    "screencapture": "/usr/sbin/screencapture",
    "spctl": "/usr/sbin/spctl",
    "xcrun": "/usr/bin/xcrun",
}

failures = []
started = time.monotonic()


def check(ok, message):
    print(f"m8.4: {'ok  ' if ok else 'FAIL'} {message}", flush=True)
    if not ok:
        failures.append(message)
    return bool(ok)


class Stop(Exception):
    """Later checks make no sense after this failure."""


def need(ok, message):
    if not check(ok, message):
        raise Stop


def limit(seconds):
    """`seconds`, or what is left of the whole script's time."""
    left = BUDGET - (time.monotonic() - started)
    if left <= 0:
        need(False, f"the script finishes in {BUDGET} s")
    return min(seconds, left)


def wait_for(condition, seconds):
    """The first true value of `condition`, or its last false one."""
    end = time.monotonic() + limit(seconds)
    while True:
        value = condition()
        if value or time.monotonic() > end:
            return value
        time.sleep(0.5)


class Result:
    def __init__(self, code, out, err):
        self.code, self.out, self.err = code, out, err

    @property
    def text(self):
        return (self.out + self.err).decode("utf-8", "replace").strip()


def run(command, seconds, log, **options):
    """Run a command to its end. One that does not end in time stops the script."""
    command = [str(part) for part in command]
    try:
        proc = subprocess.run(
            command, stdin=subprocess.DEVNULL, capture_output=True, timeout=limit(seconds), **options
        )
    except subprocess.TimeoutExpired:
        need(False, f"`{' '.join(command)[:300]}` ends in time")
    result = Result(proc.returncode, proc.stdout, proc.stderr)
    with open(log, "a", encoding="utf-8") as file:
        file.write(f"$ {' '.join(command)}\nexit code {result.code}\n{result.text}\n\n")
    return result


class Mac:
    """The tools of macOS. `work` gets their log."""

    def __init__(self, work):
        self.log = work / "commands.log"

    def tool(self, name, *args, seconds=30):
        return run([TOOLS[name], *args], seconds, self.log)

    def script(self, code, seconds=15):
        """The JSON value that JavaScript for Automation returns."""
        result = self.tool("osascript", "-l", "JavaScript", "-e", code, seconds=seconds)
        try:
            return json.loads(result.out) if result.code == 0 else None
        except ValueError:
            return None

    def windows(self):
        """The visible windows of all programs: pid, layer, width, height."""
        found = self.script(
            "ObjC.import('CoreGraphics');"
            "const list = ObjC.deepUnwrap(ObjC.castRefToObject($.CGWindowListCopyWindowInfo(1, 0)));"
            "JSON.stringify(list.map(w => ({pid: w.kCGWindowOwnerPID, layer: w.kCGWindowLayer,"
            " width: w.kCGWindowBounds.Width, height: w.kCGWindowBounds.Height})))"
        )
        # The menu bar and the Dock are always there, so an empty list is no answer.
        need(isinstance(found, list) and found, "macOS lists the windows on screen")
        return found

    def ask_to_quit(self, pid):
        return self.script(
            "ObjC.import('AppKit');"
            f"const app = $.NSRunningApplication.runningApplicationWithProcessIdentifier({int(pid)});"
            "JSON.stringify(app.isNil() ? null : Boolean(app.terminate))"
        )

    def processes(self):
        """(pid, path of the executable) of every process this user may look at."""
        import ctypes

        lib = ctypes.CDLL("/usr/lib/libproc.dylib")
        pids = (ctypes.c_int * 20000)()
        count = lib.proc_listallpids(pids, ctypes.sizeof(pids))
        found = []
        for pid in pids[: max(count, 0)]:
            buffer = ctypes.create_string_buffer(4096)
            if pid > 0 and lib.proc_pidpath(pid, buffer, len(buffer)) > 0:
                found.append((pid, os.fsdecode(buffer.value)))
        return found

    def mapped_files(self, pid):
        """The files that hold code or data mapped into the process."""
        result = self.tool("lsof", "-nP", "-w", "-a", "-p", str(pid), "-d", "txt", "-Fn")
        lines = result.out.decode("utf-8", "replace").splitlines()
        return [line[1:] for line in lines if line.startswith("n/")]


# Mach-O files. The same information as `otool -l` and `codesign -d`, without Xcode.

ARM64 = 0x0100000C
EXECUTE = 2
ADHOC, RUNTIME, LINKER_SIGNED = 0x2, 0x10000, 0x20000


def is_macho(path):
    with open(path, "rb") as file:
        head = file.read(8)
    if head[:4] == b"\xcf\xfa\xed\xfe":
        return True
    # A Java class starts like a universal file, but has a large number there.
    return head[:4] in (b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf") and 0 < struct.unpack(">I", head[4:])[0] < 20


class MachO:
    """The arm64 part of a Mach-O file."""

    def __init__(self, path):
        data = Path(path).read_bytes()
        start = 0
        if data[:3] == b"\xca\xfe\xba":
            wide = data[3] == 0xBF
            for i in range(struct.unpack_from(">I", data, 4)[0]):
                if wide:
                    cpu, _, offset = struct.unpack_from(">IIQ", data, 8 + 32 * i)
                else:
                    cpu, _, offset = struct.unpack_from(">III", data, 8 + 20 * i)
                if cpu == ARM64:
                    start = offset
                    break
            else:
                raise ValueError("has no arm64 code")
        magic, cpu, _, self.kind, count, _ = struct.unpack_from("<6I", data, start)
        if magic != 0xFEEDFACF:
            raise ValueError("not a 64-bit Mach-O file")
        if cpu != ARM64:
            raise ValueError("has no arm64 code")
        self.needs, self.rpaths, self.id, self.minimum = [], [], None, None
        self.flags, self.identifier, self.team, self.cms, self.entitlements = None, None, None, False, {}
        position = start + 32
        for _ in range(count):
            command, size = struct.unpack_from("<II", data, position)
            if command in (0xC, 0x20, 0x80000018, 0x8000001F, 0x80000023, 0xD, 0x8000001C):
                at = position + struct.unpack_from("<I", data, position + 8)[0]
                text = data[at : position + size].split(b"\0")[0].decode()
                if command == 0xD:
                    self.id = text
                elif command == 0x8000001C:
                    self.rpaths.append(text)
                else:
                    self.needs.append((text, command == 0x80000018))
            elif command in (0x24, 0x32):
                version = struct.unpack_from("<I", data, position + (8 if command == 0x24 else 12))[0]
                self.minimum = (version >> 16, version >> 8 & 0xFF)
            elif command == 0x1D:
                self.read_signature(data, start + struct.unpack_from("<I", data, position + 8)[0])
            position += size

    def read_signature(self, data, base):
        magic, _, count = struct.unpack_from(">3I", data, base)
        if magic != 0xFADE0CC0:
            raise ValueError("has a damaged signature")
        for i in range(count):
            slot, offset = struct.unpack_from(">II", data, base + 12 + 8 * i)
            blob = base + offset
            size = struct.unpack_from(">I", data, blob + 4)[0]
            if slot == 0:
                version, self.flags, _, name = struct.unpack_from(">4I", data, blob + 8)
                self.identifier = data[blob + name :].split(b"\0", 1)[0].decode()
                team = struct.unpack_from(">I", data, blob + 48)[0] if version >= 0x20200 else 0
                self.team = data[blob + team :].split(b"\0", 1)[0].decode() if team else None
            elif slot == 5:
                self.entitlements = plistlib.loads(data[blob + 8 : blob + size])
            elif slot == 0x10000:
                self.cms = size > 8


def inside(path, folder):
    path, folder = os.path.realpath(path), os.path.realpath(folder)
    return path == folder or path.startswith(folder + "/")


def machos(app):
    """{path in the app: MachO} of every Mach-O file. Links are not followed."""
    found = {}
    for path in sorted(app.rglob("*")):
        if path.is_file() and not path.is_symlink() and is_macho(path):
            name = str(path.relative_to(app))
            try:
                found[name] = MachO(path)
            except ValueError as error:
                check(False, f"{name}: {error}")
    return found


def program_of(name, found):
    """The program that loads the library `name`, for @executable_path."""
    if found[name].kind == EXECUTE:
        return name
    return f"{SIDECAR}/reader-sidecar" if name.startswith(SIDECAR + "/") else "Contents/MacOS/agentic-reader"


def dependency_problems(app, found):
    """Needed libraries that are neither in the app nor part of macOS."""
    problems = []
    for name, file in found.items():
        program = program_of(name, found)

        def expand(text, owner):
            text = text.replace("@loader_path", str((app / owner).parent))
            return text.replace("@executable_path", str((app / program).parent))

        rpaths = [expand(rpath, name) for rpath in file.rpaths]
        if program != name and program in found:
            rpaths += [expand(rpath, program) for rpath in found[program].rpaths]
        for rpath in file.rpaths:
            # Some Python packages keep such a folder. The check of each library below is enough.
            if name.startswith(f"{SIDECAR}/_internal/"):
                continue
            if not rpath.startswith("@") and not (rpath.rstrip("/") + "/").startswith(SYSTEM):
                problems.append(f"{name} searches {rpath}, a folder of the build machine")
        if file.id and not file.id.startswith("@") and not name.startswith(SIDECAR + "/"):
            problems.append(f"{name} has the install name {file.id}")
        for text, weak in file.needs:
            if text.startswith(SYSTEM):
                continue
            if text.startswith("@rpath/"):
                places = [f"{rpath.rstrip('/')}/{text[7:]}" for rpath in rpaths]
            else:
                places = [expand(text, name)]
            hits = [place for place in places if place.startswith("/") and os.path.isfile(place)]
            if not hits and not weak:
                problems.append(f"{name} needs {text}, which is not in the app")
            elif hits and not inside(hits[0], app):
                problems.append(f"{name} loads {hits[0]}, which is outside the app")
    return problems


def link_problems(app):
    """Links that lead out of the app or nowhere, and frameworks that lost theirs."""
    problems = []
    for path in sorted(app.rglob("*")):
        name = path.relative_to(app)
        if path.is_symlink():
            if os.path.isabs(os.readlink(path)) or not inside(path, app):
                problems.append(f"{name} leads out of the app")
            elif not path.exists():
                problems.append(f"{name} leads nowhere")
        elif path.is_dir() and path.suffix == ".framework" and (path / "Versions").is_dir():
            entries = [p for p in path.iterdir() if p.name != "Versions"] + [path / "Versions" / "Current"]
            problems += [f"{p.relative_to(app)} is not a link" for p in entries if not p.is_symlink()]
    return problems


def signature_problems(found, signed):
    problems = []
    teams = {file.team for name, file in found.items() if name != CLI}
    for name, file in found.items():
        if file.flags is None:
            problems.append(f"{name} is not signed")
            continue
        if file.flags & LINKER_SIGNED:
            problems.append(f"{name} has only the linker's signature")
        if file.kind == EXECUTE and not file.flags & RUNTIME:
            problems.append(f"{name} does not use the hardened runtime")
        if file.entitlements.get("com.apple.security.get-task-allow"):
            problems.append(f"{name} lets debuggers in, which notarization refuses")
        if (signed or name == CLI) and (file.flags & ADHOC or not file.cms or not file.team):
            problems.append(f"{name} has no certificate")
        extra = set(file.entitlements) - ({LIBRARY_RIGHT} if name == f"{SIDECAR}/reader-sidecar" else set())
        if name != CLI and extra:
            problems.append(f"{name} has rights it does not need: {sorted(extra)}")
    if signed and len(teams) != 1:
        problems.append(f"the files have more than one team: {sorted(map(str, teams))}")
    return problems


# Checks


def app_id():
    [manifest] = (ROOT / "packaging" / "linux").glob("*.yml")
    return re.search(r"^(?:app-)?id:\s*(\S+)", manifest.read_text(encoding="utf-8"), re.M)[1]


def version_tuple(text):
    parts = [int(part) for part in re.findall(r"\d+", str(text))[:2]]
    return tuple(parts + [0] * (2 - len(parts)))


@contextlib.contextmanager
def mounted(mac, dmg, folder):
    folder.mkdir()
    result = mac.tool("hdiutil", "attach", "-nobrowse", "-readonly", "-noautoopen", "-mountpoint", folder, dmg, seconds=60)
    try:
        need(result.code == 0 and os.path.ismount(folder), f"the .dmg can be opened {result.text[-500:] if result.code else ''}")
        yield folder
    finally:
        # The limits here do not depend on BUDGET, so a late failure still cleans up.
        for force in ([], ["-force"]):
            if os.path.ismount(folder):
                with contextlib.suppress(subprocess.TimeoutExpired):
                    subprocess.run([TOOLS["hdiutil"], "detach", str(folder), *force], capture_output=True, timeout=15)


def copy_out(mac, dmg, work):
    with mounted(mac, dmg, work / "mounted") as volume:
        entries = {path.name for path in volume.iterdir() if not path.name.startswith(".")}
        need(f"{NAME}.app" in entries, f"the .dmg holds {NAME}.app (found {sorted(entries)})")
        check(entries == {f"{NAME}.app", "Applications"}, f"the .dmg holds the app and Applications only {sorted(entries)}")
        link = volume / "Applications"
        check(link.is_symlink() and os.readlink(link) == "/Applications", "Applications is a link to /Applications")
        app = work / "Apps" / f"{NAME}.app"  # a space, as in the real name
        app.parent.mkdir()
        result = mac.tool("ditto", volume / f"{NAME}.app", app, seconds=60)
        need(result.code == 0, f"the app can be copied out {result.text[-500:] if result.code else ''}")
    check(not os.path.ismount(work / "mounted"), "the .dmg is closed again, so the app runs without it")
    return app


def check_info(app, version, found):
    path = app / "Contents" / "Info.plist"
    need(path.is_file(), "the app has an Info.plist")
    text = path.read_bytes()
    # A damaged file raises, which ends the script as a failure.
    info = plistlib.loads(text)
    check(not re.search(rb"\$[{(]|@\w+@", text), "Info.plist has no unreplaced variable")
    for key, expected in {
        "CFBundleIdentifier": app_id(),
        "CFBundleExecutable": "agentic-reader",
        "CFBundleName": NAME,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": version,
        "CFBundleVersion": version,
        "NSHighResolutionCapable": True,
    }.items():
        check(info.get(key) == expected, f"Info.plist: {key} is {expected!r} (got {info.get(key)!r})")
    types = [t for t in info.get("CFBundleDocumentTypes", []) if "com.adobe.pdf" in t.get("LSItemContentTypes", [])]
    check(len(types) == 1, f"Info.plist: PDF is a document type ({info.get('CFBundleDocumentTypes')})")
    stated = info.get("LSMinimumSystemVersion")
    check(version_tuple(stated) == OLDEST, f"Info.plist: LSMinimumSystemVersion is {OLDEST} (got {stated!r})")
    problems = [f"{name}: {file.minimum}" for name, file in found.items() if not file.minimum or file.minimum > OLDEST]
    check(found and not problems, f"all {len(found)} programs and libraries run on macOS {OLDEST} {problems[:20] or ''}")


def check_files(app):
    """The programs, which must be at their places and executable."""
    programs = [
        app / "Contents/MacOS/agentic-reader",
        app / SIDECAR / "reader-sidecar",
        app / CLI,
        app / SIDECAR / "tools/pdftoppm",
    ]
    for path in programs:
        name = path.relative_to(app)
        need(path.is_file() and is_macho(path), f"{name} is in the app")
        need(os.access(path, os.X_OK), f"{name} is executable")
    return programs


def check_signatures(mac, app, found, signed, work):
    pdftoppm = f"{SIDECAR}/tools/pdftoppm"
    # First that codesign really looks at the content.
    damaged = work / "damaged"
    data = bytearray((app / pdftoppm).read_bytes())
    data[len(data) // 3] ^= 0xFF
    damaged.write_bytes(data)
    check(mac.tool("codesign", "--verify", "--strict", damaged).code != 0, "codesign refuses a damaged file")
    result = mac.tool("codesign", "--verify", "--deep", "--strict", "--verbose=2", app, seconds=60)
    check(result.code == 0, f"codesign accepts the app {result.text[-1000:] if result.code else ''}")
    result = mac.tool("codesign", "--verify", "--strict", *[app / name for name in found], seconds=60)
    check(result.code == 0, f"codesign accepts all {len(found)} programs and libraries {result.text[-1000:] if result.code else ''}")
    problems = signature_problems(found, signed)
    check(not problems, f"every file is signed as it should be {problems[:20] or ''}")
    main = found["Contents/MacOS/agentic-reader"]
    check(main.identifier == app_id(), f"the app is signed as {app_id()} (got {main.identifier!r})")
    result = mac.tool("codesign", "--verify", "--strict", f"-R={DEVELOPER_ID}", app / CLI)
    check(result.code == 0, f"the CLI has a Developer ID signature {result.text[-500:] if result.code else ''}")
    if not signed:
        # The same question about a file without one, so that the answer above means something.
        other = mac.tool("codesign", "--verify", "--strict", f"-R={DEVELOPER_ID}", app / pdftoppm)
        check(other.code != 0, "codesign can tell a Developer ID from an ad hoc signature")
    rights = found[CLI].entitlements
    for key in ("allow-jit", "allow-unsigned-executable-memory"):
        check(rights.get(f"com.apple.security.cs.{key}") is True, f"the CLI, a JIT runtime, has {key}")


def check_gatekeeper(mac, dmg, app):
    result = mac.tool("xcrun", "stapler", "validate", dmg)
    check(result.code == 0, f"the notarization ticket is on the .dmg {result.text[-500:] if result.code else ''}")
    # The source is checked too, because spctl accepts everything while Gatekeeper is off.
    result = mac.tool("spctl", "--assess", "--type", "open", "--context", "context:primary-signature", "--verbose=2", dmg)
    check(result.code == 0 and "source=Notarized Developer ID" in result.text, f"Gatekeeper accepts the .dmg ({result.text})")
    result = mac.tool("spctl", "--assess", "--type", "execute", "--verbose=2", app)
    check(result.code == 0 and "source=Notarized Developer ID" in result.text, f"Gatekeeper accepts the app ({result.text})")


def user_env():
    """What launchd gives an app that is started from Finder."""
    keep = ("HOME", "USER", "LOGNAME", "SHELL", "TMPDIR", "__CF_USER_TEXT_ENCODING")
    env = {key: os.environ[key] for key in keep if key in os.environ}
    return {**env, "PATH": "/usr/bin:/bin:/usr/sbin:/sbin"}


def check_pdftoppm(exe, sample, work):
    def call(*args):
        return run([exe, *args], 30, work / "commands.log", env=user_env(), cwd=work)

    result = call("-v")
    check(result.code == 0 and "pdftoppm" in result.text, f"pdftoppm -v works (exit code {result.code}) {result.text[:200]}")
    # The bundled CLI calls it with these options.
    result = call("-jpeg", "-r", "100", "-f", "1", "-l", "1", sample, "page")
    pages = list(work.glob("page*.jpg"))
    check(
        result.code == 0 and len(pages) == 1 and pages[0].read_bytes()[:3] == b"\xff\xd8\xff",
        f"pdftoppm makes a JPEG of page 1 (exit code {result.code}) {result.text[:500]}",
    )
    # The plain format needs no decoder, so the text on the page can be checked.
    call("-gray", "-r", "50", "-f", "1", "-l", "1", sample, "plain")
    dark = 0
    for page in work.glob("plain*.pgm"):
        header = re.match(rb"P5\s+(\d+)\s+(\d+)\s+255\s", page.read_bytes())
        dark = sum(byte < 128 for byte in page.read_bytes()[header.end() :]) if header else 0
    check(dark > 50, f"the page has dark pixels, so its text is drawn ({dark})")


def check_cli(exe, work):
    # It runs JavaScript for this, so a missing JIT entitlement ends it here.
    result = run([exe, "--version"], 40, work / "commands.log", env=user_env(), cwd=work)
    ok = result.code == 0 and re.match(r"\d+\.\d+\.\d+", result.text)
    check(ok, f"the bundled CLI starts (exit code {result.code}) {result.text[:300]}")


def check_sidecar(exe, work):
    """The sidecar alone, with its log and exit code."""
    with open(work / "sidecar-alone.log", "wb") as log:
        proc = subprocess.Popen(
            [str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, env=user_env(), cwd=work
        )
        lines = queue.Queue()
        threading.Thread(target=lambda: [lines.put(line) for line in proc.stdout], daemon=True).start()
        try:
            try:
                first = lines.get(timeout=limit(30))
                message = json.loads(first)
            except (queue.Empty, ValueError):
                first = message = None
            good = isinstance(message, dict) and message.get("type") == "ready" and message.get("version")
            check(good, f"the sidecar's first line is ready (got {first!r})")
            check(proc.poll() is None, "the sidecar keeps running until its input ends")
            proc.stdin.close()
            try:
                code = proc.wait(timeout=limit(15))
            except subprocess.TimeoutExpired:
                code = "no exit in 15 s"
            check(code == 0, f"the sidecar exits 0 when its input ends (got {code})")
        finally:
            proc.kill()
    text = (work / "sidecar-alone.log").read_text(encoding="utf-8", errors="replace")
    check(text, "the sidecar writes a log")
    check("Traceback" not in text, f"the sidecar logs no traceback {text[-2000:] if 'Traceback' in text else ''}")


def app_log():
    return Path.home() / "Library" / "Application Support" / "agentic-reader" / "logs" / "sidecar.log"


def log_text():
    log = app_log()
    return log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""


def running_from(mac, app):
    processes = mac.processes()
    need(os.getpid() in [pid for pid, _ in processes], "the process list is complete enough to hold this script")
    return [(pid, path) for pid, path in processes if inside(path, app)]


def app_pids(mac, app):
    """The app, and for a moment the copy of it that starts the sidecar. The app is first."""
    exe = os.path.realpath(app / "Contents" / "MacOS" / "agentic-reader")
    return sorted(pid for pid, path in running_from(mac, app) if os.path.realpath(path) == exe)


def foreign_libraries(files, app):
    """Mapped Mach-O files that are neither in the app nor part of macOS.

    A file that cannot be read counts as one, except for SYSTEM_DATA.
    """
    foreign = []
    for path in files:
        # The same file has two paths. The long one only looks like a part of macOS.
        path = re.sub(r"^/System/Volumes/Data(?=/)", "", path)
        if path.startswith((*SYSTEM, "/Library/Apple/")) or inside(path, app):
            continue
        try:
            if is_macho(path):
                foreign.append(path)
        except OSError as error:
            if not SYSTEM_DATA.fullmatch(path):
                foreign.append(f"{path} ({error})")
    return foreign


def make_project(folder, sample, name, page=0):
    # With .reader the app saves which file is open.
    (folder / ".reader").mkdir(parents=True)
    state = {"version": 1, "open_file": None, "files": {name: {"last_page": page, "zoom": ""}}, "chats": []}
    (folder / ".reader" / "project.json").write_text(json.dumps(state), encoding="utf-8")
    shutil.copy2(sample, folder / name)
    return folder / name


def opened(document):
    """The file that the app says is open in the document's project."""
    try:
        state = json.loads((document.parent / ".reader" / "project.json").read_text(encoding="utf-8"))
        return state.get("open_file")
    except (OSError, ValueError):
        return None


def page_of(document):
    """The page that the app saved for the document, counted from 0."""
    try:
        state = json.loads((document.parent / ".reader" / "project.json").read_text(encoding="utf-8"))
        return state["files"][document.name]["last_page"]
    except (OSError, ValueError, LookupError):
        return None


def open_like_finder(app, document, work):
    result = run([TOOLS["open"], "-a", app, document], 30, work / "commands.log", env=user_env())
    need(result.code == 0, f"`open` accepts the app and {document.name} {result.text[:500]}")


def stop_all(mac, app):
    for pid, path in mac.processes():
        if inside(path, app):
            with contextlib.suppress(OSError):
                os.kill(pid, 9)


def check_app(mac, app, document, seconds, start, work, title, more=()):
    """Start the app with `start`, look at it, open `more` in it, and ask it to quit."""
    app_log().unlink(missing_ok=True)
    need(not running_from(mac, app), "nothing from the app runs yet")
    begin = time.monotonic()
    proc = start()
    try:
        pids = wait_for(lambda: app_pids(mac, app), 20)
        need(pids, f"{title}: the app starts (exit code {proc.poll() if proc else 'unknown'})")
        pid = proc.pid if proc else pids[0]

        def is_up():
            return pid in app_pids(mac, app)

        def own_windows():
            return [w for w in mac.windows() if w["pid"] == pid]

        def is_main(window):
            return window["layer"] == 0 and window["width"] >= 400 and window["height"] >= 300

        shown = wait_for(lambda: any(map(is_main, own_windows())) or not is_up(), 30)
        need(shown and is_up(), f"{title}: the app shows its window")
        ready = wait_for(lambda: "ready, sidecar version" in log_text(), 30)
        check(ready, f"{title}: the app's sidecar becomes ready (log: {log_text()[-1000:]!r})")
        print(f"m8.4: note {title}: ready after {time.monotonic() - begin:.0f} s", flush=True)
        name = document.name
        check(wait_for(lambda: opened(document) == name, 15), f"{title}: {name} is open (project.json says {opened(document)!r})")
        time.sleep(limit(seconds))
        need(is_up(), f"{title}: the app is still up after {seconds} s")

        sidecar = os.path.realpath(app / SIDECAR / "reader-sidecar")
        pids = [p for p, path in running_from(mac, app) if os.path.realpath(path) == sidecar]
        check(pids, f"{title}: the running sidecar is the one in the app ({running_from(mac, app)})")
        for who, one in [("app", pid)] + [("sidecar", p) for p in pids]:
            files = mac.mapped_files(one)
            need(any(inside(path, app) for path in files), f"{title}: the {who}'s loaded files can be listed ({len(files)})")
            foreign = foreign_libraries(files, app)
            check(not foreign, f"{title}: the {who} loads no library from outside the app and macOS {foreign or ''}")
        for later in more:
            open_like_finder(app, later, work)
            check(
                wait_for(lambda: opened(later) == later.name, 15),
                f"{title}: {later.name} opens in the running app (project.json says {opened(later)!r})",
            )
        if more:
            # Again, and at once again, as with an impatient double click. An unsaved folder has
            # no file that shows the page. tests/acceptance/m8.4.steps covers it.
            open_like_finder(app, more[-1], work)
            open_like_finder(app, more[-1], work)
            time.sleep(limit(3))
            again = page_of(more[-1])
            check(again == PAGE, f"{title}: opening {more[-1].name} again keeps its page (got {again!r})")
            check(app_pids(mac, app) == [pid], f"{title}: one app runs, the same as before ({app_pids(mac, app)}, was {pid})")
            count = len(list(filter(is_main, own_windows())))
            check(count == 1, f"{title}: it has one window ({count})")
            now = [p for p, path in running_from(mac, app) if os.path.realpath(path) == sidecar]
            check(now == pids, f"{title}: its sidecar was not started again ({now}, was {pids})")
        # Alerts are above normal windows, on the layer for modal panels.
        alerts = [w for w in own_windows() if w["layer"] == 8]
        check(not alerts, f"{title}: the app shows no alert {alerts or ''}")
        # For people. See the top of this file.
        mac.tool("screencapture", "-x", work.parent / "m84-window.png")

        check(mac.ask_to_quit(pid) is True, f"{title}: the app can be asked to quit")
        gone = wait_for(lambda: not app_pids(mac, app), 20)
        if check(gone, f"{title}: the app quits within 20 s when asked"):
            text = log_text()
            check("shutting down" in text, f"{title}: it stops its sidecar when it quits (log: {text[-500:]!r})")
            check("sidecar still running" not in text, f"{title}: the sidecar stops by itself (log: {text[-500:]!r})")
            if proc:
                code = proc.wait(timeout=limit(10))
                check(code == 0, f"{title}: the app exits 0 (got {code})")
        wait_for(lambda: not running_from(mac, app), 10)
        left = running_from(mac, app)
        check(not left, f"{title}: nothing keeps running {left or ''}")
    finally:
        stop_all(mac, app)
        with open(work / "app-sidecar.log", "a", encoding="utf-8") as file:
            file.write(f"== {title}\n{log_text()}\n")


def check_all(mac, dmg, sample, seconds, version, signed, work):
    app = copy_out(mac, dmg, work)
    programs = check_files(app)
    problems = link_problems(app)
    check(any(path.is_symlink() for path in (app / SIDECAR).rglob("*")) or not list(app.rglob("*.framework")),
          "the links in the sidecar folder are kept")
    check(not problems, f"every link stays in the app {problems[:20] or ''}")
    found = machos(app)
    pythons = [n for n in found if re.search(r"/_internal/(.*/)?(Python|libpython3[\d.]*\.dylib)$", n)]
    check(pythons, f"the sidecar folder has its Python ({len(found)} programs and libraries found)")
    problems = dependency_problems(app, found)
    check(not problems, f"every needed library is in the app or part of macOS {problems[:20] or ''}")
    check_info(app, version, found)
    check_signatures(mac, app, found, signed, work)
    if signed:
        check_gatekeeper(mac, dmg, app)

    # The app first: its sidecar then starts as slowly as on a user's Mac.
    first = make_project(work / "My project", sample, "sample.pdf")
    second = make_project(work / "Second project", sample, "from Finder.pdf")

    def directly():
        with open(work / "app.log", "ab") as log:
            exe = app / "Contents/MacOS/agentic-reader"
            return subprocess.Popen(
                [str(exe), str(first)], stdin=subprocess.DEVNULL, stdout=log, stderr=log, env=user_env(), cwd="/"
            )

    third = make_project(work / "Third project", sample, "while it runs.pdf", PAGE)

    check_app(mac, app, first, seconds, directly, work, "started directly")
    like_finder = lambda: open_like_finder(app, second, work)  # noqa: E731
    check_app(mac, app, second, seconds, like_finder, work, "opened with a PDF", [third])
    check_pdftoppm(programs[3], sample, work)
    check_cli(programs[2], work)
    check_sidecar(programs[1], work)


def keep_crash_reports(work, since):
    folder = Path.home() / "Library" / "Logs" / "DiagnosticReports"
    time.sleep(3)  # macOS writes them a moment after the crash
    for path in folder.glob("*.ips"):
        with contextlib.suppress(OSError):
            if re.match(r"(agentic-reader|reader-sidecar|claude|pdftoppm)", path.name) and path.stat().st_mtime > since:
                shutil.copy(path, work / f"crash-{path.stem}.log")


def give_up():
    print(f"m8.4: FAIL the script still runs after {BUDGET + 60} s", flush=True)
    os._exit(1)


def main():
    parser = argparse.ArgumentParser(description="Check the app in the built .dmg.")
    parser.add_argument("dmg", type=Path, metavar="DMG")
    parser.add_argument("--sample", type=Path, default=ROOT / "tests" / "data" / "sample.pdf", metavar="PDF")
    parser.add_argument("--seconds", type=float, default=5, metavar="N", help="how long the app must stay up")
    parser.add_argument("--signed", choices=("true", "false"), default="false", help="whether to expect a certificate")
    args = parser.parse_args()
    if sys.platform != "darwin" or platform.machine() != "arm64":
        parser.error("needs a Mac with Apple silicon")
    for path in (args.dmg, args.sample):
        if not path.is_file():
            parser.error(f"{path} is not a file")

    # For a call that no other limit can end.
    watchdog = threading.Timer(BUDGET + 60, give_up)
    watchdog.daemon = True
    watchdog.start()
    since = time.time()
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(\s*agentic-reader\s+VERSION\s+([0-9.]+)", cmake)[1]
    name = f"agentic-reader-{version}-macos-arm64.dmg"
    check(args.dmg.name == name, f"the .dmg is {name} (got {args.dmg.name})")
    # realpath, because /var is a link and process paths are not.
    work = Path(os.path.realpath(tempfile.mkdtemp(prefix="m84-")))
    try:
        check_all(Mac(work), args.dmg.resolve(), args.sample.resolve(), args.seconds, version, args.signed == "true", work)
    except Stop:
        print("m8.4: stopped, the remaining checks did not run")
    except Exception as error:
        # A surprise is a failure with its logs, not a lost run.
        import traceback

        traceback.print_exc()
        check(False, f"the script itself works ({error!r})")
    if failures:
        keep_crash_reports(work, since)
        shutil.rmtree(work / "Apps", ignore_errors=True)
        print(f"m8.4: {len(failures)} failed. Logs are in {work}")
        return 1
    shutil.rmtree(work, ignore_errors=True)
    print(f"m8.4: OK in {time.monotonic() - started:.0f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())

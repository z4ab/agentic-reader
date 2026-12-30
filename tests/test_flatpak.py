#!/usr/bin/env python3
"""M8.2 Flatpak check (ctest `flatpak`): the files in packaging/linux.

usage: tests/test_flatpak.py SOURCE_DIR

It reads files only. The build and the installed app are checked by
tests/acceptance/m8.2.sh. Exit status: 0 pass, 1 a rule failed, 2 bad usage or
PyYAML is missing.

Choices where the spec is silent, each with its reason:

- The sidecar folder is /app/lib/agentic-reader/reader-sidecar/, because the
  spec puts the M8.1 *folder* under /app/lib/agentic-reader/ and that folder is
  named reader-sidecar. tests/test_sidecar_packaged.cpp uses the same layout.
- `runtime-version` is a quoted whole number, 51 or newer. 51 was the stable
  GNOME runtime on Flathub on 2026-12-29, and a later update must not fail here.
- `command` is agentic-reader, the name of the CMake target.
- Sources are pinned (sha256 or a full commit) and no module gets the network
  while it builds, because the spec wants a build that is reproducible.
  `dir`, `file` without a URL, `inline`, `patch`, `script` and `shell` sources
  come from this repository and need no pin.
- Poppler is a module named `poppler` that sets -DENABLE_UTILS=ON, because the
  task note asks for a module "with its utilities". Stated, not left to the
  default, so that nobody turns it off without failing here.
- pdftoppm goes to /app/bin. Flatpak sets PATH to /app/bin:/usr/bin and the
  sidecar inherits it, so no PATH setup is needed. So `cleanup` must keep it,
  and the exact finish args leave no room for an --env=PATH.
- The module that installs the sidecar sets `no-debuginfo: true` and does not
  set `strip`. flatpak-builder strips every ELF file by default, and that cuts
  off the program appended to the bundled Claude CLI: it then runs as a bare
  JavaScript runtime. Checked with flatpak-builder 1.4.2.
- The desktop entry's Exec takes %f, because the app accepts one optional file
  path, not a list and not a file:// URL.
- The newest <release> in the metainfo is the version in CMakeLists.txt.
- <metadata_license> (the metainfo file's own licence) and <description> must
  be there, because flatpak-builder 1.4.2 fails without them. No rule on <project_license>: the
  repository has no LICENSE file yet (M8.0).
- The product is "Agentic Reader" and "Claude Code" appears in no visible text
  (tasks/README.md, R4).
"""

import configparser
import fnmatch
import re
import shlex
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

try:
    import yaml
except ImportError:
    print("flatpak: PyYAML is missing (apt install python3-yaml)", file=sys.stderr)
    sys.exit(2)

APP_ID = "io.github.zaid.AgenticReader"
NAME = "Agentic Reader"
COMMAND = "agentic-reader"
MIN_RUNTIME = 51
FINISH_ARGS = [
    "--filesystem=home",
    "--share=network",
    "--socket=fallback-x11",
    "--socket=wayland",
    "--talk-name=org.freedesktop.secrets",
]
SIDECAR_DIR = "/lib/agentic-reader/reader-sidecar"
# Paths under /app that `cleanup` must not remove.
KEEP = [
    "/bin/agentic-reader",
    "/bin/pdftoppm",
    f"{SIDECAR_DIR}/reader-sidecar",
    f"{SIDECAR_DIR}/_internal/claude_agent_sdk/_bundled/claude",
    f"{SIDECAR_DIR}/_internal/base_library.zip",
    f"/share/applications/{APP_ID}.desktop",
    f"/share/metainfo/{APP_ID}.metainfo.xml",
]
LOCAL_SOURCES = {"dir", "inline", "patch", "script", "shell"}

failures = []


def check(ok, message):
    if not ok:
        failures.append(message)
    return bool(ok)


def modules_of(entries, folder):
    """All modules, nested ones and ones in other files included."""
    for entry in entries or []:
        if isinstance(entry, str):
            path = folder / entry
            if check(path.is_file(), f"manifest: module file {entry} is missing"):
                loaded = yaml.safe_load(path.read_text(encoding="utf-8"))
                yield from modules_of(loaded if isinstance(loaded, list) else [loaded], path.parent)
            continue
        yield entry
        yield from modules_of(entry.get("modules"), folder)


def options_of(module):
    """The module's build options with the per-architecture ones merged in."""
    options = dict(module.get("build-options") or {})
    for extra in (options.get("arch") or {}).values():
        options.update(extra or {})
    return options


def removed_by(pattern, path):
    """Whether a flatpak-builder cleanup pattern removes `path` or a parent.

    A pattern that starts with / matches the whole path, any other one the
    file name.
    """
    parts = path.strip("/").split("/")
    for depth in range(1, len(parts) + 1):
        part = "/" + "/".join(parts[:depth])
        target = part if pattern.startswith("/") else parts[depth - 1]
        if fnmatch.fnmatchcase(target, pattern.rstrip("/") or "/"):
            return True
    return False


def check_source(where, source, folder):
    if isinstance(source, str):  # another file with a list of sources
        path = folder / source
        if check(path.is_file(), f"{where}: source file {source} is missing"):
            text = path.read_text(encoding="utf-8")
            loaded = yaml.safe_load(text)
            for item in loaded if isinstance(loaded, list) else [loaded]:
                check_source(where, item, path.parent)
        return
    kind = source.get("type")
    url = source.get("url")
    if kind == "git":
        check(
            re.fullmatch(r"[0-9a-f]{40}", str(source.get("commit", ""))),
            f"{where}: git source {url or source.get('path')} needs a full commit",
        )
    elif url:
        check(
            re.fullmatch(r"[0-9a-f]{64}", str(source.get("sha256", ""))),
            f"{where}: source {url} needs a sha256",
        )
    else:
        check(kind in LOCAL_SOURCES or source.get("path"), f"{where}: source {source} is not pinned")
    if url:
        check(url.startswith("https://"), f"{where}: source {url} must use https")


def check_manifest(path):
    manifest = yaml.safe_load(path.read_text(encoding="utf-8"))
    if not check(isinstance(manifest, dict), "manifest: not a mapping"):
        return

    ids = [manifest[key] for key in ("id", "app-id") if key in manifest]
    check(ids == [APP_ID], f"manifest: id is {ids}, expected one {APP_ID}")
    check(manifest.get("runtime") == "org.gnome.Platform", f"manifest: runtime is {manifest.get('runtime')!r}")
    check(manifest.get("sdk") == "org.gnome.Sdk", f"manifest: sdk is {manifest.get('sdk')!r}")
    version = manifest.get("runtime-version")
    check(
        isinstance(version, str) and version.isdigit() and int(version) >= MIN_RUNTIME,
        f"manifest: runtime-version is {version!r}, expected a quoted stable version, '{MIN_RUNTIME}' or newer",
    )
    check(manifest.get("command") == COMMAND, f"manifest: command is {manifest.get('command')!r}")
    check(
        sorted(manifest.get("finish-args") or []) == FINISH_ARGS,
        f"manifest: finish-args are {sorted(manifest.get('finish-args') or [])}, expected exactly {FINISH_ARGS}",
    )

    modules = list(modules_of(manifest.get("modules"), path.parent))
    if not check(modules, "manifest: no modules"):
        return

    for options, where in [(options_of(manifest), "manifest")] + [
        (options_of(m), f"module {m.get('name')}") for m in modules
    ]:
        for key in ("build-args", "test-args"):
            network = [a for a in options.get(key) or [] if a in ("--share=network", "--socket=session-bus")]
            check(not network, f"{where}: {key} has {network}, so the build is not reproducible")

    for module in modules:
        where = f"module {module.get('name')}"
        for source in module.get("sources") or []:
            check_source(where, source, path.parent)

    patterns = list(manifest.get("cleanup") or [])
    for module in modules:
        patterns += module.get("cleanup") or []
    for kept in KEEP:
        for pattern in patterns:
            check(not removed_by(pattern, kept), f"manifest: cleanup {pattern!r} removes /app{kept}")

    poppler = [m for m in modules if m.get("name") == "poppler"]
    if check(len(poppler) == 1, f"manifest: {len(poppler)} modules are named poppler, expected 1"):
        opts = [str(o) for o in poppler[0].get("config-opts") or []]
        utils = [o for o in opts if re.match(r"-DENABLE_UTILS(:\w+)?=", o)]
        check(
            len(utils) == 1 and utils[0].split("=", 1)[1].upper() in ("ON", "TRUE", "YES", "1"),
            f"module poppler: config-opts must set -DENABLE_UTILS=ON for pdftoppm, found {utils}",
        )
        moved = [o for o in opts if re.match(r"-DCMAKE_INSTALL_(PREFIX|BINDIR)\b", o)]
        check(not moved, f"module poppler: {moved} would move pdftoppm out of /app/bin")
        check(not poppler[0].get("disabled"), "module poppler: disabled")

    def commands(module):
        return "\n".join(str(c) for key in ("build-commands", "post-install") for c in module.get(key) or [])

    sidecar = [
        m
        for m in modules
        if re.search(r"(/app|\$\{?FLATPAK_DEST\}?)/lib/agentic-reader\b", commands(m))
        or str(options_of(m).get("prefix", "")).startswith("/app/lib/agentic-reader")
    ]
    if check(sidecar, "manifest: no module's commands install into /app/lib/agentic-reader/"):
        base = options_of(manifest)
        for module in sidecar:
            options = {**base, **options_of(module)}
            check(
                options.get("no-debuginfo") is True and not options.get("strip"),
                f"module {module.get('name')}: needs build-options `no-debuginfo: true` and no `strip`, "
                "or flatpak-builder breaks the bundled CLI",
            )


def check_desktop(path):
    parser = configparser.ConfigParser(interpolation=None, strict=True, delimiters=("=",), comment_prefixes=("#",))
    parser.optionxform = str
    try:
        parser.read_string(path.read_text(encoding="utf-8"))
        entry = parser["Desktop Entry"]
    except (configparser.Error, KeyError) as error:
        check(False, f"desktop: cannot read it: {error}")
        return
    check(entry.get("Type") == "Application", f"desktop: Type is {entry.get('Type')!r}")
    check(entry.get("Name") == NAME, f"desktop: Name is {entry.get('Name')!r}")
    check(entry.get("Icon") == APP_ID, f"desktop: Icon is {entry.get('Icon')!r}, expected {APP_ID}")
    mime = [m for m in entry.get("MimeType", "").split(";") if m]
    check(mime == ["application/pdf"], f"desktop: MimeType is {mime}, expected application/pdf")
    check(entry.get("MimeType", "").endswith(";"), "desktop: MimeType must end with a semicolon")
    words = shlex.split(entry.get("Exec", ""))
    check(words == [COMMAND, "%f"], f"desktop: Exec is {entry.get('Exec')!r}, expected `{COMMAND} %f`")
    check(entry.get("Terminal", "false") == "false", "desktop: Terminal must be false")
    check(entry.get("NoDisplay", "false") == "false", "desktop: NoDisplay hides the app")
    check("Claude Code" not in path.read_text(encoding="utf-8"), 'desktop: contains "Claude Code"')


def check_metainfo(path, version):
    try:
        root = ET.parse(path).getroot()
    except ET.ParseError as error:
        check(False, f"metainfo: not valid XML: {error}")
        return
    check(root.tag == "component", f"metainfo: root element is {root.tag}")
    check(root.get("type") == "desktop-application", f"metainfo: component type is {root.get('type')!r}")
    ids = [(e.text or "").strip() for e in root.findall("id")]
    check(ids == [APP_ID], f"metainfo: id is {ids}, expected {APP_ID}")
    names = [(e.text or "").strip() for e in root.findall("name")]
    check(NAME in names, f"metainfo: name is {names}")
    launch = [(e.text or "").strip() for e in root.findall("launchable[@type='desktop-id']")]
    check(launch == [f"{APP_ID}.desktop"], f"metainfo: launchable is {launch}, expected {APP_ID}.desktop")
    check((root.findtext("summary") or "").strip(), "metainfo: no summary")
    check((root.findtext("metadata_license") or "").strip(), "metainfo: no metadata_license")
    check(" ".join(root.findtext(f"description/{t}") or "" for t in ("p", "ul/li")).strip(), "metainfo: no description")
    releases = [r.get("version") for r in root.findall("releases/release")]
    # AppStream lists the newest release first.
    check(releases[:1] == [version], f"metainfo: newest release is {releases[:1]}, CMakeLists.txt has {version}")
    check("Claude Code" not in " ".join(root.itertext()), 'metainfo: contains "Claude Code"')


def check_icon(folder):
    icons = [p for p in (folder / f"{APP_ID}.svg", folder / f"{APP_ID}.png") if p.is_file()]
    if not check(icons, f"icon: neither {APP_ID}.svg nor {APP_ID}.png is in packaging/linux"):
        return
    for icon in icons:
        if icon.suffix == ".svg":
            try:
                tag = ET.parse(icon).getroot().tag
            except ET.ParseError as error:
                tag = str(error)
            check(tag == "{http://www.w3.org/2000/svg}svg", f"icon: {icon.name} is not an SVG ({tag})")
            continue
        data = icon.read_bytes()[:24]
        if check(data[:8] == b"\x89PNG\r\n\x1a\n" and len(data) == 24, f"icon: {icon.name} is not a PNG"):
            width, height = struct.unpack(">II", data[16:24])
            # flatpak refuses to export an icon larger than 512 pixels.
            check(width == height and 128 <= width <= 512, f"icon: {icon.name} is {width}x{height}")


def main():
    if len(sys.argv) != 2 or not (Path(sys.argv[1]) / "CMakeLists.txt").is_file():
        print("usage: tests/test_flatpak.py SOURCE_DIR", file=sys.stderr)
        return 2
    source = Path(sys.argv[1])
    folder = source / "packaging" / "linux"
    cmake = (source / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(\s*agentic-reader\s+VERSION\s+([0-9.]+)", cmake)
    if not version:
        print("flatpak: no project version in CMakeLists.txt", file=sys.stderr)
        return 2

    for suffix, run in (
        ("yml", check_manifest),
        ("desktop", check_desktop),
        ("metainfo.xml", lambda path: check_metainfo(path, version[1])),
    ):
        path = folder / f"{APP_ID}.{suffix}"
        if check(path.is_file(), f"packaging/linux/{path.name} is missing"):
            run(path)
    check_icon(folder)

    for failure in failures:
        print(f"flatpak: FAIL, {failure}")
    if failures:
        return 1
    print("flatpak: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

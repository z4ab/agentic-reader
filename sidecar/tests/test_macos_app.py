"""The macOS app's Info.plist, entitlements, sign script and CI job (M8.4).

These tests run on any OS. tests/acceptance/m8.4.py checks the built .dmg on a Mac.
The two share these interfaces, chosen where the spec is silent, each with its
reason:

packaging/macos/Info.plist.in

- CMake fills it in through MACOSX_BUNDLE_INFO_PLIST. The versions are variables,
  because CMakeLists.txt holds the version.
- The bundle ID is the `id:` of the Flatpak manifest, written here or in a
  CMakeLists.txt. The ID is a placeholder, so one place cannot be forgotten.
- The executable is `agentic-reader`. wxWidgets names the settings and the log
  after it. The bundle is `Agentic Reader.app`; the packaging step may rename it.
- PDF has LSHandlerRank `Alternate`: the app is offered for PDFs but does not take
  them over, as on Windows.
- Finder passes a document in an Apple event, not in argv. wxWidgets hands it to
  wxApp::MacOpenFiles, whose default does nothing here, so app/src overrides it.

packaging/macos/*.plist (entitlements)

- Only `disable-library-validation`, and only for the sidecar: its Python library has
  no team under an ad hoc signature. The Claude CLI brings its own JIT rights in
  its own signature. The app and pdftoppm are linked statically by vcpkg and read
  files from strangers, so they get no exception. m8.4.py runs all of them.
- No comments in them, because codesign's parser refuses some valid XML.

packaging/macos/sign_and_notarize.sh APP DMG

- Signs APP in place, makes DMG with APP and a link to /Applications, and replaces
  an older DMG. A user can run it the same way as CI.
- Without any variable in SECRETS it signs ad hoc and stops there. It uses the hardened
  runtime then too, so CI tests the entitlements before a certificate exists.
- With one of them it needs all five, and stops at once when one is missing or empty. A signed app without a ticket is of no use to anybody, so
  there is no state in between. The notary login is an App Store Connect API key,
  because it is a file and never on a command line. The two files are in base64.
- The bundled Claude CLI is not signed again. The script stops, and names it, unless
  it has a valid Developer ID signature with a team and the hardened runtime. The
  team itself is not fixed here. The stand-in answers `codesign --verify`, with
  `-R` too, and `codesign -d`, which prints to stderr as the real one does.
- Every other Mach-O file is signed by its own path, the inner ones first and the app
  last. `--deep` is not used: it skips Contents/Resources and gives every file the
  same entitlements.
- After a failure there is no DMG, also not the older one: nobody must take it for
  the result. Each test starts with an older one.
- `notarytool submit --wait` can exit 0 for a refused upload, so the script must look
  at the status. It then prints `notarytool log`, the only place with the reason.
- The tests run it with stand-ins for the tools of macOS. It must keep to options
  that the BSD and GNU tools share (`base64 --decode`, `find`, `mktemp -d`), and to
  bash 3.2, which macOS has. It calls the tools by name, not by path.

macOS 13

- `triplets/arm64-osx.cmake` is vcpkg's triplet of that name plus the deployment
  target. CMakeLists.txt sets VCPKG_OVERLAY_TRIPLETS and CMAKE_OSX_DEPLOYMENT_TARGET
  before project(), where the vcpkg toolchain and the compiler checks read them.
- The overlay is set on a Mac only and not in vcpkg-configuration.json, because the
  cache keys of all three systems hash that file. A key may name `triplets` only for
  macOS.

.github/workflows/build.yml

- One job of its own runs m8.4.py, on the runner label of the other macOS jobs,
  because it packs what they built for their architecture.
- `cpp` uploads the app as a tar file. upload-artifact drops links and modes.
- Order: the script without secrets, the script with them, m8.4.py, upload. Only the
  second step has a condition. The check then covers the file that ships.
- A failed check uploads the .dmg and the logs under another name. The picture of the
  window is uploaded in every case, for a person to look at.
- `HAS_CERT`-like values in the job's `env:`, as in the installer job (M8.3). Here it is
  true when any of the five secrets is set, so that a forgotten one is an error.
"""

import base64
import importlib.util
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
import yaml
from test_windows_installer import SECRET, evaluate, joined, strings

ROOT = Path(__file__).resolve().parents[2]
MACOS = ROOT / "packaging" / "macos"
TEMPLATE = MACOS / "Info.plist.in"
SCRIPT = MACOS / "sign_and_notarize.sh"
WORKFLOW = ROOT / ".github" / "workflows" / "build.yml"
CMAKE = (ROOT / "CMakeLists.txt", ROOT / "app" / "CMakeLists.txt")
RIGHTS = {"com.apple.security.cs.disable-library-validation"}
OLDEST = "13.0"
SECRETS = ("MACOS_CERT_P12", "MACOS_CERT_PASSWORD", "MACOS_NOTARY_KEY", "MACOS_NOTARY_KEY_ID", "MACOS_NOTARY_ISSUER")


def cmake_text() -> str:
    return "\n".join(re.sub(r"#[^\n]*", "", path.read_text(encoding="utf-8")) for path in CMAKE)


def app_id() -> str:
    [manifest] = (ROOT / "packaging" / "linux").glob("*.yml")
    return re.search(r"^(?:app-)?id:\s*(\S+)", manifest.read_text(encoding="utf-8"), re.M)[1]


# Info.plist


@pytest.fixture(scope="module")
def info() -> dict:
    assert TEMPLATE.is_file(), f"{TEMPLATE.relative_to(ROOT)} is missing"
    return plistlib.loads(TEMPLATE.read_bytes())


def test_cmake_builds_a_bundle_with_the_template():
    text = cmake_text()
    assert re.search(r"\bMACOSX_BUNDLE\b", text)
    assert re.search(r"\bMACOSX_BUNDLE_INFO_PLIST\s+[\"']?[^\s\"')]*packaging/macos/Info\.plist\.in\b", text)


def test_info_names_the_app(info):
    assert info["CFBundleExecutable"] in ("agentic-reader", "${MACOSX_BUNDLE_EXECUTABLE_NAME}")
    assert info["CFBundleName"] == "Agentic Reader"
    assert info.get("CFBundleDisplayName", "Agentic Reader") == "Agentic Reader"
    assert info["CFBundlePackageType"] == "APPL"
    assert b"claude code" not in TEMPLATE.read_bytes().lower()


def test_bundle_id_is_the_app_id_of_the_other_systems(info):
    value = info["CFBundleIdentifier"]
    if value != app_id():
        assert re.fullmatch(r"\$\{\w+\}|@\w+@", value), value
        assert re.search(rf"(?<![\w.]){re.escape(app_id())}(?![\w.])", cmake_text())


def test_version_comes_from_cmake(info):
    for key in ("CFBundleShortVersionString", "CFBundleVersion"):
        assert re.fullmatch(r"\$\{\w*VERSION\w*\}|@\w*VERSION\w*@", info[key]), f"{key} is {info[key]!r}"


def test_text_is_sharp(info):
    # Without it Retina screens show the pages blurred.
    assert info["NSHighResolutionCapable"] is True


def test_pdf_is_a_document_type_that_takes_nothing_over(info):
    [pdf] = info["CFBundleDocumentTypes"]
    assert pdf["LSItemContentTypes"] == ["com.adobe.pdf"]
    assert pdf["CFBundleTypeRole"] == "Viewer"
    assert pdf["LSHandlerRank"] == "Alternate"
    assert pdf["CFBundleTypeName"]


def test_the_app_opens_documents_from_finder():
    code = "\n".join(p.read_text(encoding="utf-8") for p in sorted((ROOT / "app" / "src").rglob("*.[ch]*")))
    code = re.sub(r"/\*.*?\*/|(?:^|(?<=\s))//[^\n]*", "", code, flags=re.S)
    assert re.search(r"\bvoid\s+(\w+::)?MacOpenFiles?\s*\(", code), "override wxApp::MacOpenFiles"


# macOS 13


def cmake_values(tmp_path: Path, code: str, names: list[str]) -> dict[str, str]:
    """The variables after `code`, run by CMake in script mode."""
    script = tmp_path / "script.cmake"
    script.write_text(code + "".join(f'\nmessage(STATUS "{name}=[${{{name}}}]")' for name in names))
    env = {key: value for key, value in os.environ.items() if key != "MACOSX_DEPLOYMENT_TARGET"}
    proc = subprocess.run(["cmake", "-P", str(script)], cwd=tmp_path, env=env, capture_output=True, text=True, timeout=60)
    assert proc.returncode == 0, proc.stderr
    found = dict(re.findall(r"^-- (\w+)=\[(.*)\]$", proc.stdout, re.M))
    assert set(found) == set(names), proc.stdout
    return found


def before_project(tmp_path: Path, system: str) -> dict[str, str]:
    """What CMakeLists.txt sets before project() on a computer with this system."""
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    start = f'set(CMAKE_HOST_SYSTEM_NAME {system})\nunset(CMAKE_HOST_APPLE)\nunset(CMAKE_HOST_UNIX)\nunset(CMAKE_HOST_WIN32)\n'
    start += {"Darwin": "set(CMAKE_HOST_APPLE 1)\nset(CMAKE_HOST_UNIX 1)\n", "Windows": "set(CMAKE_HOST_WIN32 1)\n"}.get(system, "")
    # CMake sets APPLE and its like only in project().
    start += "unset(APPLE)\nunset(UNIX)\nunset(WIN32)\n"
    for name in ("CMAKE_SOURCE_DIR", "CMAKE_CURRENT_SOURCE_DIR", "CMAKE_CURRENT_LIST_DIR"):
        start += f'set({name} "{ROOT}")\n'
    code = start + re.split(r"^project\(", text, flags=re.M)[0]
    return cmake_values(tmp_path, code, ["VCPKG_OVERLAY_TRIPLETS", "CMAKE_OSX_DEPLOYMENT_TARGET"])


def test_the_mac_build_is_for_macos_13(tmp_path):
    found = before_project(tmp_path, "Darwin")
    assert found["CMAKE_OSX_DEPLOYMENT_TARGET"] == OLDEST
    assert Path(found["VCPKG_OVERLAY_TRIPLETS"]).resolve() == ROOT / "triplets"


def test_info_states_macos_13(info):
    value = info["LSMinimumSystemVersion"]
    if value != OLDEST:
        name = re.fullmatch(r"\$\{(\w+)\}|@(\w+)@", value)
        name = name[1] or name[2]
        wanted = rf"\b{name}\s+[\"']?({re.escape(OLDEST)}|\$\{{CMAKE_OSX_DEPLOYMENT_TARGET\}})"
        assert name == "CMAKE_OSX_DEPLOYMENT_TARGET" or re.search(wanted, cmake_text()), value


def test_the_triplet_is_vcpkgs_own_for_macos_13(tmp_path):
    code = (ROOT / "triplets" / "arm64-osx.cmake").read_text(encoding="utf-8")
    wanted = {
        "VCPKG_TARGET_ARCHITECTURE": "arm64",
        "VCPKG_CRT_LINKAGE": "dynamic",
        "VCPKG_LIBRARY_LINKAGE": "static",
        "VCPKG_CMAKE_SYSTEM_NAME": "Darwin",
        "VCPKG_OSX_ARCHITECTURES": "arm64",
        "VCPKG_OSX_DEPLOYMENT_TARGET": OLDEST,
    }
    assert cmake_values(tmp_path, code, list(wanted)) == wanted


@pytest.mark.parametrize("system", ["Linux", "Windows"])
def test_other_systems_get_no_triplet(tmp_path, system):
    assert before_project(tmp_path, system)["VCPKG_OVERLAY_TRIPLETS"] == ""


def test_the_caches_of_other_systems_keep_their_keys():
    # x64-linux or x64-windows here would build every library of that system again.
    assert [path.name for path in (ROOT / "triplets").iterdir()] == ["arm64-osx.cmake"]
    config = json.loads((ROOT / "vcpkg-configuration.json").read_text(encoding="utf-8"))
    assert config == {"overlay-ports": ["./vcpkg-overlays"]}
    [cpp] = [
        job
        for job in yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))["jobs"].values()
        if any("cmake --build" in step.get("run", "") for step in job["steps"])
    ]
    hashed = "hashFiles('vcpkg.json', 'vcpkg-configuration.json', 'vcpkg-overlays/**')"
    keys = []
    for step in cpp["steps"]:
        if step.get("uses", "").startswith("actions/cache/"):
            assert step["with"]["path"] == "vcpkg-cache"
            keys += [step["with"]["key"], *step["with"].get("restore-keys", "").splitlines()]
    assert keys
    for key in keys:
        # Another part of the key must be empty on the other systems.
        assert "triplets" not in key or re.search(r"runner\.os\s*==\s*'macOS'\s*&&[^}]*triplets", key), key
        assert hashed in key or key == "vcpkg-${{ runner.os }}-", key


# Entitlements


def test_entitlements_are_what_python_needs():
    files = sorted(MACOS.glob("*.plist"))
    assert MACOS / "entitlements.plist" in files
    for path in files:
        rights = plistlib.loads(path.read_bytes())
        assert rights == dict.fromkeys(RIGHTS, True), path.name
        assert b"<!--" not in path.read_bytes(), path.name
        path.read_bytes().decode("ascii")


# The sign script, run with stand-ins for the tools of macOS

STAND_IN = r'''#!{python} -I
import json, os, re, shutil, sys
from pathlib import Path

name, args = Path(sys.argv[0]).name, sys.argv[1:]
if name == "xcrun":
    while args and args[0].startswith("-"):
        args.pop(0)
    if args[0] not in ("notarytool", "stapler", "altool"):
        os.execvp(args[0], args)
    name = args.pop(0)
LOG = Path(os.environ["FAKE_LOG"])
entry = {{"tool": name, "args": args}}


def end(code=0, out="", err=""):
    entry["code"] = code
    with open(LOG, "a") as file:
        file.write(json.dumps(entry) + "\n")
    sys.stdout.write(out)
    sys.stderr.write(err)
    sys.exit(code)


def macho(path):
    with open(path, "rb") as file:
        return file.read(4) in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe")


def options(with_value):
    """Splits args into options and files, also for `-fs -` and `--sign=x`."""
    found, files, rest = {{}}, [], list(args)
    while rest:
        arg = rest.pop(0)
        if arg.startswith("--"):
            key, equals, value = arg.partition("=")
            found[key] = value if equals else rest.pop(0) if key in with_value else True
        elif arg.startswith("-") and len(arg) > 1:
            for i, letter in enumerate(arg[1:], 2):
                if "-" + letter in with_value:
                    found["-" + letter] = arg[i:] or rest.pop(0)
                    break
                found["-" + letter] = True
        else:
            files.append(arg)
    return found, files


fail = os.environ.get("FAKE_FAIL", "")
if fail and name == fail.split(":", 1)[0] and any(arg.endswith(fail.split(":", 1)[1]) for arg in args):
    end(1, err=name + ": stand-in failure\n")

if name == "codesign":
    long = {{"--sign": "-s", "--options": "-o", "--force": "-f", "--display": "-d", "--verify": "-v", "--identifier": "-i"}}
    values = set(long) - {{"--force", "--display", "--verify"}} | {{"-s", "-o", "-i", "-r", "-R", "--test-requirement", "--entitlements", "--keychain"}}
    found, files = options(values | {{"--requirements", "--prefix"}})
    show = "-d" in found or "--display" in found
    # The level of detail: --verbose=2, --verbose and each v of -dvv.
    level = sum(arg.count("v") for arg in args if re.fullmatch("-[a-zA-Z]+", arg))
    level += int(found["--verbose"]) if str(found.get("--verbose", "")).isdigit() and found["--verbose"] is not True else "--verbose" in found
    found = {{long.get(key, key): value for key, value in found.items()}}
    if not files:
        end(2, err="codesign: usage\n")
    for file in files:
        if not os.path.exists(file):
            end(1, err=file + ": No such file or directory\n")
    if "-s" in found:
        entry["sign"] = [os.path.realpath(file) for file in files]
        entry["options"] = found
        if "--entitlements" in found:
            entry["rights"] = Path(found["--entitlements"]).read_text()
        if "-f" not in found and any(os.path.isdir(file) or macho(file) for file in files):
            end(1, err=files[0] + ": is already signed\n")
        end()
    cli = os.environ.get("FAKE_CLI", "good")
    if not files[0].endswith("/claude"):
        end()
    entry["asks"] = "-d" if show else "verify"
    if show:
        text = "Executable=" + files[0] + "\n"
        flags = {{"adhoc": "0x10002(adhoc,runtime)", "no runtime": "0x0(none)"}}.get(cli, "0x10000(runtime)")
        team = "not set" if cli in ("adhoc", "no team") else "Q6L2SF6YDW"
        kind = "Apple Development: Someone" if cli == "development" else "Developer ID Application: Anthropic PBC"
        if level >= 1:
            text += "Identifier=com.anthropic.claude-code\nFormat=Mach-O thin (arm64)\n"
            text += "CodeDirectory v=20500 size=458469 flags=" + flags + " hashes=14316+7 location=embedded\n"
            text += "Signature=adhoc\n" if cli == "adhoc" else "Signature size=9047\n"
            if level >= 2 and cli != "adhoc":
                text += "Authority=" + kind + " (Q6L2SF6YDW)\nAuthority=Developer ID Certification Authority\nAuthority=Apple Root CA\n"
            text += "TeamIdentifier=" + team + "\n"
        end(err=text)
    if cli == "damaged":
        end(1, err=files[0] + ": invalid signature (code or signature have been modified)\n")
    wanted = found.get("-R", found.get("--test-requirement"))
    if wanted is not None:
        # As in codesign: the value is text after one =, and a file name otherwise. In -R=x the
        # value is "=x", because a short option's value starts right after its letter.
        if not wanted.startswith("="):
            if not os.path.isfile(wanted):
                end(1, err=wanted + ": No such file or directory\n")
            wanted = "=" + Path(wanted).read_text()
        if not re.match(r"=[\s(!]*(anchor|certificate|cert|identifier|cdhash|info|entitlement|notarized)\b", wanted):
            end(1, err="error: invalid requirement: unexpected token: " + wanted[1:9] + "\n")
        # Only a Developer ID certificate has this field.
        special = "1.2.840.113635.100.6.1.13" in wanted
        if (cli == "adhoc" and "anchor" in wanted) or (cli == "development" and special):
            end(3, err=files[0] + ": test-requirement: code failed to satisfy specified code requirement(s)\n")
        if cli == "no team" and "subject.OU" in wanted:
            end(3, err="test-requirement: code failed to satisfy specified code requirement(s)\n")
    end()
if name == "security":
    keychains = LOG.with_name("keychains")
    if args[0] == "create-keychain":
        Path(args[-1]).write_text("keychain")
        entry["keychain"] = args[-1]
    elif args[0] == "import":
        entry["imported"] = Path(args[1]).read_bytes().decode()
        entry["file"] = args[1]
    elif args[0] == "list-keychains" and "-s" not in args:
        end(out='    "/Users/me/Library/Keychains/login.keychain-db"\n')
    elif args[0] == "find-identity":
        end(out='  1) 0123456789ABCDEF0123456789ABCDEF01234567 "Developer ID Application: Test (TEAM123456)"\n     1 valid identities found\n')
    elif args[0] == "delete-keychain":
        os.unlink(args[-1])
    end()
if name == "hdiutil":
    found, rest, folder = {{}}, args[1:], None
    values = {{"-srcfolder", "-volname", "-format", "-fs", "-o", "-size", "-imagekey", "-srcdir"}}
    files = []
    while rest:
        arg = rest.pop(0)
        if arg in values:
            found[arg] = rest.pop(0)
        elif arg.startswith("-"):
            found[arg] = True
        else:
            files.append(arg)
    if args[0] == "create":
        folder = found.get("-srcfolder", found.get("-srcdir"))
        if not folder:
            end(1, err="the stand-in needs -srcfolder\n")
        out = Path(files[-1] if files else found["-o"])
        out = out if out.suffix == ".dmg" else Path(str(out) + ".dmg")
        if out.exists() and "-ov" not in found:
            end(1, err="hdiutil: create failed - File exists\n")
        entry["holds"] = {{p.name: os.readlink(p) if p.is_symlink() else "folder" for p in Path(folder).iterdir()}}
        app = next((p for p in Path(folder).iterdir() if p.suffix == ".app"), None)
        entry["links"] = sorted(str(p.relative_to(app)) for p in app.rglob("*") if p.is_symlink()) if app else []
        entry["format"] = found.get("-format", "UDZO")
        entry["volume"] = found.get("-volname")
        out.write_text("dmg")
        entry["dmg"] = os.path.realpath(out)
    elif args[0] == "convert":
        out = Path(found["-o"])
        if out.exists() and "-ov" not in found:
            end(1, err="hdiutil: convert failed - File exists\n")
        shutil.copy(files[0], out)
        entry["dmg"], entry["format"] = os.path.realpath(out), found["-format"]
    elif args[0] != "verify":
        end(1, err="the stand-in knows create, convert and verify\n")
    end()
if name == "notarytool":
    if "--key" in args:
        entry["file"] = args[args.index("--key") + 1]
        entry["key"] = Path(entry["file"]).read_text()
    status = os.environ.get("FAKE_NOTARY", "Accepted")
    ident = "2efe2717-52ef-43a5-96dc-0797e4ca1041"
    if args[0] == "log":
        end(out='{{"issues": [{{"message": "the reason of the refusal"}}]}}\n')
    if args[0] != "submit":
        end()
    LOG.with_name("ticket").write_text(status)
    if "json" in args:
        end(out=json.dumps({{"id": ident, "status": status, "message": "Processing complete"}}) + "\n")
    end(out="  id: " + ident + "\nProcessing complete\n  id: " + ident + "\n  status: " + status + "\n")
if name == "stapler":
    ticket = LOG.with_name("ticket")
    ok = ticket.exists() and ticket.read_text() == "Accepted"
    end(0 if ok else 65, out="The staple and validate action " + ("worked!\n" if ok else "failed! Error 65.\n"))
if name == "file":
    found, files = options({{"-F", "-m"}})
    out = ""
    for file in files:
        brief = "-b" in found or "--brief" in found
        kind, extra = "data", ""
        if os.path.islink(file):
            kind = "symbolic link to " + os.readlink(file)
        elif os.path.isdir(file):
            kind = "directory"
        elif macho(file):
            wide = Path(file).read_bytes()[0] == 0xCA
            kind = "Mach-O 64-bit executable arm64"
            if wide:
                kind = "Mach-O universal binary with 2 architectures: [x86_64:Mach-O 64-bit executable x86_64] [arm64]"
                for cpu in ("x86_64", "arm64"):
                    extra += "%s (for architecture %s):\tMach-O 64-bit executable %s\n" % (file, cpu, cpu)
            if any(o in found for o in ("--mime-type", "--mime", "-I")):
                kind, extra = "application/x-mach-binary", ""
        out += (kind if brief else file + ": " + kind) + "\n" + extra
    end(out=out)
if name in ("lipo", "otool"):
    files = [arg for arg in args if os.path.isfile(arg)]
    if files and all(map(macho, files)):
        end(out="arm64\n")
    end(1, err="not an object file\n")
if name == "ditto":
    end(os.spawnvp(os.P_WAIT, "cp", ["cp", "-a", args[-2] + "/.", args[-1]]) if os.path.isdir(args[-2]) else 1)
end()
'''
TOOLS = "codesign ditto file hdiutil lipo notarytool otool plutil security spctl stapler xattr xcrun".split()
THIN = bytes.fromhex("cffaedfe0c00000100000000020000000000000000000000000000000000000000") + bytes(64)
WIDE = bytes.fromhex("cafebabe00000002") + bytes(120)
SIDECAR = "Contents/Resources/reader-sidecar"
CLI = f"{SIDECAR}/_internal/claude_agent_sdk/_bundled/claude"
MAIN = "Contents/MacOS/agentic-reader"
PROGRAMS = {MAIN, f"{SIDECAR}/reader-sidecar", f"{SIDECAR}/tools/pdftoppm", CLI}
FRAMEWORK = f"{SIDECAR}/_internal/Python.framework"
LIBRARIES = {
    "Contents/Frameworks/libone two.1.dylib",
    f"{SIDECAR}/_internal/lib-dynload/_ssl.cpython-313-darwin.so",
    f"{SIDECAR}/_internal/deep/er/libwide.dylib",
    f"{FRAMEWORK}/Versions/3.13/Python",
}
LINKS = {
    "Contents/Frameworks/libone.dylib": "libone two.1.dylib",
    f"{SIDECAR}/_internal/Python": "Python.framework/Versions/3.13/Python",
    f"{FRAMEWORK}/Python": "Versions/Current/Python",
    f"{FRAMEWORK}/Resources": "Versions/Current/Resources",
    f"{FRAMEWORK}/Versions/Current": "3.13",
}
OTHERS = {
    "Contents/Info.plist": plistlib.dumps({"CFBundleExecutable": "agentic-reader", "CFBundleIdentifier": "test"}),
    f"{FRAMEWORK}/Versions/3.13/Resources/Info.plist": plistlib.dumps({"CFBundleExecutable": "Python"}),
    f"{SIDECAR}/_internal/base_library.zip": b"PK\3\4",
    f"{SIDECAR}/_internal/notes.txt": b"Mach-O is only a word here\n",
}
VALUES = {
    "MACOS_CERT_P12": base64.b64encode(b"the certificate").decode(),
    "MACOS_CERT_PASSWORD": "pass word $1",
    "MACOS_NOTARY_KEY": base64.b64encode(b"the notary key").decode(),
    "MACOS_NOTARY_KEY_ID": "KEYID12345",
    "MACOS_NOTARY_ISSUER": "issuer-0000",
}


class Run:
    def __init__(self, tmp_path: Path, env: dict[str, str]):
        self.app = tmp_path / "in here" / "Agentic Reader.app"
        self.dmg = tmp_path / "out here" / "agentic-reader-1.2.3-macos-arm64.dmg"
        self.temp = tmp_path / "temp"
        self.log = tmp_path / "log"
        if not self.app.exists():
            self.make(tmp_path / "bin")
        self.log.unlink(missing_ok=True)
        self.dmg.write_text("older")
        clean = {k: v for k, v in os.environ.items() if not k.startswith(("MACOS_", "FAKE_", "GITHUB_", "RUNNER_"))}
        clean |= {"PATH": f"{tmp_path / 'bin'}:{clean['PATH']}", "TMPDIR": str(self.temp), "RUNNER_TEMP": str(self.temp)}
        self.proc = subprocess.run(
            ["bash", str(SCRIPT), str(self.app), str(self.dmg)],
            env={**clean, "FAKE_LOG": str(self.log), **env},
            cwd=tmp_path,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=120,
        )
        lines = self.log.read_text().splitlines() if self.log.exists() else []
        self.calls = [json.loads(line) for line in lines]

    def make(self, tools: Path):
        for folder in (tools, self.temp, self.dmg.parent):
            folder.mkdir()
        for tool in TOOLS:
            (tools / tool).write_text(STAND_IN.format(python=sys.executable))
            (tools / tool).chmod(0o755)
        for name in PROGRAMS | LIBRARIES:
            path = self.app / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(WIDE if "wide" in name else THIN)
            path.chmod(0o755 if name in PROGRAMS else 0o644)
        for name, data in OTHERS.items():
            (self.app / name).parent.mkdir(parents=True, exist_ok=True)
            (self.app / name).write_bytes(data)
        for name, target in LINKS.items():
            (self.app / name).symlink_to(target)

    def of(self, tool: str, *words: str) -> list[int]:
        """The places of the successful calls of a tool with these arguments."""
        return [
            i for i, c in enumerate(self.calls) if c["tool"] == tool and c["code"] == 0 and set(words) <= set(c["args"])
        ]

    def signed(self) -> list[tuple[int, str, dict]]:
        """(place, path in the app, call) of each signature, a framework as its program."""
        found = []
        for i, call in enumerate(self.calls):
            for path in call.get("sign", []) if call["code"] == 0 else []:
                name = os.path.relpath(path, os.path.realpath(self.app))
                if re.search(r"\.framework(/Versions/[^/]+)?$", name):
                    name = f"{FRAMEWORK}/Versions/3.13/Python"
                found.append((i, name, call))
        return found


@pytest.fixture
def script(tmp_path):
    assert SCRIPT.is_file(), f"{SCRIPT.relative_to(ROOT)} is missing"
    return lambda **env: Run(tmp_path, env)


def ok(run: Run) -> Run:
    assert run.proc.returncode == 0, run.proc.stdout
    return run


REQUIREMENT = "anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.13] exists"


@pytest.mark.parametrize(
    ("options", "good"),
    [
        ([f"-R={REQUIREMENT}"], True),
        (["-R", f"={REQUIREMENT}"], True),
        ([f"--test-requirement=={REQUIREMENT}"], True),
        (["--test-requirement", f"={REQUIREMENT}"], True),
        ([f"-R=={REQUIREMENT}"], False),
        (["-R", REQUIREMENT], False),
        (["-R", f"=={REQUIREMENT}"], False),
        ([f"--test-requirement={REQUIREMENT}"], False),
        ([f"--test-requirement==={REQUIREMENT}"], False),
        (["-R="], False),
    ],
)
def test_the_stand_in_reads_requirements_as_codesign_does(tmp_path, options, good):
    tool, cli = tmp_path / "codesign", tmp_path / "claude"
    tool.write_text(STAND_IN.format(python=sys.executable))
    cli.write_bytes(THIN)
    env = {**os.environ, "FAKE_LOG": str(tmp_path / "log")}
    command = [sys.executable, "-I", str(tool), "--verify", "--strict", *options, str(cli)]
    assert (subprocess.run(command, env=env, capture_output=True, timeout=60).returncode == 0) == good


def test_script_runs_with_the_bash_of_macos():
    text = SCRIPT.read_text(encoding="utf-8")
    assert re.match(r"#!(/bin/bash|/usr/bin/env bash)\n", text)
    assert os.access(SCRIPT, os.X_OK)
    code = re.sub(r"(^|\s)#[^\n]*", "", text)
    assert not re.search(r"\b(mapfile|readarray|coproc)\b|\b(declare|local|typeset)\s+-\w*[An]|\$\{\w+(,,?|\^\^?|@\w)\}|&>>|\|&", code)
    assert not re.search(r"\bset\s+-\w*x|\bxtrace\b", code), "it would print the secrets"
    assert re.search(r"\bset\s+-\w*e", code)


def test_everything_is_signed_ad_hoc_without_a_certificate(script):
    run = ok(script())
    names = {name for _, name, _ in run.signed()}
    assert names - {".", MAIN} == PROGRAMS - {MAIN, CLI} | LIBRARIES
    assert "." in names
    assert {call["options"]["-s"] for _, _, call in run.signed()} == {"-"}
    assert not run.of("security") and not run.of("notarytool") and not run.of("stapler")


def test_inner_files_are_signed_before_what_holds_them(script):
    signed = ok(script()).signed()
    assert signed[-1][1] == ".", "the app is signed last"
    last = {name: i for i, name, _ in signed}
    for name, i in last.items():
        if name not in (".", MAIN):
            assert i < last["."], name


@pytest.mark.parametrize("env", [{}, VALUES], ids=["ad hoc", "certificate"])
def test_programs_get_the_hardened_runtime_and_their_rights(script, env):
    rights = {}
    for _, name, call in ok(script(**env)).signed():
        assert "--deep" not in call["options"], name
        if name in PROGRAMS or name == ".":
            assert "runtime" in str(call["options"].get("-o")).split(","), name
            rights[name] = set(plistlib.loads(call["rights"].encode())) if "rights" in call else set()
    assert rights.pop(f"{SIDECAR}/reader-sidecar") == RIGHTS
    assert set().union(*rights.values()) == set(), "only the sidecar needs an exception"


@pytest.mark.parametrize("env", [{}, VALUES], ids=["ad hoc", "certificate"])
def test_the_cli_keeps_its_own_signature(script, env):
    run = ok(script(**env))
    assert CLI not in [name for _, name, _ in run.signed()]
    asked = [i for i, call in enumerate(run.calls) if call.get("asks") == "verify" and "--strict" in call["args"]]
    assert asked, "codesign --verify --strict on the CLI"
    assert asked[0] < next(i for i, call in enumerate(run.calls) if "holds" in call)


@pytest.mark.parametrize("env", [{}, VALUES], ids=["ad hoc", "certificate"])
@pytest.mark.parametrize("cli", ["damaged", "adhoc", "development", "no team", "no runtime"])
def test_a_cli_with_another_signature_stops_the_script(script, cli, env):
    run = script(FAKE_CLI=cli, **env)
    assert run.proc.returncode != 0, run.proc.stdout
    assert "claude" in run.proc.stdout, "say which file is wrong"
    assert not run.dmg.exists() and not run.of("notarytool")
    clean_after(run)


def test_a_missing_cli_stops_the_script(script):
    run = ok(script())
    (run.app / CLI).unlink()
    run = script()
    assert run.proc.returncode != 0, run.proc.stdout
    assert "claude" in run.proc.stdout, "say which file is missing"
    assert not run.dmg.exists()


def test_a_missing_app_leaves_no_older_dmg(script):
    run = ok(script())
    # Not deleted, or the next run would make a new one.
    run.app.rename(run.app.with_name("Other.app"))
    run.app.write_text("not a folder")
    run = script()
    assert run.proc.returncode != 0, run.proc.stdout
    assert not run.dmg.exists()


@pytest.mark.parametrize("env", [{}, VALUES], ids=["ad hoc", "certificate"])
def test_the_dmg_holds_the_signed_app_and_applications(script, env):
    run = ok(script(**env))
    assert run.dmg.read_text() == "dmg", "the older one is still there"
    [made] = [i for i, call in enumerate(run.calls) if "holds" in call and call["code"] == 0]
    assert run.calls[made]["holds"] == {"Agentic Reader.app": "folder", "Applications": "/Applications"}
    assert run.calls[made]["links"] == sorted(LINKS)
    assert run.calls[made]["volume"] == "Agentic Reader"
    [*_, final] = [call for call in run.calls if call.get("dmg") == os.path.realpath(run.dmg)]
    assert final["format"] in ("UDZO", "UDBZ", "ULFO", "ULMO"), "compressed and read-only"
    assert max(i for i, name, _ in run.signed() if name == ".") < made
    assert not list(run.temp.iterdir()), "it leaves files behind"


def test_a_second_run_replaces_the_signatures_and_the_dmg(script):
    ok(script())
    run = ok(script(**VALUES))
    assert not [call for call in run.calls if call["tool"] == "codesign" and call["code"] != 0]


def test_a_certificate_signs_with_a_time_stamp_and_notarizes(script):
    run = ok(script(**VALUES))
    dmg = os.path.realpath(run.dmg)
    for _, name, call in run.signed():
        assert call["options"]["-s"] not in ("-", ""), name
        assert call["options"].get("--timestamp") is True, f"{name}: notarization wants a time stamp"
    [imported] = run.of("security", "import")
    assert run.calls[imported]["imported"] == "the certificate"
    assert VALUES["MACOS_CERT_PASSWORD"] in run.calls[imported]["args"]
    made = max(i for i, call in enumerate(run.calls) if call.get("dmg") == dmg)
    [signed] = [i for i, call in enumerate(run.calls) if dmg in call.get("sign", [])]
    submits = [i for i in run.of("notarytool", "submit") if dmg in map(os.path.realpath, run.calls[i]["args"])]
    staples = [i for i in run.of("stapler", "staple") if dmg in map(os.path.realpath, run.calls[i]["args"])]
    assert len(submits) == 1 and staples
    assert imported < made < signed < submits[0] < staples[0]
    submit = run.calls[submits[0]]
    assert submit["key"] == "the notary key"
    assert {"--wait", "KEYID12345", "issuer-0000"} <= set(submit["args"])
    assert "--timeout" in submit["args"], "a wait without a limit"


@pytest.mark.parametrize("name", SECRETS)
@pytest.mark.parametrize("value", [None, ""], ids=["unset", "empty"])
def test_a_missing_credential_is_named_before_any_work(script, name, value):
    env = {key: text for key, text in VALUES.items() if key != name} | ({name: value} if value is not None else {})
    run = script(**env)
    assert run.proc.returncode != 0
    assert re.search(rf"\b{name}\b", run.proc.stdout), run.proc.stdout
    assert not run.signed()
    assert not run.dmg.exists()


@pytest.mark.parametrize("name", SECRETS)
def test_one_credential_alone_is_not_enough(script, name):
    run = script(**{**dict.fromkeys(SECRETS, ""), name: VALUES[name]})
    assert run.proc.returncode != 0
    assert any(re.search(rf"\b{other}\b", run.proc.stdout) for other in SECRETS if other != name), run.proc.stdout
    assert not run.signed()
    assert not run.dmg.exists()


def test_only_empty_credentials_mean_ad_hoc(script):
    # An unset GitHub secret arrives as an empty string.
    assert {call["options"]["-s"] for _, _, call in ok(script(**dict.fromkeys(SECRETS, ""))).signed()} == {"-"}


@pytest.mark.parametrize(
    "fail",
    ["codesign:libwide.dylib", "codesign:/claude", "codesign:darwin.so", "codesign:pdftoppm", "codesign:.app", "hdiutil:create"],
)
def test_a_failed_step_fails_the_script(script, fail):
    run = script(FAKE_FAIL=fail)
    assert any(call["code"] == 1 for call in run.calls), "the stand-in was not called"
    assert run.proc.returncode != 0, run.proc.stdout
    assert not run.dmg.exists()


@pytest.mark.parametrize("fail", ["security:import", "codesign:.dmg", "notarytool:submit", "stapler:staple"])
def test_a_failed_step_with_a_certificate_fails_the_script(script, fail):
    run = script(**VALUES, FAKE_FAIL=fail)
    assert any(call["code"] == 1 for call in run.calls), "the stand-in was not called"
    assert run.proc.returncode != 0, run.proc.stdout
    assert not run.dmg.exists()
    clean_after(run)


def test_a_refused_notarization_fails_and_shows_the_reason(script):
    run = script(**VALUES, FAKE_NOTARY="Invalid")
    assert run.proc.returncode != 0, run.proc.stdout
    assert "the reason of the refusal" in run.proc.stdout
    assert not run.of("stapler", "staple")
    assert not run.dmg.exists()
    clean_after(run)


def clean_after(run: Run):
    """No secret is printed or left on the disk, and the user's keychains are as before."""
    for text in (*VALUES.values(), "the certificate", "the notary key"):
        if text not in ("KEYID12345", "issuer-0000"):
            assert text not in run.proc.stdout
    for call in run.calls:
        if "file" in call:
            assert not os.path.exists(call["file"]), call["file"]
        if "keychain" in call:
            # Only this also takes it off the user's list of keychains.
            assert run.of("security", "delete-keychain", call["keychain"]), "the temporary keychain stays"
        if call["args"][:1] == ["list-keychains"] and "-s" in call["args"]:
            assert "/Users/me/Library/Keychains/login.keychain-db" in call["args"], "the user's keychain is dropped"
        assert call["args"][:1] != ["default-keychain"] or "-s" not in call["args"]
    assert not list(run.temp.iterdir()), "it leaves files behind"


def test_secrets_are_not_printed_or_left_behind(script):
    clean_after(ok(script(**VALUES)))


# The check of loaded libraries in m8.4.py, which needs no Mac


LOG_DATA = "/Library/Preferences/Logging/.plist-cache.bBc4qqe3"
EVENT_DATA = "/private/var/db/analyticsd/events.allowlist"
GONE, DENIED = FileNotFoundError(2, "No such file"), PermissionError(13, "Permission denied")


@pytest.mark.parametrize(
    ("path", "content", "foreign"),
    [
        # What lsof listed on the first real Mac.
        (LOG_DATA, GONE, False),
        (EVENT_DATA, DENIED, False),
        ("/System/Volumes/Data" + EVENT_DATA, DENIED, False),
        ("/usr/lib/dyld", DENIED, False),
        ("/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e", DENIED, False),
        ("/private/var/db/timezone/icutz.dat", False, False),
        # A library stays one at these places too.
        (LOG_DATA, True, True),
        (EVENT_DATA, True, True),
        # Their neighbours are not excused.
        (LOG_DATA + "/libx.dylib", GONE, True),
        (LOG_DATA + ".dylib", GONE, True),
        ("/Library/Preferences/Logging/libx.dylib", DENIED, True),
        ("/private/var/db/analyticsd/libx.dylib", DENIED, True),
        (EVENT_DATA + ".dylib", DENIED, True),
        ("/Users/runner" + EVENT_DATA, DENIED, True),
        *[
            (path, content, True)
            for path in (
                "/opt/homebrew/lib/libpng16.16.dylib",
                "/usr/local/lib/libz.1.dylib",
                "/Users/runner/work/agentic-reader/build/vcpkg_installed/arm64-osx/lib/libx.dylib",
                "/System/Volumes/Data/opt/homebrew/lib/libpng16.16.dylib",
                "/Library/Frameworks/Python.framework/Versions/3.13/Python",
            )
            for content in (True, GONE, DENIED)
        ],
    ],
)
def test_only_foreign_libraries_fail_the_check(monkeypatch, path, content, foreign):
    """`content` is whether the file is a Mach-O file, or the error of reading it."""
    spec = importlib.util.spec_from_file_location("m84", ROOT / "tests" / "acceptance" / "m8.4.py")
    m84 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m84)

    def is_macho(_):
        if isinstance(content, OSError):
            raise content
        return content

    monkeypatch.setattr(m84, "is_macho", is_macho)
    found = m84.foreign_libraries(["/usr/lib/dyld", path], Path("/tmp/Apps/Agentic Reader.app"))
    assert len(found) == foreign, found


# The workflow


@pytest.fixture(scope="module")
def workflow() -> dict:
    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))


def places(job: dict, match) -> list[int]:
    return [i for i, step in enumerate(job["steps"]) if match(step)]


def is_check(step: dict) -> bool:
    return "tests/acceptance/m8.4.py" in step.get("run", "")


def is_upload(step: dict) -> bool:
    return step.get("uses", "").startswith("actions/upload-artifact@")


def has_secret(step: dict) -> bool:
    return any(SECRET.search(value) for value in strings(step))


@pytest.fixture(scope="module")
def job(workflow) -> dict:
    jobs = [job for job in workflow["jobs"].values() if places(job, is_check)]
    assert len(jobs) == 1, "exactly one job must run m8.4.py"
    return jobs[0]


def order(job: dict) -> list[int]:
    """The places of: signing ad hoc, signing with the certificate, the check, the upload."""
    runs = places(job, lambda s: "sign_and_notarize.sh" in s.get("run", ""))
    ad_hoc = [i for i in runs if not has_secret(job["steps"][i])]
    signing = [i for i in runs if has_secret(job["steps"][i])]
    checks = places(job, is_check)
    uploads = places(job, lambda s: is_upload(s) and "if" not in s)
    assert [len(found) for found in (ad_hoc, signing, checks, uploads)] == [1, 1, 1, 1]
    return [ad_hoc[0], signing[0], checks[0], uploads[0]]


def test_job_signs_checks_and_uploads_in_order(job):
    found = order(job)
    assert found == sorted(found)
    assert "if" not in job and "strategy" not in job and "continue-on-error" not in job
    for i, step in enumerate(job["steps"]):
        assert "continue-on-error" not in step, step.get("name")
        assert not re.search(r"\|\|\s*(true|:)(\s|$)", step.get("run", "")) or i > found[2], step.get("name")
        if i in (found[0], *found[2:]):
            assert "if" not in step, step.get("name")


def source(workflow: dict, job: dict, text: str) -> tuple[str, dict]:
    [found] = [
        (key, other)
        for key, other in workflow["jobs"].items()
        if other is not job and places(other, lambda s: text in s.get("run", ""))
    ]
    return found


def mac_runner(job: dict) -> str:
    key = re.fullmatch(r"\$\{\{\s*matrix\.([\w-]+)\s*\}\}", job["runs-on"])[1]
    [runner] = [name for name in job["strategy"]["matrix"][key] if name.startswith("macos")]
    return runner


def test_job_uses_the_app_and_sidecar_of_the_same_run(workflow, job):
    downloads = {
        step["with"].get("name")
        for step in job["steps"][: order(job)[0]]
        if step.get("uses", "").startswith("actions/download-artifact@") and "if" not in step
    }
    needs = {job["needs"]} if isinstance(job["needs"], str) else set(job["needs"])
    for text in ("cmake --build", "build_binary.py"):
        key, other = source(workflow, job, text)
        assert key in needs
        runner = mac_runner(other)
        # Another label can mean another architecture.
        assert job["runs-on"] == runner, key
        uploads = [
            s
            for s in other["steps"]
            if is_upload(s) and re.sub(r"\$\{\{\s*matrix\.os\s*\}\}", runner, s["with"]["name"]) in downloads
        ]
        assert len(uploads) == 1, f"no upload of {key} has a name in {downloads}"
        [upload] = uploads
        assert upload["with"]["if-no-files-found"] == "error"
        assert re.search(r"\.(tar(\.\w+)?|tgz)$", str(upload["with"]["path"]).strip()), "links and modes get lost without tar"
        if "if" in upload:
            assert re.fullmatch(r"(runner\.os\s*==\s*'macOS'|matrix\.os\s*==\s*'macos-[\w-]+')", upload["if"]), upload["if"]


def test_check_has_a_limit_and_knows_about_the_certificate(job):
    step = job["steps"][order(job)[2]]
    assert int(step["timeout-minutes"]) <= 10
    names = [name for name, value in job["env"].items() if SECRET.search(str(value))]
    run = joined(step)
    assert re.search(rf"--signed[=\s]+[\"']?(\$\{{?|\$\{{\{{\s*env\.)({'|'.join(names)})\b", run), run
    assert re.search(r"agentic-reader-\S+-macos-arm64\.dmg", run), run


def test_the_version_is_read_and_not_written_here(job):
    version = re.search(r"VERSION\s+([0-9.]+)", (ROOT / "CMakeLists.txt").read_text())[1]
    assert not [value for value in strings(job) if re.search(rf"\b{re.escape(version)}\b", value)]
    assert [step for step in job["steps"] if "CMakeLists.txt" in step.get("run", "")]


def test_uploads_name_a_failed_dmg_and_keep_the_logs(job):
    _, _, check, upload = order(job)
    good = job["steps"][upload]["with"]
    assert re.search(r"\.dmg$", str(good["path"]).strip()) and "\n" not in good["path"].strip()
    assert good["if-no-files-found"] == "error"
    temp = str(job["steps"][check].get("env", {}).get("TMPDIR", "")).rstrip("/")
    assert temp, "set TMPDIR for m8.4.py, so that the uploads know where its files are"
    later = {}
    for step in job["steps"][check + 1 :]:
        if is_upload(step) and "if" in step:
            condition = re.sub(r"[\s${}]", "", str(step["if"]))
            later.setdefault(condition, []).append(step["with"])
    [failed] = later["failure()"]
    paths = [line.strip() for line in failed["path"].splitlines()]
    assert f"{temp}/m84-*/*.log" in paths, paths
    folder = good["path"].strip().rsplit("/", 1)[0]
    assert any(path.rstrip("/") == folder or path.startswith(folder + "/") for path in paths), paths
    assert "FAILED" in failed["name"] and "FAILED" not in good["name"]
    pictures = [w for key in ("always()", "!cancelled()") for w in later.get(key, [])]
    assert [w["path"].strip() for w in pictures] == [f"{temp}/m84-window.png"]
    names = [failed["name"], good["name"], pictures[0]["name"]]
    assert len(set(names)) == 3


def signing_runs(workflow: dict, job: dict, present: set[str]) -> bool:
    names = {name for text in strings(workflow) for name in re.findall(r"secrets\.(\w+)", text)}
    secrets = {f"secrets.{name}": "value" if name in present else "" for name in names}
    env = {}
    for name, value in (job.get("env") or {}).items():
        result = value
        if SECRET.search(str(value)):
            result = evaluate(value, secrets)
            # `secrets.A || secrets.B != ''` gives the value of A to every step.
            assert isinstance(getattr(result, "data", result), bool), f"{name} is not true or false"
        result = getattr(result, "data", result)
        env[f"env.{name}"] = str(result).lower() if isinstance(result, bool) else str(result)
    return bool(evaluate(job["steps"][order(job)[1]].get("if", "true"), env))


def test_signing_runs_only_with_a_certificate(workflow, job):
    assert signing_runs(workflow, job, set(SECRETS))
    assert not signing_runs(workflow, job, set())
    # Any of them runs the step, and the script then names what is missing.
    for name in SECRETS:
        assert signing_runs(workflow, job, {name}), f"only {name} is set"
        assert signing_runs(workflow, job, set(SECRETS) - {name}), f"only {name} is missing"
    # The Windows certificate has nothing to do with it.
    assert not signing_runs(workflow, job, {"WINDOWS_CERT_PFX", "WINDOWS_CERT_PASSWORD"})


def test_only_the_signing_step_gets_the_secrets(workflow, job):
    signing = job["steps"][order(job)[1]]
    env = {name: re.sub(r"\s", "", str(value)) for name, value in signing["env"].items()}
    for name in SECRETS:
        assert env.get(name) == f"${{{{secrets.{name}}}}}", name
    assert not has_secret({key: value for key, value in signing.items() if key != "env"})
    for other in workflow["jobs"].values():
        for step in other["steps"]:
            if step is not signing:
                assert not [value for value in strings(step) if "secrets.MACOS_" in value], step.get("name")
        for value in (other.get("env") or {}).values():
            if SECRET.search(str(value)):
                assert re.search(r"!=\s*''\s*\}\}\s*$", str(value)), value
    assert not re.search(r"GITHUB_(ENV|OUTPUT|STEP_SUMMARY)|\bset\s+-\w*x|\b(printenv|env)\s*($|\|)", signing["run"], re.M)


def test_actions_and_downloads_are_pinned(job):
    for step in job["steps"]:
        uses = step.get("uses", "actions/")
        assert uses.startswith(("actions/", "./")) or re.search(r"@[0-9a-f]{40}$", uses), uses
    texts = [joined(step) for step in job["steps"]]
    texts += [path.read_text(encoding="utf-8") for path in MACOS.iterdir() if path.suffix in (".sh", ".py")]
    for text in texts:
        assert not re.search(r"\bbrew\s+(install|upgrade)\b|\bpip3?\s+install\b", text), "nothing is installed here"
        if re.search(r"\b(curl|wget)\b", text):
            assert re.search(r"\b[0-9a-f]{64}\b", text) and re.search(r"\bshasum\b", text), text

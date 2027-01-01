"""The Windows installer script, the CI job that builds it, and pdftoppm's port (M8.3).

These tests read files, so they run on any OS. tests/acceptance/m8.3.py installs
the built installer on Windows. The two share these interfaces, chosen where the
spec is silent, each with its reason:

packaging/windows/agentic-reader.iss

- One file, no #include, so that this test sees all of it.
- `PrivilegesRequired=lowest` without an override, and nothing outside the user's
  folders and registry. An override would offer an install that needs admin rights.
- The installer is `agentic-reader-<version>-setup.exe`. The version comes from the
  same preprocessor name as `AppVersion`, so the two cannot differ. m8.3.py
  compares it with CMakeLists.txt.
- `AppId` is set, but its value is free: the final ID is not decided yet. It must
  not contain the version, or an update would install a second copy.
- The association is the task `associatepdf`, flagged `unchecked`. It adds a ProgID
  with "agentic" in its name to `.pdf\\OpenWithProgids` and does not set the default
  value of `.pdf`, because the uninstaller could not restore another program's.
- User data is %APPDATA%\\agentic-reader and HKCU\\Software\\agentic-reader, the
  wxWidgets defaults. The script never names them or the user's documents.
- [UninstallDelete] may name items in {app}, never {app} itself: the user can
  choose a folder that already has files in it.

- `AppMutex` names a mutex that the open app holds, so setup and the uninstaller
  refuse to run over it. The app's source has the same name as a string literal and
  makes it with CreateMutex or wxSingleInstanceChecker, given that name.

.github/workflows/build.yml

- One job of its own runs ISCC on the .iss file. It is a Windows job without a
  matrix and without `if:`, so it cannot be left out quietly.
- It downloads, by name, the app that the `cpp` job uploads on Windows and the
  sidecar binary's artifact.
- Its order is compile, sign, run m8.3.py, upload. The check then covers the files
  that ship. m8.3.py gets `--signed`, so CI fails when a signature is missing.
- When m8.3.py fails, another step uploads the installer and the logs, because the
  failure cannot be studied without them. That artifact has its own name, so
  nobody takes a failed installer for a good one. m8.3.py leaves its logs in
  TEMP/m83-*/*.log, and its step sets TEMP to a folder the upload can name.
- Signing is one separate step. It signs agentic-reader.exe with signtool and then
  runs ISCC again with `/S<name>=<command>`. Only Inno Setup can sign the
  uninstaller, which it packs inside the installer; it signs the installer too.
  The .iss file has `SignTool=<name>` inside an #if, so the first compile needs no
  certificate.
- ISCC prints the signing command, so the command must not hold the secret. Import
  the certificate into the user's store and pass its thumbprint.
- GitHub rejects a workflow that uses `secrets` in `if:`, so the job's `env:` holds
  only whether the certificate secret exists, for example
  `HAS_CERT: ${{ secrets.X != '' }}`, and the step has `if: env.HAS_CERT == 'true'`.
  The names are free. The secret itself is in the `env:` of the signing step only.
- Tools that CI fetches have a version, and downloaded files a SHA-256. Using a
  tool the runner already has is allowed. Actions from outside GitHub are pinned to
  a commit in this job, because it handles the certificate.

vcpkg

- The overlay poppler port maps its `tools` feature to ENABLE_UTILS in
  vcpkg_check_features, as it does for its other options, and installs the program
  with vcpkg_copy_tools, which on Windows also copies the DLLs it needs.
- vcpkg.json asks for `tools` with a platform expression, and `tools` is not a
  default feature, so Linux builds do not get it.
"""

import json
import re
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[2]
ISS = ROOT / "packaging" / "windows" / "agentic-reader.iss"
WORKFLOW = ROOT / ".github" / "workflows" / "build.yml"
TASK = "associatepdf"
CLASSES = "software\\classes\\"


# The .iss file


class Script:
    """Just enough of the Inno Setup format. Both sides of an #if are read."""

    def __init__(self, text: str):
        lines = [line.strip() for line in text.replace("\\\n", " ").splitlines()]
        self.lines = [line for line in lines if line and not line.startswith((";", "//"))]
        self.defines = {}
        self.setup, self.raw_setup, self.entries = {}, {}, {}
        section = ""
        for line in self.lines:
            if line.startswith("#"):
                match = re.match(r'#define\s+(?:public\s+)?(\w+)\s+"([^"]*)"\s*$', line, re.I)
                if match:
                    self.defines[match[1].lower()] = match[2]
            elif match := re.fullmatch(r"\[(\w+)\]", line):
                section = match[1].lower()
            elif section == "setup":
                key, _, value = line.partition("=")
                self.raw_setup[key.strip().lower()] = value.strip()
                self.setup[key.strip().lower()] = self.expand(value.strip())
            elif section not in ("code", "messages", "custommessages"):
                self.entries.setdefault(section, []).append(self.entry(line))

    def expand(self, text: str) -> str:
        for _ in range(5):
            text = re.sub(r"\{#\s*(\w+)\s*\}", lambda m: self.defines.get(m[1].lower(), m[0]), text)
        return text

    def entry(self, line: str) -> dict[str, str]:
        found = {}
        for key, quoted, plain in re.findall(r'(\w+)\s*:\s*(?:"((?:[^"]|"")*)"|([^;]*))\s*(?:;|$)', line):
            found[key.lower()] = self.expand(quoted.replace('""', '"') if quoted else plain.strip())
        return found

    def section(self, name: str) -> list[dict[str, str]]:
        return self.entries.get(name, [])


def flags(entry: dict[str, str]) -> set[str]:
    return set(entry.get("flags", "").lower().split())


@pytest.fixture(scope="module")
def iss() -> Script:
    assert ISS.is_file(), f"{ISS.relative_to(ROOT)} is missing"
    return Script(ISS.read_text(encoding="utf-8-sig"))


def test_script_is_one_file_with_the_product_name(iss):
    assert not [line for line in iss.lines if re.match(r"#\s*include", line, re.I)]
    assert iss.setup["appname"] == "Agentic Reader"
    assert "claude code" not in "\n".join(iss.lines).lower()


def test_installs_for_the_user_without_admin_rights(iss):
    assert iss.setup["privilegesrequired"].lower() == "lowest"
    assert not iss.setup.get("privilegesrequiredoverridesallowed")
    assert re.match(r"\{(autopf|userpf|localappdata)\}\\", iss.setup["defaultdirname"], re.I)
    text = "\n".join(iss.lines)
    # {autopf} and HKA mean the user's own folder and registry in a "lowest" install.
    machine = r"\{(common\w+|pf|pf32|pf64|cf|cf32|cf64|sys\w*|win|sd)\}|\bHK(LM|CR|U|CC)(32|64)?\b|HKEY_(LOCAL|CLASSES|USERS)"
    assert not re.search(machine, text, re.I), re.search(machine, text, re.I)
    assert not re.search(r"runas|adminstall", text, re.I)


def test_installs_only_on_64_bit_windows(iss):
    # The vcpkg triplet and the sidecar are x64.
    for key in ("architecturesallowed", "architecturesinstallin64bitmode"):
        assert re.search(r"\bx64(compatible|os)?\b", iss.setup.get(key, "")), key


def test_app_id_is_set_and_does_not_change_with_the_version(iss):
    raw = iss.raw_setup.get("appid", "")
    assert iss.setup.get("appid")
    assert not re.search(r"version", raw, re.I)
    assert iss.setup["appversion"] not in iss.setup["appid"]


def test_installer_name_uses_the_app_version(iss):
    match = re.fullmatch(r"agentic-reader-(\{#\w+\})-setup", iss.raw_setup.get("outputbasefilename", ""))
    assert match, iss.raw_setup.get("outputbasefilename")
    assert iss.raw_setup["appversion"].lower() == match[1].lower()


def test_start_menu_shortcut_is_always_made(iss):
    found = [
        icon
        for icon in iss.section("icons")
        if re.match(r"\{(autoprograms|userprograms|group)\}\\", icon.get("name", ""), re.I)
        and icon.get("filename", "").lower() == "{app}\\agentic-reader.exe"
    ]
    assert len(found) == 1, iss.section("icons")
    assert found[0]["name"].split("\\")[-1] == "Agentic Reader"
    assert "tasks" not in found[0] and "check" not in found[0]


def test_pdf_association_is_a_task_that_is_off_by_default(iss):
    tasks = [task for task in iss.section("tasks") if task.get("name", "").lower() == TASK]
    assert len(tasks) == 1, iss.section("tasks")
    assert "unchecked" in flags(tasks[0])
    assert ".pdf" in tasks[0].get("description", "").lower() or "pdf" in tasks[0].get("description", "").lower()
    for entry in iss.section("registry"):
        if (entry["subkey"].lower() + "\\").startswith(CLASSES):
            assert entry.get("tasks", "").lower() == TASK, entry


def test_pdf_association_opens_the_app_and_keeps_other_programs(iss):
    entries = iss.section("registry")
    pdf = [e for e in entries if (e["subkey"].lower() + "\\").startswith(CLASSES + ".pdf\\")]
    assert len(pdf) == 1, pdf
    assert pdf[0]["subkey"].lower() == CLASSES + ".pdf\\openwithprogids"
    prog_id = pdf[0].get("valuename", "")
    assert "agentic" in prog_id.lower()
    commands = [e for e in entries if e["subkey"].lower() == f"{CLASSES}{prog_id}\\shell\\open\\command".lower()]
    assert len(commands) == 1
    assert commands[0].get("valuename", "") == ""
    assert commands[0]["valuedata"].lower() == '"{app}\\agentic-reader.exe" "%1"'
    # Explorer shows the change without a new login.
    assert iss.setup.get("changesassociations", "").lower() in ("yes", "true", "1", TASK)


def test_uninstall_removes_every_registry_entry(iss):
    entries = iss.section("registry")
    assert entries
    removed = [e["subkey"].lower() + "\\" for e in entries if "uninsdeletekey" in flags(e)]
    for key in removed:
        # A key that other programs share must stay.
        assert re.search(r"agentic", key.rstrip("\\").split("\\")[-1]), key
    for entry in entries:
        key = entry["subkey"].lower() + "\\"
        by_key = any(key.startswith(root) for root in removed)
        by_value = "uninsdeletevalue" in flags(entry) and entry.get("valuename")
        assert by_key or by_value, f"stays after uninstall: {entry}"


def test_uninstall_keeps_projects_and_settings(iss):
    for entry in iss.section("registry"):
        assert not re.match(r"software\\agentic-reader(\\|$)", entry["subkey"], re.I), entry
    lines = [line for line in iss.lines if not re.match(r"DefaultDirName\s*=", line, re.I)]
    text = "\n".join(lines)
    data = r"\{(user|local|auto|common)(appdata|docs)\}|\{%(appdata|localappdata|userprofile)|%appdata%"
    assert not re.search(data, text, re.I), re.search(data, text, re.I)
    assert not re.search(r"software\\agentic-reader\b", text, re.I)
    assert not re.search(r"\bDelTree\b|\bRegDelete\w+|\brmdir\b|\brd\s+/s|Remove-Item", text, re.I)
    for section in ("installdelete", "uninstalldelete"):
        for entry in iss.section(section):
            assert re.match(r"\{app\}\\[\w-]", entry.get("name", "")), entry


def test_files_come_from_the_build_and_none_can_be_missing(iss):
    files = iss.section("files")
    assert files
    for entry in files:
        assert not re.match(r"[A-Za-z]:|\\\\", entry["source"]), entry
        assert "vcpkg" not in entry["source"].lower(), "stage the DLLs first, do not pack them from the vcpkg tree"
        assert "skipifsourcedoesntexist" not in flags(entry), entry
        # uninsneveruninstall would leave files behind.
        assert "uninsneveruninstall" not in flags(entry), entry
        assert entry["destdir"].lower().startswith(("{app}", "{tmp}")), entry


def test_a_silent_install_starts_nothing(iss):
    for entry in iss.section("run"):
        assert {"postinstall", "skipifsilent"} <= flags(entry), entry


def test_setup_knows_the_mutex_of_the_open_app(iss):
    name = iss.setup.get("appmutex", "")
    assert name, "AppMutex is missing"
    # Commas separate names, and an unknown {#Name} is left as it is.
    assert not re.search(r"[,{}]", name), name
    assert "agentic" in name.lower()
    literals, makes_mutex = set(), False
    for path in sorted((ROOT / "app" / "src").rglob("*")):
        if path.suffix not in (".cpp", ".h"):
            continue
        code = re.sub(r"/\*.*?\*/|(?:^|(?<=\s))//[^\n]*", "", path.read_text(encoding="utf-8"), flags=re.S)
        literals |= {text.replace("\\\\", "\\") for text in re.findall(r'"((?:[^"\\\n]|\\.)*)"', code)}
        makes_mutex |= bool(re.search(r"\bCreateMutex(Ex)?[AW]?\s*\(|\bwxSingleInstanceChecker\b", code))
    assert name in literals, f"no string in app/src is {name!r}"
    assert makes_mutex


# The workflow


@pytest.fixture(scope="module")
def workflow() -> dict:
    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))


def is_compile(step: dict) -> bool:
    run = step.get("run", "").lower()
    return "iscc" in run and "agentic-reader.iss" in run


@pytest.fixture(scope="module")
def job(workflow) -> dict:
    jobs = [job for job in workflow["jobs"].values() if any(map(is_compile, job["steps"]))]
    assert len(jobs) == 1, "exactly one job must run ISCC on agentic-reader.iss"
    return jobs[0]


def index(job: dict, what: str, match) -> int:
    found = [i for i, step in enumerate(job["steps"]) if match(step)]
    assert len(found) == 1, f"expected one step that {what}, found {len(found)}"
    return found[0]


def compile_index(job: dict) -> int:
    return index(job, "compiles without signing", lambda s: is_compile(s) and "signtool" not in s["run"].lower())


def sign_index(job: dict) -> int:
    return index(job, "runs signtool sign", lambda s: re.search(r"signtool[^\n]*\bsign\b", joined(s), re.I))


def check_index(job: dict) -> int:
    return index(job, "runs m8.3.py", lambda s: "tests/acceptance/m8.3.py" in s.get("run", "").replace("\\", "/"))


def upload_index(job: dict) -> int:
    return index(
        job,
        "uploads the installer",
        lambda s: s.get("uses", "").startswith("actions/upload-artifact@") and "setup" in str(s["with"]["path"]),
    )


def joined(step: dict) -> str:
    """The step's script with continued lines put together."""
    return re.sub(r"[`\\]\n\s*", " ", step.get("run", ""))


def strings(value):
    if isinstance(value, dict):
        for item in value.values():
            yield from strings(item)
    elif isinstance(value, list):
        for item in value:
            yield from strings(item)
    else:
        yield str(value)


def test_installer_job_always_runs_on_windows(job):
    assert re.match(r"windows-", str(job["runs-on"]))
    assert "if" not in job and "strategy" not in job and "continue-on-error" not in job


def test_installer_is_built_signed_checked_and_uploaded_in_order(job):
    order = [compile_index(job), sign_index(job), check_index(job), upload_index(job)]
    assert order == sorted(set(order))
    for i, step in enumerate(job["steps"]):
        assert "continue-on-error" not in step, step.get("name")
        if i in (order[0], *order[2:]):
            assert "if" not in step, step.get("name")


def test_check_knows_whether_to_expect_signatures(job):
    run = joined(job["steps"][check_index(job)])
    names = [name for name, value in job["env"].items() if SECRET.search(str(value))]
    assert re.search(rf"--signed[=\s]+[\"']?[^\s]*?({'|'.join(names)})\b|--signed[^\n]*env\.({'|'.join(names)})\b", run), run


def test_a_failed_check_still_uploads_the_installer_and_the_logs(job):
    temp = str(job["steps"][check_index(job)].get("env", {}).get("TEMP", "")).rstrip("/")
    assert temp, "set TEMP for m8.3.py, so that the upload knows where its logs are"
    good = job["steps"][upload_index(job)]["with"]
    found = []
    for step in job["steps"][check_index(job) + 1 :]:
        condition = re.sub(r"[\s${}]", "", str(step.get("if", "")))
        if step.get("uses", "").startswith("actions/upload-artifact@") and condition in (
            "failure()",
            "always()",
            "!cancelled()",
        ):
            found.append(step["with"])
    assert len(found) == 1, "one upload step must run after a failure"
    paths = [line.strip() for line in found[0]["path"].splitlines()]
    assert f"{temp}/m83-*/*.log" in paths, paths
    folder = str(good["path"]).strip().rsplit("/", 1)[0]
    assert any(path.rstrip("/") == folder or path.startswith(folder + "/") for path in paths), paths
    assert found[0]["name"] != good["name"]


def windows_name(step: dict) -> str:
    return re.sub(r"\$\{\{\s*matrix\.os\s*\}\}", "windows-latest", str(step["with"]["name"]))


def test_installer_uses_the_app_and_sidecar_of_the_same_run(workflow, job):
    downloads = {
        step["with"].get("name")
        for step in job["steps"][: compile_index(job)]
        if step.get("uses", "").startswith("actions/download-artifact@") and "if" not in step
    }
    needs = {job["needs"]} if isinstance(job["needs"], str) else set(job["needs"])
    for name, script in (("the app", "cmake --build"), ("the sidecar", "build_binary.py")):
        [(key, source)] = [
            (key, other)
            for key, other in workflow["jobs"].items()
            if other is not job and any(script in step.get("run", "") for step in other["steps"])
        ]
        assert key in needs, name
        uploads = [
            step
            for step in source["steps"]
            if step.get("uses", "").startswith("actions/upload-artifact@") and windows_name(step) in downloads
        ]
        assert uploads, f"{name}: no upload of {key} has a name in {downloads}"
        for step in uploads:
            assert step["with"]["if-no-files-found"] == "error"
            # The matrix job must not leave the app out on Windows.
            if "if" in step:
                assert re.search(r"(runner|matrix)\.os\s*==\s*'windows", step["if"], re.I), step["if"]
                assert "failure()" not in step["if"]


def test_upload_has_only_the_installer(job):
    options = job["steps"][upload_index(job)]["with"]
    assert re.search(r"agentic-reader-[^\n]*setup\.exe$", str(options["path"]).strip()), options["path"]
    assert "\n" not in str(options["path"]).strip()
    assert options["name"]
    assert options["if-no-files-found"] == "error"


# Signing


SECRET = re.compile(r"secrets\s*[.\[]", re.I)


def evaluate(expression: str, env: dict[str, str]):
    """A GitHub expression made of env, strings, ==, !=, !, && and ||."""
    text = re.sub(r"^\s*\$\{\{(.*)\}\}\s*$", r"\1", str(expression), flags=re.S)
    token = re.compile(r"\s*(?:('(?:[^']|'')*')|(&&|\|\||==|!=|!|\(|\))|([\w.-]+(?:\(\))?))")
    python, position = [], 0
    text = text.strip()
    while position < len(text):
        match = token.match(text, position)
        assert match, f"cannot read {expression!r}: use env, ==, !=, !, && and ||"
        string, operator, name = match.groups()
        position = match.end()
        if string:
            python.append(f"Value({string[1:-1].replace(chr(39) * 2, chr(39))!r})")
        elif operator:
            python.append({"&&": " and ", "||": " or ", "!": " not "}.get(operator, operator))
        elif name in ("true", "false"):
            python.append(f"Value({name == 'true'})")
        elif name == "success()":
            python.append("Value(True)")
        elif name == "runner.os":
            python.append("Value('Windows')")
        else:
            assert name.startswith(("env.", "secrets.")), f"{name} in {expression!r}: use env"
            python.append(f"Value({env.get(name, '')!r})")
    return eval("".join(python), {"Value": Value})


class Value:
    """GitHub compares strings without case, and a string never equals true."""

    def __init__(self, data):
        self.data = data

    def __eq__(self, other):
        if type(self.data) is not type(other.data):
            return False
        return str(self.data).lower() == str(other.data).lower()

    def __bool__(self):
        return bool(self.data)


def secret_names(workflow) -> set[str]:
    names = set()
    for text in strings(workflow):
        names |= set(re.findall(r"secrets\.(\w+)", text))
    return names


def signing_runs(workflow: dict, job: dict, present: bool) -> bool:
    """Whether the signing step runs when the secrets exist, or when none do."""
    secrets = {f"secrets.{name}": "value" if present else "" for name in secret_names(workflow)}
    env = {}
    for source in (workflow.get("env") or {}, job.get("env") or {}):
        for name, value in source.items():
            if SECRET.search(str(value)):
                result = evaluate(value, secrets)
                result = result.data if isinstance(result, Value) else result
                env[f"env.{name}"] = str(result).lower() if isinstance(result, bool) else str(result)
            else:
                env[f"env.{name}"] = str(value)
    condition = job["steps"][sign_index(job)].get("if", "true")
    return bool(evaluate(condition, env))


def test_signing_runs_only_when_the_secret_exists(workflow, job):
    assert secret_names(workflow), "signing must read the certificate from a secret"
    assert signing_runs(workflow, job, present=True)
    assert not signing_runs(workflow, job, present=False)


def test_no_condition_uses_secrets_directly(workflow):
    # GitHub refuses the whole workflow: "Unrecognized named-value: 'secrets'".
    for job in workflow["jobs"].values():
        for item in [job, *job["steps"]]:
            assert not SECRET.search(str(item.get("if", ""))), item.get("name")


def test_only_the_signing_step_gets_the_secret(workflow, job):
    """So a fork without secrets builds, and no other step can leak it."""
    signing = job["steps"][sign_index(job)]
    assert any(SECRET.search(str(value)) for value in signing.get("env", {}).values())
    assert not SECRET.search(str({key: value for key, value in signing.items() if key != "env"}))
    for value in strings({key: value for key, value in workflow.items() if key != "jobs"}):
        assert not SECRET.search(value) or re.search(r"!=\s*''\s*\}\}\s*$", value), value
    for other in workflow["jobs"].values():
        assert other.get("secrets") != "inherit"
        assert "environment" not in other
        for value in (other.get("env") or {}).values():
            assert not SECRET.search(str(value)) or re.search(r"!=\s*''\s*\}\}\s*$", str(value)), value
        for step in other["steps"]:
            # test_macos_app.py checks the macOS signing step, which has its own secrets (M8.4).
            own = r"secrets\.MACOS_\w+" if "sign_and_notarize.sh" in step.get("run", "") else r"(?!)"
            if step is not signing:
                assert not [v for v in strings(step) if SECRET.search(re.sub(own, "", v))], step.get("name")


def test_signing_never_prints_the_secret(job):
    step = job["steps"][sign_index(job)]
    names = [name for name, value in step["env"].items() if SECRET.search(str(value))]
    assert not re.search(r"\bset\s+-\w*x|Set-PSDebug|Get-ChildItem\s+env:|\bprintenv\b", step["run"], re.I)
    for line in joined(step).splitlines():
        if not any(re.search(rf"\b{re.escape(name)}\b", line) for name in names):
            continue
        assert not re.search(r"GITHUB_(ENV|OUTPUT|STEP_SUMMARY)", line), line
        printed = re.search(r"\b(echo|printf|Write-(Host|Output|Information|Warning|Error|Verbose))\b", line, re.I)
        assert not printed or re.search(r"\||>", line), line
        assert not re.fullmatch(r"\s*\$env:\w+\s*", line, re.I), line


def test_signing_covers_the_app_the_uninstaller_and_the_installer(iss, job):
    script = joined(job["steps"][sign_index(job)])
    app = re.search(r"signtool[^\n]*\bsign\b[^\n]*agentic-reader\.exe", script, re.I)
    assert app, "sign agentic-reader.exe before it is packed"
    compiled = [match for match in re.finditer(r"[^\n]*\biscc\b[^\n]*", script, re.I) if match.start() > app.start()]
    assert len(compiled) == 1, "compile again after the app is signed"
    assert "agentic-reader.iss" in compiled[0][0]
    tool = re.search(r"/S[\"']?(\w+)=", compiled[0][0])
    assert tool, "pass the signing command to ISCC with /S<name>="
    # Inno Setup signs the uninstaller and the installer with this.
    assert re.match(rf"{tool[1]}\b", iss.setup.get("signtool", "")), iss.setup.get("signtool")
    assert iss.setup.get("signeduninstaller", "yes").lower() in ("yes", "true", "1")


def test_the_script_compiles_without_a_certificate(iss):
    depth = 0
    for line in iss.lines:
        if re.match(r"#\s*(if|ifdef|ifndef|ifexist|ifnexist)\b", line, re.I):
            depth += 1
        elif re.match(r"#\s*endif\b", line, re.I):
            depth -= 1
        elif re.match(r"SignTool\s*=", line, re.I):
            assert depth > 0, "SignTool must be inside an #if"


def test_iscc_does_not_get_the_secret(job):
    step = job["steps"][sign_index(job)]
    names = [name for name, value in step["env"].items() if SECRET.search(str(value))]
    for line in joined(step).splitlines():
        if re.search(r"\biscc\b", line, re.I):
            assert not [name for name in names if re.search(rf"\b{re.escape(name)}\b", line)], "ISCC prints the command"


# Pinned tools


FETCH = re.compile(
    r"\b(curl|wget|Invoke-WebRequest|iwr|Invoke-RestMethod|irm|DownloadFile|Start-BitsTransfer)\b|gh\s+release\s+download",
    re.I,
)


def scripts(workflow):
    """(where, text) of each step and of the scripts in packaging/windows."""
    for name, job in workflow["jobs"].items():
        for step in job["steps"]:
            env = [f"{k}={v}" for source in (workflow, job, step) for k, v in (source.get("env") or {}).items()]
            yield f"{name}: {step.get('name')}", joined(step), "\n".join(env)
    for path in sorted(ISS.parent.glob("**/*")):
        if path.suffix.lower() in (".ps1", ".py", ".sh", ".cmd", ".bat"):
            yield path.name, re.sub(r"[`\\]\n\s*", " ", path.read_text(encoding="utf-8")), ""


def test_fetched_tools_are_pinned(workflow, job):
    for where, text, env in scripts(workflow):
        for line in text.splitlines():
            if re.search(r"\b(choco(\.exe)?|winget)\s+(install|upgrade)\b", line, re.I):
                assert re.search(r"--version[=\s]+[\"']?(\d+\.\d|\$)", line), f"{where}: {line}"
        if FETCH.search(text):
            assert re.search(r"\b[0-9a-f]{64}\b", text + env, re.I), f"{where}: a download needs a SHA-256"
            assert re.search(r"sha256sum|shasum|Get-FileHash|hashlib|certutil", text, re.I), f"{where}: check the SHA-256"
            assert not re.search(r"\bhttp://|/latest\b", text + env, re.I), where


def test_actions_from_outside_github_are_pinned_to_a_commit(job):
    for step in job["steps"]:
        uses = step.get("uses", "actions/")
        assert uses.startswith(("actions/", "./")) or re.search(r"@[0-9a-f]{40}$", uses), uses


# pdftoppm from the overlay poppler port


def on_platform(expression: str, name: str) -> bool:
    """A vcpkg platform expression for one of windows, linux and osx."""
    python = []
    for token in re.findall(r"\w+|\S", expression or name):
        if re.fullmatch(r"\w+", token):
            python.append(str(token == name or (token == "x64" and name != "osx")))
        else:
            python.append({"!": " not ", "&": " and ", "|": " or ", ",": " or ", "(": "(", ")": ")"}[token])
    return bool(eval("".join(python)))


def poppler_features(name: str) -> set[str]:
    found = set()
    for item in json.loads((ROOT / "vcpkg.json").read_text(encoding="utf-8"))["dependencies"]:
        if isinstance(item, dict) and item["name"] == "poppler" and on_platform(item.get("platform", ""), name):
            for feature in item.get("features", []):
                feature = {"name": feature} if isinstance(feature, str) else feature
                if on_platform(feature.get("platform", ""), name):
                    found.add(feature["name"])
    return found


@pytest.mark.parametrize(("name", "wanted"), [("windows", True), ("osx", True), ("linux", False)])
def test_poppler_tools_are_built_on_windows_and_macos_only(name, wanted):
    features = poppler_features(name)
    assert "private-api" in features
    assert ("tools" in features) == wanted


def test_poppler_port_has_a_tools_feature_that_is_off_by_default():
    port = ROOT / "vcpkg-overlays" / "poppler"
    manifest = json.loads((port / "vcpkg.json").read_text(encoding="utf-8"))
    assert "tools" in manifest["features"]
    defaults = [f if isinstance(f, str) else f["name"] for f in manifest["default-features"]]
    assert "tools" not in defaults
    portfile = re.sub(r"#[^\n]*", "", (port / "portfile.cmake").read_text(encoding="utf-8"))
    options = re.search(r"vcpkg_check_features\(([^)]*)\)", portfile)
    assert re.search(r"\btools\s+ENABLE_UTILS\b", options[1])
    assert not re.search(r"-DENABLE_UTILS\b", portfile), "a fixed value would hide the feature"
    assert re.search(r"vcpkg_copy_tools\([^)]*\bpdftoppm\b", portfile)

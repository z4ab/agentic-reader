"""build.yml builds, checks and uploads the sidecar binary on each OS (M8.1).

Interfaces chosen where the spec is silent, each with its reason:

- One matrix job runs `scripts/build_binary.py` on Linux, Windows and macOS.
  One job cannot drift between OSes. Its name and its other steps are free.
- The build and upload steps have no `if:`, so no OS can be left out quietly.
- Between them a step runs pytest with READER_SIDECAR_BINARY set. The spec
  wants `ready` on each OS, and only CI has all three.
- The upload is a `reader-sidecar*.tar.gz`. actions/upload-artifact drops file
  permissions, and the spec keeps the CLI's executable bit.
- The artifact name contains a `matrix.` value, because upload-artifact refuses
  a second artifact with the same name in a run.
- `if-no-files-found: error`, because the default only warns about a missing file.
- PyYAML (dev extra) reads the file, because text matching cannot tell which
  job a step belongs to.
"""

import re
from pathlib import Path

import pytest
import yaml

WORKFLOW = Path(__file__).resolve().parents[2] / ".github" / "workflows" / "build.yml"


@pytest.fixture(scope="module")
def workflow() -> dict:
    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))


@pytest.fixture
def job(workflow) -> dict:
    jobs = [
        job
        for job in workflow["jobs"].values()
        if any("build_binary.py" in step.get("run", "") for step in job["steps"])
    ]
    assert len(jobs) == 1, "exactly one job must run build_binary.py"
    return jobs[0]


def step_index(job: dict, what: str, match) -> int:
    found = [index for index, step in enumerate(job["steps"]) if match(step)]
    assert len(found) == 1, f"expected one step that {what}, found {len(found)}"
    return found[0]


def build_index(job: dict) -> int:
    return step_index(job, "builds the binary", lambda step: "build_binary.py" in step.get("run", ""))


def upload_index(job: dict) -> int:
    return step_index(
        job,
        "uploads the binary",
        lambda step: step.get("uses", "").startswith("actions/upload-artifact@")
        and "reader-sidecar" in str(step["with"]["path"]),
    )


def test_workflow_runs_only_by_hand(workflow):
    # YAML 1.1 reads the key `on` as True.
    triggers = workflow[True] if True in workflow else workflow["on"]
    names = {triggers} if isinstance(triggers, str) else set(triggers)
    assert names == {"workflow_dispatch"}


def test_binary_job_covers_every_os(job):
    assert "if" not in job
    match = re.fullmatch(r"\$\{\{\s*matrix\.([\w-]+)\s*\}\}", job["runs-on"])
    assert match, job["runs-on"]
    matrix = job["strategy"]["matrix"]
    assert "exclude" not in matrix
    runners = matrix.get(match[1]) or [entry[match[1]] for entry in matrix["include"]]
    assert {runner.split("-")[0] for runner in runners} == {"ubuntu", "windows", "macos"}


def test_binary_job_builds_then_uploads(job):
    build, upload = build_index(job), upload_index(job)
    assert build < upload
    assert "if" not in job["steps"][build]
    assert "if" not in job["steps"][upload]


def test_binary_job_tests_the_binary_before_upload(job):
    steps = job["steps"][build_index(job) : upload_index(job)]
    tested = [
        step
        for step in steps
        if "pytest" in step.get("run", "")
        and "if" not in step
        and "READER_SIDECAR_BINARY" in step["run"] + str(step.get("env", "")) + str(job.get("env", ""))
    ]
    assert tested, "run pytest with READER_SIDECAR_BINARY between the build and the upload"


def test_artifact_keeps_permissions_and_has_a_name_per_os(job):
    options = job["steps"][upload_index(job)]["with"]
    assert re.search(r"reader-sidecar.*\.tar\.gz$", str(options["path"]).strip()), options["path"]
    assert "matrix." in options["name"]
    assert options["if-no-files-found"] == "error"

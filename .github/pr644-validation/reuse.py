"""Explicit, immutable cross-run inputs for the PR644 diagnostic branch.

This does not issue a current-source production supplier receipt. It records
both sources, verifies the old artifact bytes and successful producers, and
rejects source changes outside the freshly rebuilt launcher, authority, app,
app boot extension and installer, and their executed validation fixtures.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[2]
CONFIG = json.loads((Path(__file__).parent / "suppliers.json").read_text())
REBUILT = {
    "compat/shell/gesher_launch.cc",
    "compat/usb_storage/protected_identity.cc",
    "tests/native/usb_protected_launch_test.cc",
    "tools/test_portable_launcher.py",
    "tests/portable/PortableLauncherHost.cc.in",
    "tools/package/gesher.iss",
    "tools/package/gesher-app.ps1",
    "tools/package/gesher-standalone-retirement.ps1",
    "tools/package/package-portable.ps1",
    "tools/tests/test_portable_package.py",
    "tests/windows/shell/NativeAppLauncherChecks.ps1",
    "tests/windows/helpers/PortableRuntimeProcess.cs",
    "app/java/com/gesher/server/CohostOwnerService.java",
    "app/java/com/gesher/server/SystemServer.java",
    "app/java/com/gesher/app/Launcher.java",
    "tools/test_cohost_retirement.py",
    "tests/standalone/CohostRetirementHost.java.in",
    ".github/workflows/ci.yml",
}


def require(value, message):
    if not value:
        raise RuntimeError(message)


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def api(endpoint):
    return json.loads(subprocess.check_output(["gh", "api", endpoint], cwd=ROOT))


def check_source():
    base = CONFIG["checkout_sha"]
    head = git("rev-parse", "HEAD")
    require(os.environ.get("GITHUB_REPOSITORY") == CONFIG["repository"], "Wrong repository")
    require(head == os.environ.get("GITHUB_SHA"), "Checkout is not the diagnostic candidate")
    require(not git("diff", "--name-only", "HEAD"), "Tracked source changed after checkout")
    changed = git("diff", "--name-only", base, "HEAD").splitlines()
    for name in changed:
        require(name in REBUILT or name.startswith(".github/pr644-validation/") or
                name == ".github/workflows/pr644-fast-validation.yml",
                "Reused component has changed source: " + name)
        require((ROOT / name).is_file(), "Unexpected deletion: " + name)
    require(any(name.startswith("compat/") for name in changed), "No candidate native fix")
    return {"mode": "pr644-focused-diagnostic", "reused_checkout": base,
            "candidate_checkout": head, "reused_run": CONFIG["run_id"],
            "changed_files": {name: sha(ROOT / name) for name in changed}}


def extract_archive(archive, destination):
    """Extract a verified archive without traversal, links or duplicate writes."""
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=False)
    with zipfile.ZipFile(archive) as package:
        members = package.infolist()
        require(len(members) <= 100000 and sum(x.file_size for x in members) <= 12 * 1024**3,
                "Artifact extraction bound exceeded")
        for member in members:
            path = PurePosixPath(member.filename)
            require(not path.is_absolute() and ".." not in path.parts and
                    "\\" not in member.filename and ":" not in member.filename and
                    stat.S_IFMT(member.external_attr >> 16) != stat.S_IFLNK, "Unsafe archive member")
            target = destination.joinpath(*path.parts)
            if member.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with package.open(member) as source, target.open("xb") as output:
                    shutil.copyfileobj(source, output)


def fetch_artifact(item):
    prefix = "repos/" + CONFIG["repository"]
    metadata = api(f"{prefix}/actions/artifacts/{item['id']}")
    require(metadata["name"] == item["name"] and not metadata["expired"], "Wrong or expired artifact")
    require(metadata["size_in_bytes"] == item["size"] and metadata.get("digest") == item["digest"],
            "Artifact metadata differs from pinned inventory: " + item["name"])
    require(metadata["workflow_run"]["id"] == CONFIG["run_id"] and
            metadata["workflow_run"]["head_sha"] == CONFIG["head_sha"], "Artifact belongs to another source/run")
    producer = api(f"{prefix}/actions/jobs/{item['producer_id']}")
    require(producer["run_id"] == CONFIG["run_id"] and producer["run_attempt"] == CONFIG["run_attempt"] and
            producer["name"] == item["producer_name"] and producer["status"] == "completed" and
            producer["conclusion"] == "success", "Supplier producer is not the pinned successful job")
    # Raw log bytes are parsed here, never rendered in the terminal. The hosted
    # CLI otherwise rejects ANSI bytes in successful producer build logs.
    logs = subprocess.check_output(["gh", "api", "--allow-escape-sequences",
                                    f"{prefix}/actions/jobs/{item['producer_id']}/logs"], cwd=ROOT)
    require(re.search(rb"(?m)^\S+ " + CONFIG["checkout_sha"].encode() + rb"\r?$", logs),
            "Producer checkout receipt missing: " + item["name"])
    upload = ("Artifact " + item["name"] + ".zip successfully finalized. Artifact ID " + str(item["id"])).encode()
    require(upload in logs, "Artifact upload receipt missing from pinned producer: " + item["name"])
    destination = ROOT / "fast-inputs" / item["destination"]
    archive = ROOT / "fast-inputs" / (item["destination"] + ".zip")
    with archive.open("wb") as output:
        subprocess.run(["gh", "api", "--allow-escape-sequences",
                        f"{prefix}/actions/artifacts/{item['id']}/zip"],
                       cwd=ROOT, stdout=output, check=True)
    require(archive.stat().st_size == item["size"] and "sha256:" + sha(archive) == item["digest"],
            "Downloaded artifact digest mismatch: " + item["name"])
    extract_archive(archive, destination)
    archive.unlink()
    print(f"REUSED {item['name']} artifact={item['id']} digest={item['digest']}", flush=True)
    return item


def verify_reused_runtime():
    """Verify the original production proof without relabeling its source/run.

    The regular same-run verifier remains unchanged. This diagnostic lane
    authenticates that verifier's successful original step and its immutable
    runtime bytes before replacing the separately rebuilt launcher and authority.
    """
    directory = ROOT / "dist"
    record = json.loads((directory / "web3-production-role.json").read_text(encoding="utf-8"))
    expected = {"source": CONFIG["checkout_sha"], "run": CONFIG["run_id"],
                "attempt": CONFIG["run_attempt"], "repository": CONFIG["repository"],
                "repository_id": CONFIG["repository_id"], "supplier_head": CONFIG["head_sha"]}
    require(all(str(record.get(k)) == str(v) for k, v in expected.items()),
            "Reused production role has a different original source/run")
    require(record.get("role") == "production" and record.get("test_hook_compiled") is False,
            "Expected an unchanged default-OFF production runtime")
    digest = sha(directory / "dalvikvm.exe")
    require(digest == record["executable_sha256"] == CONFIG["production_validation"]["runtime_sha256"],
            "Reused production executable changed")
    require(sha(directory / "dalvikvm.map") == record["executable_map_sha256"],
            "Reused production map changed")
    require(b"nativeRegisterFixture\0" not in (directory / "dalvikvm.exe").read_bytes() and
            not (directory / "dalvikvm-web3-query-test.exe").exists(),
            "Query fixture entered the diagnostic package")
    spec = importlib.util.spec_from_file_location("original_host_roles", ROOT / "tools/web3/host_roles.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    require(record["shared_sources"] == module.sources(), "Reused query-role sources changed")
    module.installer_excludes_fixture()
    proof = CONFIG["production_validation"]
    prefix = "repos/" + CONFIG["repository"]
    job = api(f"{prefix}/actions/jobs/{proof['job_id']}")
    require(job["run_id"] == CONFIG["run_id"] and job["run_attempt"] == CONFIG["run_attempt"] and
            job["name"] == "package" and job["status"] == "completed", "Wrong original package validation")
    steps = [step for step in job["steps"] if step["name"] == proof["step"]]
    require(len(steps) == 1 and steps[0]["conclusion"] == "success", "Original role verification did not pass")
    logs = subprocess.check_output(["gh", "api", "--allow-escape-sequences",
                                    f"{prefix}/actions/jobs/{proof['job_id']}/logs"], cwd=ROOT)
    marker = ("VERIFIED_WEB3_PRODUCTION_ONLY source=" + CONFIG["checkout_sha"] + " exe=" + digest).encode()
    require(re.search(rb"(?m)^\S+ " + re.escape(marker) + rb"\r?$", logs),
            "Original successful production-role receipt missing")
    result = {"mode": "diagnostic-reused-production", "original_source": CONFIG["checkout_sha"],
              "original_run": CONFIG["run_id"], "original_validation_job": proof["job_id"],
              "runtime_sha256": digest, "candidate_source": git("rev-parse", "HEAD")}
    (ROOT / "fast-inputs/production-reuse.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, sort_keys=True), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--check-source", action="store_true")
    action.add_argument("--verify-runtime", action="store_true")
    parser.add_argument("--inputs", choices=("package", "app", "boot"), default="package")
    args = parser.parse_args()
    receipt = check_source()
    if args.check_source:
        print(json.dumps(receipt, sort_keys=True))
        return
    if args.verify_runtime:
        verify_reused_runtime()
        return
    prefix = "repos/" + CONFIG["repository"]
    run = api(f"{prefix}/actions/runs/{CONFIG['run_id']}")
    require(run["head_sha"] == CONFIG["head_sha"] and run["status"] == "completed" and
            run["path"] == ".github/workflows/ci.yml" and
            run["repository"]["id"] == CONFIG["repository_id"], "Wrong original CI run")
    inventory = CONFIG["artifacts"] + CONFIG["app_artifacts"]
    names = {"package": {item["name"] for item in CONFIG["artifacts"]},
             "app": {"framework", "framework-classes", "framework-logs"},
             "boot": {"windows-x64", "framework", "boot-image"}}[args.inputs]
    selected = [item for item in inventory if item["name"] in names]
    require({item["name"] for item in selected} == names, "Missing required supplier")
    receipt["input_group"] = args.inputs
    (ROOT / "fast-inputs").mkdir(exist_ok=False)
    with ThreadPoolExecutor(max_workers=3) as workers:
        receipt["artifacts"] = list(workers.map(fetch_artifact, selected))
    (ROOT / "fast-inputs/reuse-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")


if __name__ == "__main__":
    main()

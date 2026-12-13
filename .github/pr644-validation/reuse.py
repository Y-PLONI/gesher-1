"""Explicit, immutable cross-run inputs for the PR644 diagnostic branch.

This does not issue a current-source production supplier receipt. It records
both sources, verifies the old artifact bytes and successful producers, and
rejects source changes outside the one freshly rebuilt native component.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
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
    "compat/usb_storage/authority_launch.cc",
    "compat/usb_storage/authority_launch.h",
    "compat/usb_storage/protected_runtime_session.cc",
    "tests/native/usb_crosssession_file_rpc.h",
    "tests/native/usb_protected_launch_test.cc",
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
    destination = ROOT / "fast-inputs" / item["destination"]
    archive = ROOT / "fast-inputs" / (item["destination"] + ".zip")
    destination.mkdir(parents=True, exist_ok=False)
    with archive.open("wb") as output:
        subprocess.run(["gh", "api", "--allow-escape-sequences",
                        f"{prefix}/actions/artifacts/{item['id']}/zip"],
                       cwd=ROOT, stdout=output, check=True)
    require(archive.stat().st_size == item["size"] and "sha256:" + sha(archive) == item["digest"],
            "Downloaded artifact digest mismatch: " + item["name"])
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
    archive.unlink()
    print(f"REUSED {item['name']} artifact={item['id']} digest={item['digest']}", flush=True)
    return item


def main():
    receipt = check_source()
    if sys.argv[1:] == ["--check-source"]:
        print(json.dumps(receipt, sort_keys=True))
        return
    require(not sys.argv[1:], "Unknown option")
    prefix = "repos/" + CONFIG["repository"]
    run = api(f"{prefix}/actions/runs/{CONFIG['run_id']}")
    require(run["head_sha"] == CONFIG["head_sha"] and run["path"] == ".github/workflows/ci.yml" and
            run["repository"]["id"] == CONFIG["repository_id"], "Wrong original CI run")
    (ROOT / "fast-inputs").mkdir(exist_ok=False)
    with ThreadPoolExecutor(max_workers=3) as workers:
        receipt["artifacts"] = list(workers.map(fetch_artifact, CONFIG["artifacts"]))
    (ROOT / "fast-inputs/reuse-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")


if __name__ == "__main__":
    main()

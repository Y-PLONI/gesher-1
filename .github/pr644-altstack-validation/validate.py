"""Bind fresh native signals to this source and immutable unchanged guest inputs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CONFIG = json.loads((HERE / "inputs.json").read_text())
SIGNAL = "compat/bionic/signal_bionic.cc"
FIXTURE = "tests/native/bionic_signal_stack_guarantee_test.cc"
PRODUCT_CHANGES = {SIGNAL, FIXTURE, "CMakeLists.txt", "tests/windows/tracks/42-exec.ps1"}
CMAKE_ADDITION = b'''# Actual host and Bionic sigaltstack entry points reserve native fault bootstrap room.
add_executable(bionic_signal_stack_guarantee_test tests/native/bionic_signal_stack_guarantee_test.cc)
target_compile_options(bionic_signal_stack_guarantee_test PRIVATE -Wall -Wextra -Werror)
target_link_libraries(bionic_signal_stack_guarantee_test PRIVATE gesher_bionic gesher_elf)

'''
TRACK_ADDITION = rb'''# Measure actual native exception reserve through both sigaltstack adapters.
# This deterministic check runs once, without the general check retry policy.
$stackGuaranteeOutput = & "$Dir/bionic_signal_stack_guarantee_test.exe" 2>&1 | Out-String
$stackGuaranteeCode = $LASTEXITCODE
Write-Host $stackGuaranteeOutput
if ($stackGuaranteeCode -eq 0 -and
    $stackGuaranteeOutput -match '(?m)^SIGNAL_STACK_GUARANTEE_SUMMARY \{"checks":[1-9][0-9]*,"failures":0\}\r?$') {
  Write-Host 'PASS  signal stack guarantee: actual host and Bionic native reserve and registration contracts'
} else {
  Write-Host "FAIL  signal stack guarantee: actual host and Bionic native reserve and registration contracts (exit $stackGuaranteeCode)"
  $failed++
}

'''
NATIVE_FILES = {
    "gesher-exec.exe", "altstack_contract_test.exe", "fault_contract_test.exe",
    "bionic_signal_stack_guarantee_test.exe", "bionic_signal_stack_guarantee_baseline.exe",
    "compiler-receipt.json", "compile_commands.json", "build.json",
}


def require(value, message):
    if not value:
        raise RuntimeError(message)


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def original_file(path):
    return subprocess.check_output(["git", "show", CONFIG["checkout_sha"] + ":" + path], cwd=ROOT)


def identity():
    return {"source": os.environ["GITHUB_SHA"], "run": os.environ["GITHUB_RUN_ID"],
            "attempt": os.environ["GITHUB_RUN_ATTEMPT"], "workflow": os.environ["GITHUB_WORKFLOW"]}


def verify_addition(candidate, original, addition, name):
    require(candidate.count(addition) == 1 and candidate.replace(addition, b"", 1) == original,
            "Changed beyond the exact new fixture addition: " + name)


def check_source():
    require(os.environ.get("GITHUB_REPOSITORY") == CONFIG["repository"] and
            os.environ.get("GITHUB_REPOSITORY_ID") == str(CONFIG["repository_id"]), "Wrong repository")
    require(git("rev-parse", "HEAD") == os.environ.get("GITHUB_SHA"), "Wrong candidate checkout")
    require(not git("diff", "--name-only", "HEAD"), "Tracked source changed after checkout")
    subprocess.run(["git", "merge-base", "--is-ancestor", CONFIG["checkout_sha"], "HEAD"],
                   cwd=ROOT, check=True)
    changed = git("diff", "--name-only", CONFIG["checkout_sha"], "HEAD").splitlines()
    require(PRODUCT_CHANGES <= set(changed), "Candidate lacks the signal repair and its regression gate")
    for name in changed:
        require(name in PRODUCT_CHANGES or name.startswith(".github/pr644-altstack-validation/") or
                name == ".github/workflows/pr644-altstack-validation.yml",
                "Reused component or unrelated source changed: " + name)
        require((ROOT / name).is_file(), "Unexpected deleted source: " + name)
    verify_addition((ROOT / "CMakeLists.txt").read_bytes(), original_file("CMakeLists.txt"),
                    CMAKE_ADDITION, "CMakeLists.txt")
    verify_addition((ROOT / "tests/windows/tracks/42-exec.ps1").read_bytes(),
                    original_file("tests/windows/tracks/42-exec.ps1"), TRACK_ADDITION, "42-exec.ps1")
    return {"candidate": identity(), "original_checkout": CONFIG["checkout_sha"],
            "original_head": CONFIG["head_sha"], "original_run": CONFIG["run_id"],
            "original_attempt": CONFIG["run_attempt"],
            "changed_files": {name: sha(ROOT / name) for name in changed}}


def api(endpoint):
    return json.loads(subprocess.check_output(["gh", "api", endpoint], cwd=ROOT))


def extract_selected(archive, destination, selected):
    destination.mkdir(parents=True, exist_ok=False)
    wanted = set(selected)
    names = set()
    with zipfile.ZipFile(archive) as package:
        members = package.infolist()
        require(len(members) <= 10000 and sum(x.file_size for x in members) <= 512 * 1024**2,
                "Guest artifact extraction bound exceeded")
        for member in members:
            path = PurePosixPath(member.filename)
            require(not path.is_absolute() and ".." not in path.parts and
                    "\\" not in member.filename and ":" not in member.filename and
                    stat.S_IFMT(member.external_attr >> 16) != stat.S_IFLNK, "Unsafe archive member")
            key = path.as_posix().casefold()
            require(key not in names, "Duplicate archive member")
            names.add(key)
            if member.filename not in wanted:
                continue
            require(not member.is_dir(), "Required guest input is a directory")
            target = destination.joinpath(*path.parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            with package.open(member) as source, target.open("xb") as output:
                shutil.copyfileobj(source, output)
    require(all((destination / name).is_file() for name in wanted), "Required guest input missing")


def fetch_original(item):
    prefix = "repos/" + CONFIG["repository"]
    run = api(f"{prefix}/actions/runs/{CONFIG['run_id']}/attempts/{CONFIG['run_attempt']}")
    require(run["id"] == CONFIG["run_id"] and run["run_attempt"] == CONFIG["run_attempt"] and
            run["head_sha"] == CONFIG["head_sha"] and run["status"] == "completed" and
            run["path"] == ".github/workflows/ci.yml" and
            run["repository"]["id"] == CONFIG["repository_id"], "Wrong original CI attempt")
    metadata = api(f"{prefix}/actions/artifacts/{item['id']}")
    require(metadata["name"] == item["name"] and not metadata["expired"] and
            metadata["size_in_bytes"] == item["size"] and metadata.get("digest") == item["digest"],
            "Original artifact metadata differs from the immutable inventory")
    owner = metadata["workflow_run"]
    require(owner["id"] == CONFIG["run_id"] and owner["head_sha"] == CONFIG["head_sha"] and
            owner["repository_id"] == owner["head_repository_id"] == CONFIG["repository_id"],
            "Wrong original artifact owner")
    job = api(f"{prefix}/actions/jobs/{item['producer_id']}")
    require(job["run_id"] == CONFIG["run_id"] and job["run_attempt"] == CONFIG["run_attempt"] and
            job["head_sha"] == CONFIG["head_sha"] and job["name"] == item["producer_name"] and
            job["status"] == "completed" and job["conclusion"] == "success", "Wrong successful producer")
    require(job["started_at"] <= metadata["created_at"] <= job["completed_at"],
            "Artifact was created outside its producer execution")
    logs = subprocess.check_output(["gh", "api", "--allow-escape-sequences",
                                    f"{prefix}/actions/jobs/{item['producer_id']}/logs"], cwd=ROOT)
    require(re.search(rb"(?m)^\S+ " + CONFIG["checkout_sha"].encode() + rb"\r?$", logs),
            "Exact original checkout receipt missing")
    marker = f"Artifact {item['name']}.zip successfully finalized. Artifact ID {item['id']}".encode()
    require(marker in logs, "Exact original upload receipt missing")
    destination = ROOT / "altstack-inputs" / item["name"]
    destination.parent.mkdir(exist_ok=True)
    archive = destination.with_suffix(".zip")
    with archive.open("xb") as output:
        subprocess.run(["gh", "api", "--allow-escape-sequences",
                        f"{prefix}/actions/artifacts/{item['id']}/zip"],
                       cwd=ROOT, stdout=output, check=True)
    require(archive.stat().st_size == item["size"] and "sha256:" + sha(archive) == item["digest"],
            "Downloaded original artifact digest mismatch")
    extract_selected(archive, destination, item["files"])
    archive.unlink()
    receipt = {**item, "original_checkout": CONFIG["checkout_sha"],
               "original_head": CONFIG["head_sha"], "original_run": CONFIG["run_id"],
               "original_attempt": CONFIG["run_attempt"],
               "selected_files": {name: sha(destination / name) for name in item["files"]}}
    write_json(destination.with_name(item["name"] + "-reuse.json"), receipt)
    print(f"REUSED {item['name']} id={item['id']} digest={item['digest']} source={CONFIG['checkout_sha']}",
          flush=True)
    return receipt


def native(record=False):
    source = check_source()
    directory = ROOT / "altstack-native"
    actual = {name: sha(directory / name) for name in sorted(NATIVE_FILES)}
    require({path.name for path in directory.iterdir()} ==
            (NATIVE_FILES if record else NATIVE_FILES | {"candidate.json"}), "Unexpected native bundle file")
    build = json.loads((directory / "build.json").read_text())
    require(build["original_signal_sha256"] == hashlib.sha256(original_file(SIGNAL)).hexdigest() and
            build["candidate_signal_sha256"] == sha(ROOT / SIGNAL) and
            build["fixture_sha256"] == sha(ROOT / FIXTURE) and
            build["compiler_receipt_sha256"] == actual["compiler-receipt.json"] and
            build["baseline_recompiled"] and build["candidate_recompiled"], "Native source/build proof differs")
    if record:
        receipt = {**source, "files": actual}
        write_json(directory / "candidate.json", receipt)
    else:
        receipt = json.loads((directory / "candidate.json").read_text())
        require(receipt["candidate"] == identity() and receipt["files"] == actual and
                receipt["changed_files"] == source["changed_files"] and
                receipt["original_checkout"] == CONFIG["checkout_sha"], "Wrong fresh native candidate")
    print("VERIFIED_FRESH_SIGNALS " + actual["gesher-exec.exe"], flush=True)
    return receipt


def prepare():
    receipt = native()
    with ThreadPoolExecutor(max_workers=2) as workers:
        receipt["suppliers"] = list(workers.map(fetch_original, CONFIG["artifacts"]))
    directory = ROOT / "altstack-run"
    directory.mkdir(exist_ok=False)
    for name in ("gesher-exec.exe", "altstack_contract_test.exe", "fault_contract_test.exe",
                 "bionic_signal_stack_guarantee_test.exe"):
        shutil.copyfile(ROOT / "altstack-native" / name, directory / name)
    shutil.copyfile(ROOT / "altstack-inputs/arm64/gesher_arm64.dll", directory / "gesher_arm64.dll")
    receipt["execution_files"] = {path.name: sha(path) for path in sorted(directory.iterdir())}
    write_json(ROOT / "altstack-inputs/prepared.json", receipt)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("check-source", "record-native", "verify-native", "prepare"))
    command = parser.parse_args().command
    if command == "check-source":
        print(json.dumps(check_source(), sort_keys=True))
    elif command == "record-native":
        native(record=True)
    elif command == "verify-native":
        native()
    else:
        prepare()


if __name__ == "__main__":
    main()

"""Immutable current-runtime reuse for the PR644 portable-transfer diagnostic.

The original supplier checkout/run remain explicit. Only the production
authority is rebuilt; the main installer, nested authority installer and
portable ZIP are produced again with their unchanged production recipes.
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
import zipfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CONFIG = json.loads((HERE / "inputs.json").read_text())
PRODUCT_CHANGES = {
    "compat/usb_storage/private_data_migration.cc",
    "compat/usb_storage/portable_profile.inc",
    "tests/native/portable_data_archive_test.cc",
    "tests/windows/shell/PortableTransferChecks.ps1",
    "tests/windows/helpers/PortableTransferInventory.ps1",
    "tools/test_portable_transfer_inventory.py",
    ".github/workflows/ci.yml",
}
NATIVE_FILES = {
    "gesher-usb-authority.exe", "private_data_migration_test.exe",
    "portable_data_archive_test.exe", "portable_data_cipher_test.exe",
    "private_system_view_acl_test.exe",
    "compiler-receipt.json", "compile_commands.json",
}
CI_INVENTORY_STEP = (
    b"      - name: Portable transfer inventory and retained generation contracts\n"
    b"        if: ${{ !cancelled() }}\n"
    b"        shell: pwsh\n"
    b"        run: |\n"
    b"          $inventoryPowerShell = (Get-Command pwsh -ErrorAction Stop).Source\n"
    b"          python tools/test_portable_transfer_inventory.py --powershell $inventoryPowerShell\n"
    b"          if ($LASTEXITCODE -ne 0) { throw 'Portable transfer inventory contracts failed' }\n"
)


def require(value, message):
    if not value:
        raise RuntimeError(message)


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def current_identity():
    return {"source": os.environ["GITHUB_SHA"], "run": os.environ["GITHUB_RUN_ID"],
            "attempt": os.environ["GITHUB_RUN_ATTEMPT"], "workflow": os.environ["GITHUB_WORKFLOW"]}


def verify_ci_change(candidate, original):
    """Allow exactly the new host contract, preserving every supplier recipe."""
    require(candidate.count(CI_INVENTORY_STEP) == 1 and
            candidate.replace(CI_INVENTORY_STEP, b"", 1) == original,
            "Canonical CI changed beyond the exact inventory contract step")
    job = re.search(rb"(?ms)^  windows-host-contracts:\n.*?(?=^  [A-Za-z0-9_-]+:|\Z)", candidate)
    require(job is not None and CI_INVENTORY_STEP in job.group(),
            "Inventory contract is outside the existing Windows host matrix")


def check_source():
    require(os.environ.get("GITHUB_REPOSITORY") == CONFIG["repository"] and
            os.environ.get("GITHUB_REPOSITORY_ID") == str(CONFIG["repository_id"]), "Wrong repository")
    require(git("rev-parse", "HEAD") == os.environ.get("GITHUB_SHA"), "Checkout is not this candidate")
    require(not git("diff", "--name-only", "HEAD"), "Tracked source changed after checkout")
    original_ci = subprocess.check_output(
        ["git", "show", CONFIG["checkout_sha"] + ":.github/workflows/ci.yml"], cwd=ROOT)
    verify_ci_change((ROOT / ".github/workflows/ci.yml").read_bytes(), original_ci)
    changed = git("diff", "--name-only", CONFIG["checkout_sha"], "HEAD").splitlines()
    require("compat/usb_storage/private_data_migration.cc" in changed, "Candidate has no authority fix")
    for name in changed:
        require(name in PRODUCT_CHANGES or name.startswith(".github/pr644-transfer-validation/") or
                name == ".github/workflows/pr644-portable-transfer.yml",
                "Reused component has changed source: " + name)
        require((ROOT / name).is_file(), "Unexpected deleted source: " + name)
    return {"mode": "diagnostic-authority-rebuild", "candidate": current_identity(),
            "original_checkout": CONFIG["checkout_sha"], "original_head": CONFIG["head_sha"],
            "original_run": CONFIG["run_id"], "original_attempt": CONFIG["run_attempt"],
            "changed_files": {name: sha(ROOT / name) for name in changed}}


def api(endpoint):
    return json.loads(subprocess.check_output(["gh", "api", endpoint], cwd=ROOT))


def original_run():
    prefix = "repos/" + CONFIG["repository"]
    run = api(f"{prefix}/actions/runs/{CONFIG['run_id']}/attempts/{CONFIG['run_attempt']}")
    require(run["id"] == CONFIG["run_id"] and run["run_attempt"] == CONFIG["run_attempt"] and
            run["head_sha"] == CONFIG["head_sha"] and run["status"] == "completed" and
            run["path"] == ".github/workflows/ci.yml" and
            run["repository"]["id"] == CONFIG["repository_id"], "Wrong original CI attempt")


def extract_archive(archive, destination):
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=False)
    names = set()
    with zipfile.ZipFile(archive) as package:
        members = package.infolist()
        require(len(members) <= 100000 and sum(x.file_size for x in members) <= 12 * 1024**3,
                "Artifact extraction bound exceeded")
        for member in members:
            path = PurePosixPath(member.filename)
            require(not path.is_absolute() and ".." not in path.parts and
                    "\\" not in member.filename and ":" not in member.filename and
                    stat.S_IFMT(member.external_attr >> 16) != stat.S_IFLNK, "Unsafe archive member")
            key = path.as_posix().casefold()
            require(key not in names, "Duplicate archive member")
            names.add(key)
            target = destination.joinpath(*path.parts)
            if member.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with package.open(member) as source, target.open("xb") as output:
                    shutil.copyfileobj(source, output)


def fetch_original(name, destination):
    original_run()
    items = [item for item in CONFIG["artifacts"] if item["name"] == name]
    require(len(items) == 1, "Unpinned supplier")
    item = items[0]
    prefix = "repos/" + CONFIG["repository"]
    metadata = api(f"{prefix}/actions/artifacts/{item['id']}")
    require(metadata["name"] == name and not metadata["expired"] and
            metadata["size_in_bytes"] == item["size"] and metadata.get("digest") == item["digest"],
            "Supplier metadata differs from immutable inventory")
    require(metadata["workflow_run"]["id"] == CONFIG["run_id"] and
            metadata["workflow_run"]["head_sha"] == CONFIG["head_sha"] and
            metadata["workflow_run"]["repository_id"] == CONFIG["repository_id"] and
            metadata["workflow_run"]["head_repository_id"] == CONFIG["repository_id"], "Wrong supplier identity")
    job = api(f"{prefix}/actions/jobs/{item['producer_id']}")
    require(job["run_id"] == CONFIG["run_id"] and job["run_attempt"] == CONFIG["run_attempt"] and
            job["head_sha"] == CONFIG["head_sha"] and job["name"] == item["producer_name"] and
            job["status"] == "completed" and job["conclusion"] == "success", "Wrong supplier producer")
    require(job["started_at"] <= metadata["created_at"] <= job["completed_at"], "Artifact outside producer execution")
    logs = subprocess.check_output(["gh", "api", "--allow-escape-sequences",
                                    f"{prefix}/actions/jobs/{item['producer_id']}/logs"], cwd=ROOT)
    require(re.search(rb"(?m)^\S+ " + CONFIG["checkout_sha"].encode() + rb"\r?$", logs),
            "Exact original checkout receipt missing")
    marker = ("Artifact " + name + ".zip successfully finalized. Artifact ID " + str(item["id"])).encode()
    require(marker in logs, "Exact producer upload receipt missing")
    if name == "gesher-setup":
        proof = CONFIG["production_validation"]
        steps = [step for step in job["steps"] if step["name"] == proof["step"]]
        require(job["id"] == proof["job_id"] and len(steps) == 1 and steps[0]["conclusion"] == "success",
                "Original production-role verification did not pass")
        marker = ("VERIFIED_WEB3_PRODUCTION_ONLY source=" + CONFIG["checkout_sha"] +
                  " exe=" + proof["runtime_sha256"]).encode()
        require(re.search(rb"(?m)^\S+ " + re.escape(marker) + rb"\r?$", logs),
                "Original production runtime receipt missing")
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    archive = destination.with_name(destination.name + ".zip")
    with archive.open("xb") as output:
        subprocess.run(["gh", "api", "--allow-escape-sequences",
                        f"{prefix}/actions/artifacts/{item['id']}/zip"],
                       cwd=ROOT, stdout=output, check=True)
    require(archive.stat().st_size == item["size"] and "sha256:" + sha(archive) == item["digest"],
            "Downloaded supplier digest mismatch")
    extract_archive(archive, destination)
    archive.unlink()
    receipt = {"original_checkout": CONFIG["checkout_sha"], "original_run": CONFIG["run_id"],
               "original_head": CONFIG["head_sha"], "original_attempt": CONFIG["run_attempt"], **item}
    write_json(destination.with_name(destination.name + "-reuse.json"), receipt)
    print(f"REUSED {name} id={item['id']} digest={item['digest']} source={CONFIG['checkout_sha']}", flush=True)
    return receipt


def files(directory):
    directory = Path(directory)
    return {path.relative_to(directory).as_posix(): sha(path)
            for path in sorted(directory.rglob("*")) if path.is_file()}


def module(path, name):
    spec = importlib.util.spec_from_file_location(name, ROOT / path)
    value = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(value)
    return value


def runtime_sources(app, dist):
    """Reverse only the unchanged manifest's BuildDir-to-App file mapping.

    The portable ZIP contains the installer's entire runtime. Five supplier
    notices live under App/licenses instead of their original BuildDir root.
    Deriving this mapping from the actual manifest avoids a second inventory.
    """
    mapping = {}
    in_files = False
    for line in (ROOT / "tools/package/gesher.iss").read_text(encoding="utf-8-sig").splitlines():
        if line.startswith("["):
            in_files = line == "[Files]"
            continue
        if not in_files or not line.startswith("Source:"):
            continue
        pairs = [re.fullmatch(r'\s*(\w+):\s*(.*?)\s*', part) for part in line.split(";")]
        require(all(pairs), "Unsupported original installer entry")
        fields = {match[1]: match[2].strip('"') for match in pairs}
        source = fields["Source"]
        if not source.startswith("{#BuildDir}\\") or fields.get("Flags") == "dontcopy":
            continue
        require(fields["DestDir"].startswith("{app}") and "DestName" not in fields,
                "Unsupported reused runtime destination")
        relative = PurePosixPath(source[len("{#BuildDir}\\"):].replace("\\", "/"))
        destination = fields["DestDir"][len("{app}"):].strip("\\").replace("\\", "/")
        parent = app / destination
        recursive = "recursesubdirs" in fields.get("Flags", "").split()
        matches = list(parent.rglob(relative.name) if recursive else parent.glob(relative.name))
        matches = [path for path in matches if path.is_file()]
        require(matches, "Missing packaged supplier input: " + source)
        for path in matches:
            suffix = path.relative_to(parent) if recursive else Path(path.name)
            target = dist.joinpath(*relative.parent.parts) / suffix
            key = target.relative_to(dist).as_posix()
            require(key not in mapping, "Ambiguous original runtime input: " + key)
            if target.exists():
                require(sha(target) == sha(path), "Reconstructed runtime input differs: " + key)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, target)
            mapping[key] = {"portable": "App/" + path.relative_to(app).as_posix(), "sha256": sha(path)}
    require({"dalvikvm.exe", "gesher-app.jar", "framework/x86_64/boot-gesher-app.art",
             "protected-runtime-setup.exe"} <= mapping.keys(), "Incomplete original runtime mapping")
    return mapping


def native(directory, record=False):
    directory = Path(directory)
    source = check_source()
    actual = {name: sha(directory / name) for name in sorted(NATIVE_FILES)}
    if record:
        receipt = {**source, "files": actual}
        write_json(directory / "candidate.json", receipt)
    else:
        receipt = json.loads((directory / "candidate.json").read_text())
        require(receipt["candidate"] == current_identity() and receipt["files"] == actual and
                receipt["changed_files"] == source["changed_files"] and
                receipt["original_checkout"] == CONFIG["checkout_sha"], "Native candidate receipt mismatch")
    print("VERIFIED_FRESH_AUTHORITY " + actual["gesher-usb-authority.exe"], flush=True)
    return receipt


def prepare_package():
    receipt = check_source()
    destination = ROOT / "transfer-inputs"
    destination.mkdir(exist_ok=False)
    requested = [("gesher-setup", destination / "installer"),
                 ("filesystem-tools", destination / "filesystem")]
    with ThreadPoolExecutor(max_workers=2) as workers:
        receipt["suppliers"] = list(workers.map(lambda item: fetch_original(*item), requested))
    original = destination / "installer"
    zips = list(original.glob("*-portable.zip"))
    setups = list(original.glob("gesher-setup-*.exe"))
    require(len(zips) == len(setups) == 1, "Pinned package lacks exact installer/portable pair")
    extract_archive(zips[0], destination / "portable")
    portable = destination / "portable/GesherPortable"
    app = portable / "App"
    provenance = module("tests/e2e/runtime_provenance.py", "original_runtime_provenance")
    receipt["original_runtime_proof"] = provenance.verify_runtime(app, setups[0], CONFIG["checkout_sha"])
    require(sha(app / "dalvikvm.exe") == CONFIG["production_validation"]["runtime_sha256"],
            "Original production ART executable differs")
    receipt["original_portable_files"] = files(portable)
    dist = ROOT / "dist"
    shutil.copytree(app, dist)
    receipt["runtime_mapping"] = runtime_sources(app, dist)
    (dist / "protected-runtime-setup.exe").unlink()
    candidate = native(ROOT / "transfer-native")
    shutil.copyfile(ROOT / "transfer-native/gesher-usb-authority.exe", dist / "gesher-usb-authority.exe")
    receipt["native"] = candidate
    write_json(destination / "reuse.json", receipt)
    print("PREPARED unchanged current app/boot/ART/native payload and fresh authority", flush=True)


def record_package():
    check_source()
    receipt = json.loads((ROOT / "transfer-inputs/reuse.json").read_text())
    require(receipt["candidate"] == current_identity(), "Package preparation belongs to another candidate")
    native(ROOT / "transfer-native")
    installers = list((ROOT / "installer").glob("gesher-setup-*.exe"))
    zips = list((ROOT / "installer").glob("*-portable.zip"))
    require(len(installers) == len(zips) == 1, "Fresh installer/portable pair missing")
    checked = ROOT / "transfer-output-check"
    extract_archive(zips[0], checked)
    portable = checked / "GesherPortable"
    output = files(portable)
    original = receipt["original_portable_files"]
    require(output.keys() == original.keys(), "Fresh package changes the original file inventory")
    changed = {name for name in output if output[name] != original[name]}
    require(changed <= {"App/protected-runtime-setup.exe", "App/gesher-version.ini"} and
            "App/protected-runtime-setup.exe" in changed, "Unexpected portable runtime replacement")
    require(output["App/protected-runtime-setup.exe"] == sha(ROOT / "dist/protected-runtime-setup.exe"),
            "Portable ZIP does not contain the freshly built authority installer")
    require(sha(ROOT / "dist/gesher-usb-authority.exe") ==
            receipt["native"]["files"]["gesher-usb-authority.exe"], "Authority changed during packaging")
    provenance = module("tests/e2e/runtime_provenance.py", "candidate_runtime_provenance")
    receipt["candidate_runtime_proof"] = provenance.verify_runtime(portable / "App", installers[0],
                                                                    os.environ["GITHUB_SHA"])
    receipt["changed_portable_files"] = sorted(changed)
    receipt["package_files"] = files(ROOT / "installer")
    receipt["protected_runtime_setup_sha256"] = output["App/protected-runtime-setup.exe"]
    write_json(ROOT / "installer/transfer-candidate.json", receipt)
    print("VERIFIED_TRANSFER_PACKAGE unchanged app/boot/ART and all native runtime files; fresh authority installer", flush=True)


def verify_package(directory):
    source = check_source()
    directory = Path(directory)
    receipt = json.loads((directory / "transfer-candidate.json").read_text())
    require(receipt["candidate"] == current_identity() and
            receipt["changed_files"] == source["changed_files"] and
            receipt["original_checkout"] == CONFIG["checkout_sha"], "Wrong fresh package candidate")
    observed = files(directory)
    del observed["transfer-candidate.json"]
    require(observed == receipt["package_files"], "Downloaded candidate package bytes changed")
    print("VERIFIED_TRANSFER_INPUT current candidate installer/ZIP with explicit immutable original suppliers", flush=True)
    return receipt


def verify_installed(directory):
    receipt = verify_package(directory)
    authority = Path(os.environ["ProgramFiles"]) / "Gesher Raw USB Broker/gesher-usb-authority.exe"
    digest = sha(authority)
    require(digest == receipt["native"]["files"]["gesher-usb-authority.exe"],
            "Installed service authority is not this freshly built candidate")
    result = {"candidate": current_identity(), "installed_authority": str(authority),
              "sha256": digest, "original_checkout": CONFIG["checkout_sha"]}
    destination = ROOT / "out/transfer-evidence"
    destination.mkdir(parents=True, exist_ok=True)
    write_json(destination / "installed-authority.json", result)
    print("VERIFIED_INSTALLED_AUTHORITY " + json.dumps(result, sort_keys=True), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check-source")
    for name in ("record-native", "verify-native", "verify-package", "verify-installed"):
        commands.add_parser(name).add_argument("directory", type=Path)
    fetch = commands.add_parser("fetch-original")
    fetch.add_argument("name", choices=[item["name"] for item in CONFIG["artifacts"]])
    fetch.add_argument("destination", type=Path)
    commands.add_parser("prepare-package")
    commands.add_parser("record-package")
    args = parser.parse_args()
    if args.command == "check-source":
        print(json.dumps(check_source(), sort_keys=True))
    elif args.command == "record-native":
        native(args.directory, record=True)
    elif args.command == "verify-native":
        native(args.directory)
    elif args.command == "fetch-original":
        check_source()
        fetch_original(args.name, args.destination)
    elif args.command == "prepare-package":
        prepare_package()
    elif args.command == "record-package":
        record_package()
    elif args.command == "verify-package":
        verify_package(args.directory)
    elif args.command == "verify-installed":
        verify_installed(args.directory)


if __name__ == "__main__":
    main()

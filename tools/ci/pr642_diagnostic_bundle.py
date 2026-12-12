"""Receive one historical supplier bundle for explicit PR642 diagnostics.

The source attempt and diagnostic consumer are authenticated separately.
GITHUB_* is never rewritten. Unchanged receipt predicates, archive verifier,
bundle verifier and assembler come from the original integration checkout.
This adapter never issues a canonical CI receipt or changes a required gate.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

REPOSITORY = "gesher-runtime/gesher"
REPOSITORY_ID = "1426153186"
SOURCE_RUN = "49030505780"
SOURCE_ATTEMPT = "1"
SOURCE_HEAD = "f59b7ad7f9a08bd55048a1daca9f518a7e2d4c74"
SOURCE_CHECKOUT = "1eca17f28418b420f9e667bfc1bead8418395723"
SOURCE_BASE = "46c9a57f355b2088ea3640158ef731bb83df1afd"
SOURCE_PRODUCER = 150820986010
SOURCE_ARTIFACT = 16641648037
SOURCE_DIGEST = "sha256:9b47a1c1b45e73e07aba68cf47b43a80ad9e376417684a41cc1297cfc2eaca98"
WORKFLOW = "PR642 diagnostic only"
DIAGNOSTIC_BRANCH = "palmoni5/pr642-diagnostics-20261213"
MANIFEST = "tools/ci/test_shard_artifacts.json"
SOURCE_CONTEXT = {
    "repo": REPOSITORY, "repo_id": REPOSITORY_ID, "head_repo": REPOSITORY_ID,
    "run_id": SOURCE_RUN, "attempt": SOURCE_ATTEMPT, "head": SOURCE_HEAD,
    "checkout": SOURCE_CHECKOUT, "workflow": "ci",
}


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def git(root, *arguments):
    return subprocess.check_output(
        ["git", "-C", str(root), *arguments], text=True).strip()


def verify_checkout(root, *, initial=False):
    require(git(root, "rev-parse", "HEAD") == SOURCE_CHECKOUT,
            "Source is not the original integration checkout")
    require(git(root, "rev-parse", "HEAD^1") == SOURCE_BASE,
            "Original integration base differs")
    require(git(root, "rev-parse", "HEAD^2") == SOURCE_HEAD,
            "Original integration PR head differs")
    untracked = "all" if initial else "no"
    require(not git(root, "status", "--porcelain=v1", f"--untracked-files={untracked}"),
            "Original source was modified before diagnostic verification")


def consumer_context(receipts):
    """Authenticate the real diagnostic run, using its unchanged environment."""
    env = os.environ
    require(env.get("GITHUB_ACTIONS") == "true", "Actions diagnostics only")
    require(env.get("GITHUB_REPOSITORY") == REPOSITORY
            and env.get("GITHUB_REPOSITORY_ID") == REPOSITORY_ID,
            "Diagnostic repository differs")
    require(env.get("GITHUB_EVENT_NAME") == "push"
            and env.get("GITHUB_WORKFLOW") == WORKFLOW,
            "The explicitly selected diagnostic branch push is required")
    require(env.get("GITHUB_ACTOR") == "palmoni5"
            and env.get("GITHUB_TRIGGERING_ACTOR") == "palmoni5",
            "This diagnostic session must run as palmoni5")
    ref = env.get("GITHUB_REF", "")
    require(ref == f"refs/heads/{DIAGNOSTIC_BRANCH}",
            "Diagnostics require the exact temporary branch")
    require(env.get("GITHUB_WORKFLOW_REF") ==
            f"{REPOSITORY}/.github/workflows/webview.yml@{ref}",
            "Diagnostic workflow path/ref differs")
    run_id, attempt, head = (env.get(key, "") for key in
                            ("GITHUB_RUN_ID", "GITHUB_RUN_ATTEMPT", "GITHUB_SHA"))
    require(bool(re.fullmatch(r"[1-9][0-9]*", run_id))
            and bool(re.fullmatch(r"[1-9][0-9]*", attempt))
            and bool(re.fullmatch(r"[0-9a-f]{40}", head)),
            "Diagnostic consumer identity is incomplete")
    require(run_id != SOURCE_RUN and head not in (SOURCE_HEAD, SOURCE_CHECKOUT),
            "The source identity cannot masquerade as the diagnostic branch")
    run = receipts.get_json(
        f"repos/{REPOSITORY}/actions/runs/{run_id}/attempts/{attempt}")
    require(receipts.exact_run(run, run_id, attempt, head, REPOSITORY_ID,
                              REPOSITORY_ID, REPOSITORY, WORKFLOW),
            "Diagnostic consumer API identity differs")
    require(run.get("event") == "push"
            and run.get("path") == ".github/workflows/webview.yml"
            and run.get("head_branch") == ref.removeprefix("refs/heads/")
            and run.get("status") == "in_progress"
            and (run.get("head_repository") or {}).get("full_name") == REPOSITORY,
            "Diagnostic consumer is not the selected temporary branch run")
    return {"repository": REPOSITORY, "run_id": run_id, "attempt": attempt,
            "head": head, "workflow": WORKFLOW, "ref": ref, "actor": "palmoni5"}


def source_snapshot(receipts):
    """Prove attempt 1 explicitly, even if a later attempt now exists."""
    endpoint = f"repos/{REPOSITORY}/actions/runs/{SOURCE_RUN}"
    run = receipts.get_json(f"{endpoint}/attempts/{SOURCE_ATTEMPT}")
    require(receipts.exact_run(run, SOURCE_RUN, SOURCE_ATTEMPT, SOURCE_HEAD,
                              REPOSITORY_ID, REPOSITORY_ID, REPOSITORY, "ci"),
            "Historical source run identity differs")
    require(run.get("status") == "completed" and run.get("conclusion") == "failure"
            and run.get("event") == "pull_request"
            and run.get("path") == ".github/workflows/ci.yml"
            and (run.get("head_repository") or {}).get("full_name") == REPOSITORY,
            "Historical source attempt differs from the reviewed failed CI attempt")
    producer = receipts.select_producer(
        SOURCE_CONTEXT, receipts.read_jobs(SOURCE_CONTEXT), "core-suppliers")
    require(producer.get("id") == SOURCE_PRODUCER,
            "Historical bundle producer is not the reviewed original job")
    inventory = receipts.read_artifacts(f"{endpoint}/artifacts", name="core-suppliers")
    artifact = receipts.select_supplier(
        SOURCE_CONTEXT, inventory, "core-suppliers", producer)
    require(artifact.get("id") == SOURCE_ARTIFACT
            and artifact.get("digest") == SOURCE_DIGEST,
            "Historical bundle ID or digest differs from the reviewed archive")
    return receipts.run_snapshot(run), producer, artifact


def file_digest(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def verify_historical_production(root, runtime):
    """Apply the original default-OFF role predicates to the proved source.

    host_roles.verify() obtains the current Actions context internally. This
    explicit historical adapter retains its production predicates and invokes
    its unchanged helpers, supplying the already authenticated source context.
    It never calls context(), changes GITHUB_*, or qualifies the consumer as CI.
    """
    spec = importlib.util.spec_from_file_location(
        "pr642_historical_host_roles", root / "tools/web3/host_roles.py")
    roles = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(roles)
    require(roles.ROOT.resolve() == root, "Host-role verifier came from another checkout")
    source_info = {
        "source": SOURCE_CHECKOUT, "repository": REPOSITORY,
        "repository_id": REPOSITORY_ID, "run": SOURCE_RUN,
        "attempt": SOURCE_ATTEMPT, "event": "pull_request",
        "supplier_head": SOURCE_HEAD, "head_repository_id": REPOSITORY_ID,
    }
    production = json.loads((runtime / "web3-production-role.json").read_text(encoding="utf-8"))
    # These bytes already match the pinned source bundle's complete file ledger.
    producer = roles.supplier_context(runtime / "web3-production-role.json", source_info, "production")
    roles.require(production["role"] == "production" and production["test_hook_compiled"] is False,
                  "Expected default-OFF production role")
    roles.require(roles.sha(runtime / "dalvikvm.exe") == production["executable_sha256"],
                  "Production executable copy mismatch")
    roles.require(roles.SENTINEL not in (runtime / "dalvikvm.exe").read_bytes(),
                  "Test registration in normal runtime")
    roles.require(roles.sha(runtime / "dalvikvm.map") == production["executable_map_sha256"],
                  "Production exact map copy mismatch")
    roles.installer_excludes_fixture()
    roles.verify_selected(runtime, production.get("selected_link"), production["compiler"], producer,
                          roles.production_targets(runtime, production, source_info, hook=False), "production")
    roles.require(not (runtime / roles.HOOK).exists(),
                  "Normal suite/package must not consume query-hook artifact")
    print("DIAGNOSTIC_ONLY_HISTORICAL_PRODUCTION " + json.dumps({
        "source": source_info, "executable_sha256": production["executable_sha256"],
        "default_off_role_verified": True, "canonical_qualification": False}, sort_keys=True), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", required=True, type=Path)
    parser.add_argument("--destination", default="ci-suppliers/pr642-diagnostic", type=Path)
    parser.add_argument("--runtime", default="dist", type=Path)
    args = parser.parse_args()
    root = args.source_root.resolve(strict=True)
    verify_checkout(root, initial=True)
    os.chdir(root)
    sys.path.insert(0, str(root / "tools/ci"))
    receipts = importlib.import_module("artifact_receipt")
    require(receipts.ROOT.resolve() == root,
            "Receipt validator was imported from another checkout")
    consumer = consumer_context(receipts)
    print("DIAGNOSTIC_ONLY " + json.dumps({
        "consumer": consumer, "historical_source": SOURCE_CONTEXT,
        "source_workflow_conclusion": "failure",
        "canonical_qualification": False}, sort_keys=True), flush=True)

    raw = (root / MANIFEST).read_bytes()
    relative, committed = receipts.committed_manifest(MANIFEST, raw, SOURCE_CONTEXT)
    specs = receipts.batch_manifest(raw)
    destination = receipts.new_destination(args.destination)
    runtime = receipts.new_destination(args.runtime)
    before = source_snapshot(receipts)
    source_run, producer, artifact = before
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="pr642-diagnostic-", dir=destination.parent) as temporary:
        staging = Path(temporary) / "bundle"
        receipts.download(artifact, staging)
        ledger = receipts.verify_bundle(staging, specs, relative, committed, SOURCE_CONTEXT)
        require(ledger["attempt"] == SOURCE_ATTEMPT, "Historical bundle attempt differs")
        after = source_snapshot(receipts)
        require(after[0] == before[0]
                and receipts.supplier_identity(after[1:]) ==
                receipts.supplier_identity(before[1:]),
                "Historical source evidence changed during the download")
        require(consumer_context(receipts) == consumer,
                "Diagnostic consumer changed during the download")
        verify_checkout(root)
        require(not os.path.lexists(destination),
                "Diagnostic bundle destination appeared during verification")
        os.rename(staging, destination)

    # Same owner/prefix assignments as ci.yml test-shards. No archive member
    # is executed here; the unchanged assembler rejects member collisions.
    prefixes = {"libs_tests": "libs-tests", "art_gtests": "art-gtests", "native2": "native2"}
    owners = root / "pr642-diagnostic-owners.json"
    require(not os.path.lexists(owners), "Diagnostic ownership ledger already exists")
    for spec in specs:
        command = [sys.executable, "tools/surface/assemble-artifacts.py",
                   "--source", str(destination / "artifacts" / spec["destination"]),
                   "--destination", str(runtime), "--ledger", str(owners),
                   "--owner", spec["destination"]]
        if spec["destination"] in prefixes:
            command += ["--prefix", prefixes[spec["destination"]]]
        subprocess.run(command, check=True)
    verify_checkout(root)
    verify_historical_production(root, runtime)
    files = {name: file_digest(runtime / name) for name in
             ("dalvikvm.exe", "webapp.apk", "WebView2Loader.dll")}
    proof = {"scope": "DIAGNOSTIC_ONLY", "canonical_qualification": False,
             "consumer": consumer, "historical_source": SOURCE_CONTEXT,
             "source_run": source_run, "producer": receipts.job_snapshot(producer),
             "artifact": {key: artifact[key] for key in
                          ("id", "name", "digest", "size_in_bytes", "created_at")},
             "manifest_sha256": hashlib.sha256(committed).hexdigest(),
             "runtime_files_sha256": files}
    (root / "pr642-source-proof.json").write_text(
        json.dumps(proof, indent=2) + "\n", encoding="utf-8")
    print("DIAGNOSTIC_ONLY_VERIFIED " + json.dumps(proof, sort_keys=True), flush=True)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as stream:
            stream.write("### Diagnostic source only\n\n")
            stream.write(f"Historical CI run {SOURCE_RUN}, attempt {SOURCE_ATTEMPT} concluded "
                         f"**failure**. Its successful core-suppliers job {SOURCE_PRODUCER} "
                         f"supplied archive {SOURCE_ARTIFACT} with {SOURCE_DIGEST}. "
                         f"Source head {SOURCE_HEAD}; original checkout {SOURCE_CHECKOUT}. "
                         "This diagnostic consumer does not qualify CI or required gates.\n")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, ValueError, KeyError, OSError, subprocess.CalledProcessError) as error:
        print(f"DIAGNOSTIC_SOURCE_ERROR {error}", file=sys.stderr)
        sys.exit(1)

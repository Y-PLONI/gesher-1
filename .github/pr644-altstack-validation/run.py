"""Actual host and unchanged NDK signal contracts; every candidate attempt must pass."""
import ctypes
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

from validate import ROOT, identity, native, require, sha, write_json

ALTSTACK = ("contract", "deliver", "nested", "longjmp", "autodisarm", "load", "overflow", "refault")
FAULTS = ("maperr", "accerr", "null", "ill", "fpe", "trap", "fpregs", "resethand",
          "longjmp", "nodefer", "sigmask", "winmodule")


def guest_path(path):
    return re.sub(r"^[A-Za-z]:", "", str(path.resolve()).replace("\\", "/"))


def guarantee_proof(record, baseline):
    def rows(kind):
        prefix = "SIGNAL_STACK_GUARANTEE_" + kind + " "
        return [json.loads(line[len(prefix):]) for line in record["output"].splitlines()
                if line.startswith(prefix)]
    checks, observations, summaries = rows("CHECK"), rows("OBSERVATION"), rows("SUMMARY")
    require(len(summaries) == 1 and summaries[0]["checks"] == len(checks) == 225,
            "Incomplete measured native guarantee denominator")
    require(all(type(check.get("pass")) is bool for check in checks), "Non-boolean assertion result")
    failures = [check for check in checks if not check["pass"]]
    expected = [{"route": "bionic", "scenario": "default",
                 "check": "activation_reserves_native_dispatch_room", "pass": False}] if baseline else []
    require(failures == expected and summaries[0]["failures"] == len(expected) and
            record["returncode"] == (1 if baseline else 0) and not record["timed_out"],
            "Native guarantee result differs from the exact measured regression expectation")
    require(len(observations) == 4 and
            {(item["route"], item["scenario"]) for item in observations} ==
            {(route, scenario) for route in ("host", "bionic") for scenario in ("default", "larger")},
            "Native host/Bionic control observations incomplete")
    for item in observations:
        require(item["required"] == 32768 and item["after"] >= item["before"],
                "Changed guarantee requirement or lowered an existing guarantee")
        if baseline and (item["route"], item["scenario"]) == ("bionic", "default"):
            require(item["before"] < 32768 and item["after"] == item["before"],
                    "Original Bionic implementation did not show the specific missing reserve")
        else:
            require(item["after"] >= (65536 if item["scenario"] == "larger" else 32768),
                    "Actual native dispatch guarantee is insufficient")
    return {"summary": summaries[0], "observations": observations,
            "check_sequence": [(item["route"], item["scenario"], item["check"]) for item in checks]}


def main():
    require(os.name == "nt" and os.environ.get("CI") == "true", "Real Windows CI is required")
    candidate = native()
    prepared = json.loads((ROOT / "altstack-inputs/prepared.json").read_text())
    require(prepared["candidate"] == identity() and prepared["files"] == candidate["files"],
            "Prepared runtime does not match this fresh candidate")
    runtime = ROOT / "altstack-run"
    require({path.name: sha(path) for path in runtime.iterdir()} == prepared["execution_files"],
            "Execution files changed after supplier verification")
    for supplier in prepared["suppliers"]:
        for name, digest in supplier["selected_files"].items():
            require(sha(ROOT / "altstack-inputs" / supplier["name"] / name) == digest,
                    "A verified guest input changed")
    evidence = ROOT / "altstack-evidence"
    evidence.mkdir(exist_ok=False)
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith(("ANDROID_", "GESHER_", "LD_"))}
    for name in ("system", "data"):
        (evidence / "profile" / name).mkdir(parents=True)
        environment["ANDROID_ROOT" if name == "system" else "ANDROID_DATA"] = guest_path(evidence / "profile" / name)
    # Suppress Windows crash dialogs only; actual process exceptions/exit codes
    # are still measured and the negative fault cases retain their exact codes.
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)
    results = []

    def invoke(name, arguments):
        started = time.monotonic()
        timed_out = False
        try:
            process = subprocess.run([str(arg) for arg in arguments], cwd=runtime, env=environment,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     timeout=60, encoding="utf-8", errors="replace")
            output, code = process.stdout, process.returncode
        except subprocess.TimeoutExpired as error:
            timed_out = True
            output = error.stdout or ""
            if isinstance(output, bytes):
                output = output.decode("utf-8", errors="replace")
            code = None
        filename = f"{len(results):03d}-{name}.log"
        (evidence / filename).write_text(output, encoding="utf-8")
        return {"name": name, "arguments": [str(arg) for arg in arguments], "returncode": code,
                "timed_out": timed_out, "seconds": round(time.monotonic() - started, 4),
                "output": output, "log": filename, "log_sha256": sha(evidence / filename)}

    def finish(record, success, error=""):
        record["passed"] = success
        if error:
            record["error"] = error
        results.append(record)
        write_json(evidence / "cases.json", results)
        print(("PASS " if success else "FAIL ") + record["name"] +
              f" exit={record['returncode']} elapsed={record['seconds']}s" +
              (" " + error if error else ""), flush=True)
        if not success:
            print(record["output"], flush=True)

    proofs = {}
    for baseline in (True, False):
        name = "guarantee-baseline" if baseline else "guarantee-candidate"
        executable = (ROOT / "altstack-native/bionic_signal_stack_guarantee_baseline.exe" if baseline else
                      runtime / "bionic_signal_stack_guarantee_test.exe")
        record = invoke(name, [executable])
        try:
            proof = guarantee_proof(record, baseline)
            if not baseline:
                require(proof["check_sequence"] == proofs["baseline"]["check_sequence"],
                        "Candidate and original implementation did not run identical assertions")
            proofs["baseline" if baseline else "candidate"] = proof
            print("MEASURED_NATIVE_GUARANTEE " + json.dumps({"baseline": baseline,
                  "summary": proof["summary"], "observations": proof["observations"]}, sort_keys=True), flush=True)
            finish(record, True)
        except (RuntimeError, KeyError, TypeError, ValueError) as error:
            finish(record, False, str(error))

    def contract(name, arguments, required, expected_code=0):
        record = invoke(name, arguments)
        success = (not record["timed_out"] and record["returncode"] is not None and
                   (record["returncode"] & 0xffffffff) == expected_code and
                   all(marker in record["output"] for marker in required) and
                   not re.search(r"(?m)^FAIL\b", record["output"]))
        finish(record, success)

    executor = runtime / "gesher-exec.exe"
    guest = ROOT / "altstack-inputs/exec"
    for case in ALTSTACK:
        contract("host-altstack-" + case, [runtime / "altstack_contract_test.exe", case],
                 ["altstack contract: " + case, "altstack contract: 0 failures"])
    for abi in ("x86_64", "arm64-v8a"):
        for case in (ALTSTACK if abi == "x86_64" else ALTSTACK[:6]):
            contract("ndk-" + abi + "-altstack-" + case,
                     [executor, "--elf", guest_path(guest / ("altstack-" + abi)), "altstack", case],
                     ["altstack contract: " + case, "altstack contract: 0 failures"])
    for route in ("host", "ndk-x86_64"):
        command = ([runtime / "fault_contract_test.exe"] if route == "host" else
                   [executor, "--elf", guest_path(guest / "fault-x86_64"), "fault"])
        for case in FAULTS:
            contract(route + "-fault-" + case, [*command, case],
                     ["fault contract: " + case, "fault contract: 0 failures"])
        contract(route + "-fault-nested", [*command, "nested"], ["nested: in the handler"],
                 0xc0000005 if route == "host" else 139)
    # No retries: every one of these distinct processes must pass the original
    # untouched stack-overflow fixture, including its repeated recovery checks.
    for iteration in range(1, 21):
        contract(f"ndk-x86_64-overflow-repeat-{iteration:02d}",
                 [executor, "--elf", guest_path(guest / "altstack-x86_64"), "altstack", "overflow"],
                 ["altstack contract: overflow", "altstack contract: 0 failures"])
    require(len(results) == 70, "Incomplete planned process denominator")
    require({name: sha(runtime / name) for name in prepared["execution_files"]} == prepared["execution_files"],
            "Execution binaries changed during qualification")
    summary = {"candidate": identity(), "processes": len(results),
               "passed": sum(item["passed"] for item in results),
               "failed": [item["name"] for item in results if not item["passed"]],
               "guarantees": proofs, "fresh_candidate": candidate,
               "suppliers": prepared["suppliers"], "execution_files": prepared["execution_files"]}
    write_json(evidence / "summary.json", summary)
    print("ALTSTACK_QUALIFICATION " + json.dumps({key: summary[key] for key in
          ("candidate", "processes", "passed", "failed")}, sort_keys=True), flush=True)
    return 0 if not summary["failed"] else 1


if __name__ == "__main__":
    sys.exit(main())

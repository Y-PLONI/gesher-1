"""Build a measured old-source control and fresh production CMake targets."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess

from validate import ROOT, SIGNAL, FIXTURE, check_source, native, original_file, require, sha, write_json


def run(arguments, log):
    completed = subprocess.run(arguments, cwd=ROOT, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True)
    log.write_text(completed.stdout, encoding="utf-8")
    print(completed.stdout, end="", flush=True)
    require(completed.returncode == 0, "Native build failed: " + " ".join(arguments))
    return completed.stdout


def main():
    check_source()
    compiler = Path(os.environ["LLVM_MINGW"]).resolve()
    receipt = Path(os.environ["GESHER_PTHREAD_CANCEL_RECEIPT"]).resolve()
    require(sha(receipt) == os.environ["GESHER_PTHREAD_CANCEL_RECEIPT_SHA256"],
            "Wrong production compiler receipt")
    subprocess.run(["python3", "tools/toolchain/prepare_pthread_cancel.py", "verify", str(receipt)],
                   cwd=ROOT, check=True)
    evidence = ROOT / "altstack-build-evidence"
    evidence.mkdir(exist_ok=False)
    output = ROOT / "altstack-native"
    output.mkdir(exist_ok=False)
    run(["cmake", "-S", ".", "-B", "out", "-DGESHER_WEB3_QUERY_TESTS=OFF",
         "-DGESHER_CAPTURE_TEST_SOURCES=OFF", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
         "-DLLVM_MINGW=" + str(compiler)], evidence / "configure.log")
    commands = json.loads((ROOT / "out/compile_commands.json").read_text())
    signal_commands = [item for item in commands if Path(item["file"]).resolve() == ROOT / SIGNAL]
    require(len(signal_commands) == 1, "Ambiguous production signal object")
    entry = signal_commands[0]
    arguments = entry.get("arguments") or shlex.split(entry["command"])
    object_name = entry.get("output") or arguments[arguments.index("-o") + 1]
    object_path = (Path(entry["directory"]) / object_name).resolve()
    require(object_path.is_relative_to(ROOT / "out"), "Signal object outside configured build")
    require(str(compiler / "bin/x86_64-w64-mingw32-clang++") in arguments,
            "Signal object does not use the verified production compiler")
    baseline = original_file(SIGNAL)
    source = ROOT / SIGNAL
    candidate = source.read_bytes()
    require(candidate != baseline, "No signal implementation change")
    baseline_log = ""
    try:
        source.write_bytes(baseline)
        object_path.unlink(missing_ok=True)
        baseline_log = run(["cmake", "--build", "out", "--target",
                            "bionic_signal_stack_guarantee_test", "--parallel", "4"],
                           evidence / "baseline-build.log")
        require(object_path.is_file() and "signal_bionic.cc.obj" in baseline_log,
                "Original production signal object was not rebuilt")
        shutil.copyfile(ROOT / "out/bionic_signal_stack_guarantee_test.exe",
                        output / "bionic_signal_stack_guarantee_baseline.exe")
    finally:
        source.write_bytes(candidate)
    require(source.read_bytes() == candidate, "Candidate source was not restored")
    object_path.unlink(missing_ok=True)
    targets = ("gesher-exec", "altstack_contract_test", "fault_contract_test",
               "bionic_signal_stack_guarantee_test")
    candidate_log = run(["cmake", "--build", "out", "--target", *targets, "--parallel", "4"],
                        evidence / "candidate-build.log")
    require(object_path.is_file() and "signal_bionic.cc.obj" in candidate_log,
            "Candidate production signal object was not rebuilt")
    for target in targets:
        shutil.copyfile(ROOT / "out" / (target + ".exe"), output / (target + ".exe"))
    shutil.copyfile(receipt, output / "compiler-receipt.json")
    shutil.copyfile(ROOT / "out/compile_commands.json", output / "compile_commands.json")
    write_json(output / "build.json", {
        "original_signal_sha256": hashlib.sha256(baseline).hexdigest(),
        "candidate_signal_sha256": sha(source), "fixture_sha256": sha(ROOT / FIXTURE),
        "compiler_receipt_sha256": sha(receipt), "compiler_root": str(compiler),
        "signal_compile_command": entry, "baseline_recompiled": True, "candidate_recompiled": True,
        "baseline_build_log_sha256": sha(evidence / "baseline-build.log"),
        "candidate_build_log_sha256": sha(evidence / "candidate-build.log"),
        "targets": list(targets), "baseline_target": "bionic_signal_stack_guarantee_test",
    })
    native(record=True)


if __name__ == "__main__":
    main()

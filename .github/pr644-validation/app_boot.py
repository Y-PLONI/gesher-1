"""Rebuild and authenticate only the app extension of the pinned boot image.

The canonical compiler body, flags, timeout, exit checks and stack diagnostics
remain intact. Its two calls that would rebuild unchanged primary/framework
images are omitted; those exact old images are authenticated instead. No old
app boot component may remain when the fresh compilation begins.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil

from rebuild_app import digest_json, identity, manifest, tracked_app_inputs, write_json
from reuse import CONFIG, ROOT, check_source, git, require, sha

WORK = ROOT / "out-fast-app-boot"
BOOT = ROOT / "candidate-boot"
OUTPUT = ROOT / "fast-app-boot"
EXTENSIONS = tuple("boot-gesher-app." + extension for extension in ("art", "oat", "vdex"))
OMITTED_CALLS = ("Compile 0 3 '' $Filter\n", 'Compile 3 1 "$image/boot.art" $ExtensionFilter\n')
APP_CALL = 'Compile 4 1 "$image/boot.art:$image/boot-framework.art" $(if ($AppFilter) { $AppFilter } else { $ExtensionFilter })\n'
COPY_LOGS = """New-Item -ItemType Directory -Force (Join-Path $outDir 'logs') | Out-Null
Copy-Item -LiteralPath (Join-Path $root 'dex2oat-4.log'), (Join-Path $root 'dex2oat-4.log.out') -Destination (Join-Path $outDir 'logs')
"""


def verify_identity(record):
    expected = identity()
    require(all(str(record.get(key)) == str(expected[key]) for key in ("repository", "source", "run")),
            "Candidate artifact belongs to another source, repository or run")
    require(0 < int(record["attempt"]) <= int(expected["attempt"]), "Invalid producing attempt")


def verify_app(directory):
    record = json.loads((directory / "app-candidate.json").read_text(encoding="utf-8"))
    verify_identity(record)
    require(record["kind"] == "fresh-app-build" and record["build_script"] == "app/build.sh" and
            record["build_script_sha256"] == sha(ROOT / "app/build.sh"), "Different app build recipe")
    require(record["source_inputs"] == tracked_app_inputs(), "Different candidate app source inputs")
    require(record["original_supplier_source"] == CONFIG["checkout_sha"] and
            record["original_supplier_run"] == CONFIG["run_id"], "Different reused framework source/run")
    expected = [item for item in CONFIG["artifacts"] + CONFIG["app_artifacts"]
                if item["name"] in {"framework", "framework-classes", "framework-logs"}]
    require(record["reused_inputs"] == expected, "Different original compile inputs")
    require(sha(directory / "gesher-app.jar") == record["app_sha256"] and
            sha(directory / "gesher-app-classes.jar") == record["app_classes_sha256"] and
            sha(directory / "aosp-java-sources.json") == record["aosp"]["java_source_manifest_sha256"],
            "Candidate app artifact bytes changed")
    require(record["unchanged_compatibility_rows"] == 184, "Missing unchanged compatibility proof")
    return record


def derive_compiler():
    original = (ROOT / "tools/boot-image/compile.ps1").read_text(encoding="utf-8")
    derived = original
    for line in OMITTED_CALLS:
        require(derived.count(line) == 1, "Canonical unchanged-image compiler call changed")
        derived = derived.replace(line, "", 1)
    require(derived.count(APP_CALL) == 1, "Canonical app extension compiler call changed")
    cleanup = "Remove-Item -Recurse -Force $root\n"
    require(derived.count(cleanup) == 1, "Canonical compiler cleanup changed")
    # Preserve complete successful logs before canonical cleanup removes root.
    # On failure canonical throw leaves root (and its diagnostics) untouched.
    return derived.replace(cleanup, COPY_LOGS + cleanup, 1)


def prepare():
    check_source()
    app_dir = ROOT / "fast-app"
    app = verify_app(app_dir)
    previous_app = ROOT / "dist/gesher-app.jar"
    require(sha(previous_app) == app["previous_app_sha256"], "Different original app JAR")
    WORK.mkdir(exist_ok=False)
    BOOT.mkdir(exist_ok=False)
    shutil.copytree(ROOT / "fast-inputs/boot_image/framework", BOOT / "framework")
    images = BOOT / "framework/x86_64"
    require({path.name for path in images.glob("boot-gesher-app.*")} == set(EXTENSIONS),
            "Expected exactly the original app art/oat/vdex triplet")
    previous_extensions = {name: sha(images / name) for name in EXTENSIONS}
    for name in EXTENSIONS:
        (images / name).unlink()
    require(not list(images.glob("boot-gesher-app.*")), "Stale app boot image survived preparation")
    retained = manifest(BOOT / "framework")
    expected = {f"x86_64/{stem}.{extension}" for stem in
                ("boot", "boot-core-libart", "boot-core-icu4j", "boot-framework")
                for extension in ("art", "oat", "vdex")}
    require(set(retained) == expected, "Unexpected unchanged boot image layout")
    runtime = manifest(ROOT / "dist")
    del runtime["gesher-app.jar"]
    shutil.copy2(app_dir / "gesher-app.jar", previous_app)
    shadow = WORK / "tools/boot-image"
    shadow.mkdir(parents=True)
    script = shadow / "compile.ps1"
    script.write_text(derive_compiler(), encoding="utf-8", newline="\n")
    shutil.copy2(ROOT / "tools/symbolize.py", WORK / "tools/symbolize.py")
    reuse = json.loads((ROOT / "fast-inputs/reuse-receipt.json").read_text())
    record = {**identity(), "kind": "app-boot-inputs", "original_supplier_source": CONFIG["checkout_sha"],
              "original_supplier_run": CONFIG["run_id"], "reused_inputs": reuse["artifacts"],
              "app_candidate_sha256": sha(app_dir / "app-candidate.json"), "app_sha256": app["app_sha256"],
              "previous_app_sha256": app["previous_app_sha256"], "previous_extensions": previous_extensions,
              "retained_boot_images": retained, "unchanged_runtime": runtime,
              "canonical_script_sha256": sha(ROOT / "tools/boot-image/compile.ps1"),
              "derived_script_sha256": sha(script), "omitted_unchanged_calls": list(OMITTED_CALLS),
              "app_call": APP_CALL, "compiler_filter": "speed", "image_format": "lz4", "timeout_minutes": 15,
              "dex2oat_sha256": sha(ROOT / "dist/dex2oat.exe"), "dex2oat_map_sha256": sha(ROOT / "dist/dex2oat.map")}
    write_json(WORK / "boot-inputs.json", record)
    print("APP_BOOT_INPUTS " + json.dumps({"source": record["source"], "run": record["run"],
          "app_sha256": app["app_sha256"], "retained_images": len(retained), "old_app_images_removed": 3}), flush=True)


def verify_inputs(record):
    verify_identity(record)
    require(record["original_supplier_source"] == CONFIG["checkout_sha"] and
            record["original_supplier_run"] == CONFIG["run_id"], "Different original boot supplier")
    expected = [item for item in CONFIG["artifacts"] if item["name"] in {"windows-x64", "framework", "boot-image"}]
    require(record["reused_inputs"] == expected, "Different boot compiler or retained images")
    require(record["canonical_script_sha256"] == sha(ROOT / "tools/boot-image/compile.ps1") and
            record["omitted_unchanged_calls"] == list(OMITTED_CALLS) and record["app_call"] == APP_CALL and
            record["compiler_filter"] == "speed" and record["image_format"] == "lz4" and
            record["timeout_minutes"] == 15, "Different app-only production compiler recipe")
    require(record["derived_script_sha256"] == hashlib.sha256(derive_compiler().encode()).hexdigest(),
            "Derived app compiler body differs")


def finish():
    check_source()
    record = json.loads((WORK / "boot-inputs.json").read_text())
    verify_inputs(record)
    app = verify_app(ROOT / "fast-app")
    require(sha(ROOT / "fast-app/app-candidate.json") == record["app_candidate_sha256"] and
            sha(ROOT / "dist/gesher-app.jar") == record["app_sha256"] == app["app_sha256"],
            "Compiled app differs from its authenticated input")
    runtime = manifest(ROOT / "dist")
    del runtime["gesher-app.jar"]
    require(runtime == record["unchanged_runtime"], "Boot compilation changed a reused runtime input")
    images = BOOT / "framework/x86_64"
    new_paths = {"x86_64/" + name for name in EXTENSIONS}
    all_images = manifest(BOOT / "framework")
    require(set(all_images) == set(record["retained_boot_images"]) | new_paths,
            "Missing fresh app triplet or unexpected boot output")
    require({name: digest for name, digest in all_images.items() if name not in new_paths}
            == record["retained_boot_images"], "Boot compilation changed primary/framework images")
    require(all((images / name).stat().st_size > 0 for name in EXTENSIONS), "Empty app boot output")
    shutil.copytree(ROOT / "fast-app", OUTPUT)
    (OUTPUT / "framework/x86_64").mkdir(parents=True)
    for name in EXTENSIONS:
        shutil.copy2(images / name, OUTPUT / "framework/x86_64" / name)
    record.update(kind="fresh-app-boot-extension", boot_outputs={name: sha(images / name) for name in EXTENSIONS},
                  retained_inputs_unchanged=True)
    write_json(OUTPUT / "app-boot-candidate.json", record)
    print("FRESH_APP_BOOT " + json.dumps({"source": record["source"], "run": record["run"],
          "app_sha256": record["app_sha256"], "boot_outputs": record["boot_outputs"],
          "retained_inputs_unchanged": True}), flush=True)


def substitute():
    check_source()
    app = verify_app(OUTPUT)
    record = json.loads((OUTPUT / "app-boot-candidate.json").read_text())
    verify_inputs(record)
    require(record["kind"] == "fresh-app-boot-extension" and record["retained_inputs_unchanged"] is True,
            "Missing successful fresh extension proof")
    require(record["app_candidate_sha256"] == sha(OUTPUT / "app-candidate.json") and
            record["app_sha256"] == app["app_sha256"], "App and boot extension are from different builds")
    require(set(record["boot_outputs"]) == set(EXTENSIONS), "Incomplete fresh extension receipt")
    dist = ROOT / "dist"
    require(sha(dist / "gesher-app.jar") == record["previous_app_sha256"] == app["previous_app_sha256"],
            "Installed supplier app differs from the compile baseline")
    for name, digest in record["unchanged_runtime"].items():
        require(sha(dist / name) == digest, "Reused runtime input changed before app substitution: " + name)
    for name, digest in record["retained_boot_images"].items():
        require(sha(dist / "framework" / name) == digest, "Primary/framework image changed: " + name)
    for name in EXTENSIONS:
        require(sha(dist / "framework/x86_64" / name) == record["previous_extensions"][name],
                "Original app boot input differs: " + name)
        require(sha(OUTPUT / "framework/x86_64" / name) == record["boot_outputs"][name],
                "Fresh app boot output differs: " + name)
    before = manifest(dist)
    replacements = {"gesher-app.jar": app["app_sha256"], **{
        "framework/x86_64/" + name: digest for name, digest in record["boot_outputs"].items()}}
    for name in replacements:
        (dist / name).unlink()
        shutil.copy2(OUTPUT / name, dist / name)
    after = manifest(dist)
    require(after == {**before, **replacements}, "App substitution changed an unrelated runtime file")
    (ROOT / "out").mkdir(exist_ok=True)
    result = {**identity(), "original_source": CONFIG["checkout_sha"], "original_run": CONFIG["run_id"],
              "previous": {name: before[name] for name in replacements}, "fresh": replacements,
              "unchanged_runtime_digest": digest_json(record["unchanged_runtime"]),
              "unchanged_boot_images": record["retained_boot_images"],
              "app_candidate_sha256": sha(OUTPUT / "app-candidate.json"),
              "app_boot_candidate_sha256": sha(OUTPUT / "app-boot-candidate.json")}
    write_json(ROOT / "out/app-replacements.json", result)
    print("VERIFIED_FRESH_APP_AND_BOOT " + json.dumps(result, sort_keys=True), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("prepare", "finish", "substitute"))
    globals()[parser.parse_args().operation]()

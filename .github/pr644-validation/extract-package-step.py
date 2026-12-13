#!/usr/bin/env python3
"""Extract exact package-job scripts for this diagnostic validation branch."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re


INSTALLED_STEP = "Install, run Hello, uninstall"
UNINSTALL_LINE = (
    'Start-Process "$app\\unins000.exe" -ArgumentList '
    "'/VERYSILENT', '/SUPPRESSMSGBOXES' -Wait\n"
)
EVIDENCE_LINE = "Save-Pr644ValidationEvidence -Phase 'before-uninstall'\n"


def extract_step(workflow: str, name: str) -> str:
    # The checked-in workflow uses literal blocks. Refuse structural changes
    # instead of maintaining a second copy or adding a YAML runner dependency.
    lines = workflow.splitlines(keepends=True)
    jobs = [index for index, line in enumerate(lines) if line == "  package:\n"]
    if len(jobs) != 1:
        raise ValueError("Expected exactly one package job")
    job_start = jobs[0]
    job_end = next(
        (index for index in range(job_start + 1, len(lines))
         if re.fullmatch(r"  [A-Za-z_][A-Za-z0-9_-]*:\n", lines[index])),
        len(lines),
    )
    matches = [
        index for index in range(job_start, job_end)
        if lines[index] == f"      - name: {name}\n"
    ]
    if len(matches) != 1:
        raise ValueError(f"Expected exactly one package step named {name!r}")
    start = matches[0]
    end = next(
        (index for index in range(start + 1, job_end)
         if lines[index].startswith("      - ")),
        job_end,
    )
    blocks = [
        index for index in range(start + 1, end)
        if lines[index] == "        run: |\n"
    ]
    if len(blocks) != 1:
        raise ValueError(f"Expected one literal run block in {name!r}")
    body = []
    for line in lines[blocks[0] + 1:end]:
        if not line.strip():
            body.append("\n")
        elif line.startswith("          "):
            body.append(line[10:])
        else:
            # Lower indentation ends the YAML literal, including comments
            # between the last step and the following job.
            break
    script = "".join(body).rstrip("\n") + "\n"
    if not script.strip() or "${{" in script:
        raise ValueError(f"Empty script or unresolved Actions expression in {name!r}")
    return script


def sha256(value: bytes) -> str:
    return hashlib.sha256(value).hexdigest()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--step", action="append", required=True)
    parser.add_argument("--output-directory", type=Path, required=True)
    parser.add_argument("--before-uninstall-evidence", action="store_true")
    args = parser.parse_args()
    if args.before_uninstall_evidence and INSTALLED_STEP not in args.step:
        parser.error("The evidence callback requires the complete installed step")
    repository = Path(__file__).resolve().parents[2]
    source = repository / ".github/workflows/ci.yml"
    workflow_bytes = source.read_bytes()
    workflow = workflow_bytes.decode("utf-8").replace("\r\n", "\n")
    outputs = []
    names = set()
    for name in args.step:
        stem = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
        if not stem or stem in names:
            raise ValueError("Duplicate or invalid extracted script name")
        names.add(stem)
        original = extract_step(workflow, name)
        executed = original
        callback = args.before_uninstall_evidence and name == INSTALLED_STEP
        if callback:
            if original.splitlines(keepends=True).count(UNINSTALL_LINE) != 1:
                raise ValueError("Expected exactly one ordinary installed uninstaller call")
            if EVIDENCE_LINE in original:
                raise ValueError("The source step already contains the diagnostic callback")
            executed = original.replace(UNINSTALL_LINE, EVIDENCE_LINE + UNINSTALL_LINE, 1)
            if executed.replace(EVIDENCE_LINE, "", 1) != original:
                raise ValueError("Diagnostic callback changed the original package script")
        original_bytes = original.encode("utf-8")
        executed_bytes = executed.encode("utf-8")
        receipt = {
            "schema_version": 1,
            "workflow": ".github/workflows/ci.yml",
            "workflow_sha256": sha256(workflow_bytes),
            "job": "package",
            "step": name,
            "original_lines": len(original.splitlines()),
            "original_sha256": sha256(original_bytes),
            "executed_sha256": sha256(executed_bytes),
            "only_change": EVIDENCE_LINE.rstrip("\n") if callback else None,
            "scope": "Diagnostic reuse of the exact package script; no assertion or timeout changes.",
        }
        outputs.append((stem, original_bytes, executed_bytes, receipt))
    args.output_directory.mkdir(parents=True, exist_ok=True)
    for stem, original, executed, receipt in outputs:
        (args.output_directory / f"{stem}.original.ps1").write_bytes(original)
        (args.output_directory / f"{stem}.ps1").write_bytes(executed)
        (args.output_directory / f"{stem}.json").write_text(
            json.dumps(receipt, indent=2) + "\n", encoding="utf-8"
        )
        print(f"Extracted package / {receipt['step']}: {receipt['original_lines']} original lines")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Ensure unavailable self-hosted FEX runners cannot strand new Actions runs."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent
GATE = "if: ${{ vars.FEX_SELF_HOSTED_RUNNERS == 'true' }}"
SELF_HOSTED_JOBS = {
    ".github/workflows/ccpp.yml": "build_plus_test",
    ".github/workflows/pr-code-format.yml": "code_formatter",
    ".github/workflows/glibc_fault.yml": "glibc_fault_test",
    ".github/workflows/hostrunner.yml": "hostrunner_tests",
    ".github/workflows/instcountci.yml": "instcountci_tests",
    ".github/workflows/mingw_build.yml": "mingw_build",
    ".github/workflows/steamrt4.yml": "steamrt4_build",
    ".github/workflows/vixl_simulator.yml": "vixl_simulator",
    ".github/workflows/wine_dll_artifacts.yml": "wine_dll_artifacts",
}


def job_block(path: str, job: str) -> str:
    source = (ROOT / path).read_text(encoding="utf-8")
    lines = source.splitlines()
    try:
        start = lines.index(f"  {job}:")
    except ValueError as error:
        raise SystemExit(f"{path}: missing job {job}") from error
    end = len(lines)
    for index in range(start + 1, len(lines)):
        line = lines[index]
        if line.startswith("  ") and not line.startswith("    ") and line.endswith(":"):
            end = index
            break
    return "\n".join(lines[start:end])


for workflow, job in SELF_HOSTED_JOBS.items():
    block = job_block(workflow, job)
    if "vars.FEX_SELF_HOSTED_RUNNERS == 'true'" not in block:
        raise SystemExit(f"{workflow}: job {job} is missing the FEX_SELF_HOSTED_RUNNERS gate")
    if "self-hosted" not in block or not re.search(r"(?m)^    runs-on:", block):
        raise SystemExit(f"{workflow}: job {job} no longer targets a self-hosted runner")

ccpp = (ROOT / ".github/workflows/ccpp.yml").read_text(encoding="utf-8")
try:
    artifact_block = job_block(".github/workflows/ccpp.yml", "vexrock_armv8_0_artifact")
except SystemExit:
    raise
if "runs-on: ubuntu-24.04-arm" not in artifact_block:
    raise SystemExit("The VexRock artifact job must remain on GitHub-hosted ARM64.")
if GATE in artifact_block:
    raise SystemExit("The GitHub-hosted VexRock artifact job must remain enabled.")

print("PASS: all self-hosted FEX jobs are gated; the hosted VexRock ARM64 artifact job remains enabled.")

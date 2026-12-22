#!/usr/bin/env python3
"""Ensure unavailable self-hosted FEX runners cannot strand new Actions runs.

Fork-local (HelaFaye/FEX) hybrid runner policy:
- Hybrid jobs pick their runner from a matrix include list. Self-hosted labels
  appear only in the branch taken when the repository variable
  FEX_SELF_HOSTED_RUNNERS is 'true', or (build_plus_test only) on a manual run
  with the orangepi input. The default branch uses GitHub-hosted runners only.
- code_formatter and hostrunner_tests keep a job-level gate.
- The GitHub-hosted VexRock artifact job stays enabled.
"""
from pathlib import Path
import json
import re

ROOT = Path(__file__).resolve().parent.parent
VAR = "vars.FEX_SELF_HOSTED_RUNNERS == 'true'"
HOSTED = {"ubuntu-24.04", "ubuntu-24.04-arm"}
HYBRID_JOBS = {
    ".github/workflows/ccpp.yml": "build_plus_test",
    ".github/workflows/glibc_fault.yml": "glibc_fault_test",
    ".github/workflows/instcountci.yml": "instcountci_tests",
    ".github/workflows/mingw_build.yml": "mingw_build",
    ".github/workflows/steamrt4.yml": "steamrt4_build",
    ".github/workflows/vixl_simulator.yml": "vixl_simulator",
    ".github/workflows/wine_dll_artifacts.yml": "wine_dll_artifacts",
}
GATED_JOBS = {
    ".github/workflows/pr-code-format.yml": "code_formatter",
    # Native x86 host tests: results depend on the physical CPU, so never on
    # GitHub-hosted VMs.
    ".github/workflows/hostrunner.yml": "hostrunner_tests",
}
# The only non-default, non-variable branch allowed: a manual Orange Pi run.
ORANGEPI = [{"label": "ARMv8.2", "runner": ["self-hosted", "ARMv8.2", "orangepi"]}]


def fail(message):
    raise SystemExit(f"FAIL: {message}")


def job_block(path, job):
    lines = (ROOT / path).read_text(encoding="utf-8").splitlines()
    try:
        start = lines.index(f"  {job}:")
    except ValueError:
        fail(f"{path}: missing job {job}")
    end = len(lines)
    for index in range(start + 1, len(lines)):
        line = lines[index]
        if line.startswith("  ") and not line.startswith("    ") and line.endswith(":"):
            end = index
            break
    return "\n".join(lines[start:end])


def check_hybrid(path, job):
    block = job_block(path, job)
    if not re.search(r"(?m)^    runs-on: \$\{\{ matrix\.runner \}\}$", block):
        fail(f"{path}: {job} must use runs-on: ${{{{ matrix.runner }}}}")
    if re.search(r"(?m)^    if: .*" + re.escape(VAR), block):
        fail(f"{path}: {job} is hybrid; a job-level self-hosted gate would skip its hosted runs")
    match = re.search(r"(?m)^        include: \$\{\{ fromJSON\((.*)\) \}\}$", block)
    if not match:
        fail(f"{path}: {job} must select its matrix with include: ${{{{ fromJSON(...) }}}}")
    expr = match.group(1)
    if not expr.startswith(VAR + " && '"):
        fail(f"{path}: {job}: the self-hosted branch must be selected by {VAR}")
    branches = [json.loads(s) for s in re.findall(r"'(\[.*?\])'", expr)]
    if len(branches) < 2:
        fail(f"{path}: {job}: expected a self-hosted and a hosted matrix")
    self_hosted, default, extra = branches[0], branches[-1], branches[1:-1]
    for entry in self_hosted:
        if not isinstance(entry["runner"], list) or entry["runner"][0] != "self-hosted":
            fail(f"{path}: {job}: variable branch entry {entry} is not self-hosted")
    for entry in default:
        if not isinstance(entry["runner"], str) or entry["runner"] not in HOSTED:
            fail(f"{path}: {job}: default entry {entry} is not a GitHub-hosted runner")
    if extra:
        if job != "build_plus_test" or extra != [ORANGEPI] or "inputs.orangepi && '" not in expr:
            fail(f"{path}: {job}: unexpected extra runner branch {extra}")
    if "matrix.arch" in block:
        fail(f"{path}: {job} still refers to matrix.arch")


for workflow, job in HYBRID_JOBS.items():
    check_hybrid(workflow, job)

for workflow, job in GATED_JOBS.items():
    block = job_block(workflow, job)
    if not re.search(r"(?m)^    if: .*" + re.escape(VAR), block):
        fail(f"{workflow}: job {job} is missing the FEX_SELF_HOSTED_RUNNERS gate")
    if "ubuntu-" in block:
        fail(f"{workflow}: job {job} must not run on a GitHub-hosted runner")

# The Orange Pi branch must be reachable only from a manual run.
ccpp = (ROOT / ".github/workflows/ccpp.yml").read_text(encoding="utf-8")
if "orangepi" in ccpp and "workflow_dispatch:" not in ccpp:
    fail("ccpp.yml: the orangepi input requires a workflow_dispatch trigger")

artifact_block = job_block(".github/workflows/ccpp.yml", "vexrock_armv8_0_artifact")
if "runs-on: ubuntu-24.04-arm" not in artifact_block:
    fail("The VexRock artifact job must remain on GitHub-hosted ARM64.")
if VAR in artifact_block:
    fail("The GitHub-hosted VexRock artifact job must remain enabled.")

print("PASS: self-hosted labels only behind FEX_SELF_HOSTED_RUNNERS (or a manual orangepi run); "
      "default runs use GitHub-hosted runners; the VexRock ARM64 artifact job remains enabled.")

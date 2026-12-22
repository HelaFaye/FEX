# Fork-local agent instructions

This repository is the `HelaFaye/FEX` fork. These instructions govern development maintained in this fork only; they do not change or override the policies of the upstream `FEX-Emu/FEX` project.

AI/ML/LLM tools may be used to research, design, generate, edit, test, and review code and documentation intended to remain in this fork.

**Upstream boundary:** Do not submit AI-generated code, patches, or derived contributions from this fork to `FEX-Emu/FEX`, whether as a pull request, patch, commit, or other contribution. Keep this fork's AI-assisted work fork-local. Any independent contribution to upstream must be evaluated separately against the upstream project's then-current contribution rules.

Continue to preserve upstream copyright and license notices, maintain provenance for imported changes, and validate changes with relevant builds and tests. Do not imply that fork-local permission grants permission to contribute to upstream.

## Self-hosted CI runner policy

This fork has no always-on self-hosted runners. Workflows use a hybrid runner policy:
- Jobs that upstream runs on `self-hosted` labels pick their runner from a matrix `include` list (`runs-on: ${{ matrix.runner }}`). The default list uses GitHub-hosted `ubuntu-24.04` / `ubuntu-24.04-arm`; the upstream self-hosted labels are used only when the repository variable `FEX_SELF_HOSTED_RUNNERS` is `'true'`. Do not add a job-level `FEX_SELF_HOSTED_RUNNERS` gate to such a job, because it would skip the hosted runs.
- On GitHub-hosted runners, `.github/workflows/setup-env` installs dependencies (`Scripts/CI_HostedDeps.sh`). Where the upstream RootFS NFS share is absent, it downloads the pinned, xxh3-verified RootFS (`Scripts/CI_HostedRootFS.py`). MinGW jobs install a pinned, SHA-256-verified llvm-mingw (`Scripts/CI_HostedLLVMMingw.sh`). Update a pin only together with its hash.
- `ccpp.yml` has a manual run (`workflow_dispatch`) whose `orangepi` input sends `build_plus_test` to a self-hosted Orange Pi 5 Plus runner registered with labels `self-hosted, ARMv8.2, orangepi`. Never route pull-request events to it. Provision that runner with the packages in `Scripts/CI_HostedDeps.sh` (or the distribution's equivalents) first.
- `hostrunner_tests` in `hostrunner.yml` stays self-hosted only behind a job-level gate: it runs x86 code natively and compares it with results from upstream's physical x86-64 machine, and GitHub-hosted VMs vary in CPU model and hypervisor. Run it on a local x86-64 host instead: configure with `-DENABLE_X86_HOST_DEBUG=True -DBUILD_FEX_LINUX_TESTS=True`, build, then run the `asm_tests` and `fex_linux_tests_host` targets.
- `code_formatter` in `pr-code-format.yml` keeps its job-level gate. Keep the GitHub-hosted `vexrock_armv8_0_artifact` job enabled; it produces VexRock's ARMv8.0 runtime artifact.
- Run `python3 Scripts/CheckSelfHostedWorkflowGates.py` when changing any workflow's runner type, job ID, matrix or self-hosted condition. CI runs it too.

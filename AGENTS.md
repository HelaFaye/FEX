# Fork-local agent instructions

This repository is the `HelaFaye/FEX` fork. These instructions govern development maintained in this fork only; they do not change or override the policies of the upstream `FEX-Emu/FEX` project.

AI/ML/LLM tools may be used to research, design, generate, edit, test, and review code and documentation intended to remain in this fork.

**Upstream boundary:** Do not submit AI-generated code, patches, or derived contributions from this fork to `FEX-Emu/FEX`, whether as a pull request, patch, commit, or other contribution. Keep this fork's AI-assisted work fork-local. Any independent contribution to upstream must be evaluated separately against the upstream project's then-current contribution rules.

Continue to preserve upstream copyright and license notices, maintain provenance for imported changes, and validate changes with relevant builds and tests. Do not imply that fork-local permission grants permission to contribute to upstream.

## Self-hosted CI runner policy

- Every job that targets a `self-hosted` runner must have a job-level condition requiring `vars.FEX_SELF_HOSTED_RUNNERS == 'true'` (combine it with any existing repository/branch guards). This prevents normal push/PR workflows from queueing indefinitely when this fork has no matching self-hosted runner registered.
- The `build_plus_test` job in `.github/workflows/ccpp.yml` already follows this rule. Keep the GitHub-hosted `vexrock_armv8_0_artifact` job enabled; it is the supported CI path that produces VexRock's ARMv8.0 runtime artifact.
- Run `python3 Scripts/CheckSelfHostedWorkflowGates.py` when changing any workflow's runner type, job ID, or self-hosted runner condition.

# Workflows

A workflow that runs in this repository is the file on the trusted branch. A
fork's copy must not replace that file, and a movable action tag must not
replace a step.

Read the [workflow trust skill](../.agents/skills/neverd-workflow-trust/SKILL.md)
before editing these files. Keep its checks in
`scripts/tests/test_ci_configuration.py` passing. Do not loosen those checks
to accept a fork-controlled trigger or a movable `uses:` ref.

Keep [policies 38277 and 38390](ci-policy.md#pull-request-trust-boundary)
together. Only [the Harness dispatcher](workflows/harness-handoff-pr.yml)
may use `pull_request_target`. It must never check out code, execute PR
content, write caches or dispatch a fork. Do not widen the exception to
clear a policy denial on another workflow.

# CI scheduling

NeverD and NeverC share the NeverSight organization runner pool. Standard
GitHub-hosted runner minutes are free for these public repositories, but the
Free plan has a shared limit of 20 concurrent jobs, including at most five
macOS jobs. Workflow cancellation does not limit the jobs inside a matrix.

## Builds and auxiliary validation

- Main CI keeps the newest run of each workflow/PR or workflow/ref. Linux,
  Windows, and macOS coverage remains enabled.
- Full [CI](workflows/ci.yml) runs the pinned Unicorn x86 tests on native
  macOS arm64 in Release mode. It checks uncounted returns, exit reuse and
  nested callbacks with JIT write protection enabled. To run just these
  regressions without cancelling full CI on the same branch, use
  `gh workflow run ci.yml --ref BRANCH -f macos_unicorn_only=true`.
- Markdown-only pushes and pull requests skip full CI and mobile builds.
  For documentation changes, run [LLVM Style](workflows/llvm-style.yml)
  manually on the PR branch to check translations and documentation.
- The mobile host matrix runs one job at a time; the desktop GUI and Python SDK
  matrices run at most two jobs at a time. Every existing matrix entry remains
  enabled. Source changes still exercise the full mobile regression matrix.
- The default [Desktop GUI](workflows/gui.yml) matrix uses a test engine
  but builds the workbench updater against real LLVM libraries. It builds
  `LLVMSupport` and `LLVMTargetParser` from the pinned submodule and sets
  `LLVM_DIR` to that build tree. This does not replace [real-engine
  handoff](#harness-handoff) qualification.
- EVM Upstream Audit checks for upstream drift on manual dispatch.
- Lift, source-patch, allocator, and standalone Web resource/Windows
  qualifications also keep the newest run per PR or branch. The manual Swift
  toolchain acquisition keeps the newest request per ref.
- Reusable Web resource/Windows qualifications include the caller's workflow
  name in their concurrency groups. Push/PR checks supersede earlier checks
  from the same caller and PR/ref; other events use the run ID so independent
  manual and publication runs cannot cancel or displace each other. Their group
  prefixes differ from the caller's to avoid cancelling the parent workflow.
- Windows Web product publication remains serialized per release tag without
  interrupting an active publication. Python SDK release events retain their
  non-cancelling policy. Other manual diagnostics and release-only reusable
  workflows keep their existing policies.

## Pull request trust boundary

Only [the Harness dispatcher](workflows/harness-handoff-pr.yml) may use
`pull_request_target` in NeverSight/NeverD. GitHub takes the workflow from
the default branch (`dev`), **not** the PR. That does not make PR content
trusted. [Running it in the dispatcher](https://docs.github.com/en/actions/reference/security/securely-using-pull_request_target)
could expose the job's write token.

### Keep both repository policies active

These are GitHub Actions settings, not YAML. Each rule restricts which
events can run a workflow file; neither selects changed files in a PR.

| Actions policy | Workflow files | Allowed events |
| --- | --- | --- |
| [38277](https://github.com/NeverSight/NeverD/settings/actions/rules/38277) | Only `.github/workflows/harness-handoff-pr.yml` | Only `pull_request_target` |
| [38390](https://github.com/NeverSight/NeverD/settings/actions/rules/38390) | All files except that exact path | The other 35 event types, excluding `pull_request_target` |

The exception alone did not keep other workflows blocked. Activate and
verify the guard (38390) **before** enabling the exception (38277). Keep
both active. Get explicit approval before changing either policy or
moving the dispatcher. Review the guard's
allowlist when GitHub adds [event types](https://docs.github.com/en/rest/actions/policies#create-a-repository-actions-policy).
An allowed event is not permission to use a fork-controlled definition:
the [workflow trust rules](../.agents/skills/neverd-workflow-trust/SKILL.md#triggers)
still prohibit `pull_request`, `pull_request_review` and `pull_request_review_comment`.

### Separate dispatch from execution

- Keep the dispatcher metadata-only. Start with `permissions: {}` and grant
  only `pull-requests: read` and `actions: write` to the dispatch job. Use the
  `GITHUB_TOKEN` only to read PR metadata and request the build. Do not add
  secrets, checkouts, PR scripts or artifact downloads. To prevent cache
  poisoning, keep the [default read-only cache access](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching#cache-access-for-low-trust-workflow-triggers).
- Reject forks **before** starting the job, even for a matching branch name.
  Pass event fields through the environment, not directly into shell code.
  Re-read the open PR from GitHub and require the same source repository,
  branch and head SHA, still targeting `dev`. Do not dispatch a stale event.
- Build only in the separate [Desktop GUI](workflows/gui.yml) run. Use
  `workflow_dispatch` on the verified branch with `handoff_only=true` and
  the verified SHA as `handoff_head`. Skip the handoff if `github.sha`
  differs. Keep `contents: read`, `persist-credentials: false` and cache
  writes scoped to the build branch.

### Verify a workflow or policy change

Run `python3 -m unittest scripts.tests.test_ci_configuration`. Local tests
cover the YAML and dispatch logic, not GitHub's enforcement. With policy
read access, compare the live settings with the table above:

```bash
for id in 38277 38390; do
  gh api "repos/NeverSight/NeverD/actions/policies/$id" --jq '{id, enforcement, conditions, rules}'
done
```

After an approved change to the trigger or policies, verify both outcomes:

1. A [matching internal PR](#harness-handoff) requests a build for its exact
   head. A fork must not start the dispatch job or a build.
2. [Cancel Closed Pull Request Runs](workflows/cancel-closed-pr-runs.yml)
   still declares the event. On close, expect `startup_failure` **with an
   event-policy denial and zero jobs** for that file. This is not a handoff
   failure. If the close job runs or the dispatcher is blocked, check both
   policies rather than widening the exception.

## Harness handoff

[Request Harness handoff](workflows/harness-handoff-pr.yml) uses GitHub's
ordered path filters on the whole PR diff against `dev`. It covers Harness
and its GUI and TUI, the workbench plugin and its integration points, MCP and the
shared tools layer, plus the handoff workflows themselves. The workflow is
the path list: do not duplicate it in a second selector. A documentation-only
or unrelated PR does not request a build. A mixed PR still qualifies on each
new head, even when the last commit only edits documentation.

Opening (including as a draft), updating the head, reopening or retargeting
a same-repository PR to `dev` can request the matrix. Changing the description
or marking the PR ready does not restart it. For a fork, review the changes
before bringing them onto a trusted branch in this repository. Do not bypass
the [dispatch checks](#pull-request-trust-boundary).

The request summary links to [Desktop GUI](workflows/gui.yml). Check that
run, not the request job, for the current PR commit. The receiving workflow
checks the expected SHA before scheduling any handoff runner. New handoffs
supersede old ones on that branch without cancelling the fixture SDK or chat
suite. If GitHub's path filter misses a large diff, an older branch lacks the
new inputs, or a change affects the handoff indirectly, follow the
[manual qualification procedure](../tools/neverd-harness/README.md#qualifying-the-desktop-handoff).

## Optional GitHub scanning

CodeQL default setup and Code Quality analysis are disabled in this repository's
GitHub settings. These automatically generated workflows are controlled outside
`.github/workflows`; editing CI concurrency alone cannot disable them. Repository
administrators can re-enable them from Settings when scanning is needed.

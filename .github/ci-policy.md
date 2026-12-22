# CI scheduling

NeverD and NeverC share the NeverSight organization runner pool. Standard
GitHub-hosted runner minutes are free for these public repositories, but the
Free plan has a shared limit of 20 concurrent jobs, including at most five
macOS jobs. Workflow cancellation does not limit the jobs inside a matrix.

## Builds and auxiliary validation

- Main CI keeps the newest run of each workflow/PR or workflow/ref. Linux,
  Windows, and macOS coverage remains enabled.
- Markdown-only pushes and pull requests skip full CI and mobile builds.
  The short LLVM Style workflow runs the documentation translation tests and
  documentation checker, including for Markdown-only changes.
- The mobile host matrix runs one job at a time; the desktop GUI and Python SDK
  matrices run at most two jobs at a time. Every existing matrix entry remains
  enabled. Source changes still exercise the full mobile regression matrix.
- EVM Upstream Audit and Prebuilt LLVM Audit run on changes to their relevant
  source, pins, scripts, or workflow definitions. Their existing scheduled and
  manual triggers continue checking upstream drift independently of pushes.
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

## Harness handoff

[Request Harness handoff](workflows/harness-handoff-pr.yml) uses GitHub's
ordered path filters on the whole PR diff against `dev`. It covers Harness
and its GUI, the workbench plugin and its integration points, MCP and the
shared tools layer, plus the handoff workflows themselves. The workflow is
the path list: do not duplicate it in a second selector. A documentation-only
or unrelated PR does not request a build. A mixed PR still qualifies on each
new head, even when the last commit only edits documentation.

Opening (including as a draft), updating the head, reopening or retargeting
a same-repository PR to `dev` can request the matrix. Changing the description
or marking the PR ready does not restart it. The default-branch
`pull_request_target` job only reads metadata and dispatches a workflow.
It never checks out code or dispatches a fork branch. For a fork, review the
changes and qualify them on a trusted branch in this repository.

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

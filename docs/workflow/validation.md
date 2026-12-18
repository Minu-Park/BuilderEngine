# Validation evidence and PR watch

## Evidence selection

Select evidence before editing by the affected behavior, owning contract, platform and acceptance requirement. Follow [test design](test-design.md#purpose-and-selection) and [BE test execution](../operations/validation.md). Documentation-only changes use [documentation checks](documentation.md); native builds are not required unless a behavior or applicable acceptance contract changes. Run local focused checks when they shorten diagnosis or supply evidence CI cannot. Preserve the existing full configured-suite requirement for shared routing or ownership changes; do not silently weaken an existing required gate.

Do not repeat a full CI run locally merely by convention. Reuse evidence only for identical tested inputs, appropriate environment and scope. The merge gate requires CI evidence for the prospective squash of the exact current head. Report functional, installed-consumer, platform, editor-SDK and consumer acceptance separately; one does not imply another.

## PR watch

After authorized publication, link the PR to its task and register the orchestrator's PR watch when available. Keep the exact head, unresolved findings and required check links in that task; reuse an existing watch. In automatic mode, use the BE review bot only when it is configured and verified. In manual mode, the implementer coordinates the selected reviewer or owner review and owns the review loop under the [review contract](review.md#4-review-loop). If a PR watch is unavailable, report it; do not claim it was registered.

Opening, updating, reopening or marking a pull request ready does not launch tests. After an exact-head qualifying review, the coordinator checks for an applicable run before dispatching validation. A new head needs review and CI for that head. Resolve prerequisite PRs first and retain evidence of failed runs.

## CI and merge evidence

[BE Validation](../../.github/workflows/validation.yml) is a `workflow_dispatch` workflow on GitHub-hosted runners. An authorized coordinator starts it on trusted `main` with the Ready, same-repository PR number, reviewed head SHA and current main SHA. The planner rejects stale bindings and verifies that GitHub's test-merge revision has ordered parents `(main, PR head)` and the same Git tree as the prospective squash. The three read-only platform jobs verify and test this exact tree. Publisher jobs use only trusted main code; candidate jobs have no write token or explicit secrets.

After the coordinator installs this workflow on default `main`, dispatch it in Actions using the `main` branch, or use:

```sh
gh workflow run validation.yml --repo Minu-Park/BuilderEngine --ref main \
  -f pr=42 -f head=FULL_REVIEWED_HEAD_SHA -f base=FULL_CURRENT_MAIN_SHA
```

This is an explicitly authorized CI action, not part of opening/updating a PR or running the read-only preflight. GitHub only offers the manual trigger once it is on the default branch. The owner-approved workflow-policy PR is the one-time cutover; its candidate workflow is checked offline beforehand, not dispatched on its own branch. Existing eligible exact-head CI remains usable during cutover.

After the plan selects the full scope, the workflow calls the [BE headless checks](../../.github/workflows/be-headless.yml) lane: Windows, macOS and Linux runners configure the `be-headless-*` preset (tests ON; editor, legacy and examples OFF), build with a pinned Qt 6.12.0 Core kit, and run the full ctest roster with the real clang/clangd toolchain. The lane fails closed on any harness toolchain skip, on any skipped/failed/error JUnit case, and on any roster mismatch. The editor configuration is not part of this lane: it needs the PlaygroundUI SDK, which does not exist standalone, and stays covered by Playground CI and manual runs.

For recognized Markdown-only changes, the planner ([`be_validation_plan.py`](../../.github/scripts/be_validation_plan.py)) applies the offline documentation policy and the platform lanes are skipped; the `BE Validation` verdict job still binds the exact PR, head, base and combined tree and emits its proof step. For source, test or build changes, the full headless matrix is required. An unstarted, queued, skipped (other than the docs scope), stale or failed required check is not a pass.

The merge gate is [`tools/git/merge_pr.py`](../../tools/git/merge_pr.py). It merges only when both hold for the exact current head SHA, and any new head invalidates both:

1. **CI evidence:** the latest eligible official trusted-main dispatch has a successful canonical `BE Validation` verdict and proof for the exact PR/head/base and prospective squash tree. The tool verifies the final run attempt. If main advanced, a previous dispatch remains valid only if its base is an ancestor of main, the trusted policy is unchanged and the prospective tree still matches exactly. No commit status, PR comment or candidate job substitutes for this run.
2. **Qualifying review:** the latest qualifying review on that head approves it, under the same review-record rules as GE:
   - **Independent route:** a native GitHub `APPROVED` on the exact head by an authorized non-author (OWNER, MEMBER or COLLABORATOR association with repository write access), with no current-head `[P0]`–`[P3]` finding surviving in the review records. A nominal approval whose body contradicts the verdict does not grant approval.
   - **Owner-approved route:** the latest exact-head review by the verified repository owner is a visible, unedited native `COMMENTED` review whose body says `판정: 승인` and explicitly reports no findings or suggestions at any severity (an empty Findings section, optionally followed by a terminal `Ref`). The verified GitHub review node id is recorded and rechecked at merge time. Call this **owner approval**, not independent review.

Historical automatic PR runs are a transition fallback when no trusted-main dispatch is eligible. Their proven base must be valid under the prior exact-head rule and the current prospective result must match the tested head tree. If the combined tree differs, start one new trusted-main validation; rewriting the PR branch merely to obtain CI is unnecessary.

Current-head vetoes (native changes-requested, or a reviewer's latest textual `판정: 변경 요청`/`판정: 수정 필요` not reconciled by their own later clean approval) block both routes. Approval alone does not authorize a merge.

Changes to the trusted CI or merge policy (`.github/workflows`, `.github/scripts`, `tools/git`), ownership files, and version/tag/release metadata are delegator-only: the merge tool refuses them and the coordinator reviews and merges them separately. A candidate cannot authorize its own policy changes.

After a successful plan, the PR's commit status shows pending, then its validation result and tested base, linking to the official run. It appears in the PR's Conversation merge-status box, not as a native run in its Checks tab, and is display-only: status contexts are never merge evidence. Rejected or stale plans do not publish a status.

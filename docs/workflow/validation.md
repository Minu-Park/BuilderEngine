# Validation evidence and PR watch

## Evidence selection

Select evidence before editing by the affected behavior, owning contract, platform and acceptance requirement. Follow [test design](test-design.md#purpose-and-selection) and [BE test execution](../operations/validation.md). Documentation-only changes use [documentation checks](documentation.md); native builds are not required unless a behavior or applicable acceptance contract changes. Run local focused checks when they shorten diagnosis or supply evidence CI cannot. Preserve the existing full configured-suite requirement for shared routing or ownership changes; do not silently weaken an existing required gate.

Do not repeat a full CI run locally merely by convention. Reuse evidence only for identical tested inputs, appropriate environment and scope. The merge gate requires CI evidence on the exact current head. Report functional, installed-consumer, platform, editor-SDK and consumer acceptance separately; one does not imply another.

## PR watch

After authorized publication, link the PR to its task and register the orchestrator's PR watch when available. Keep the exact head, unresolved findings and required check links in that task; reuse an existing watch. In automatic mode, use the BE review bot only when it is configured and verified. In manual mode, the implementer coordinates the selected reviewer or owner review and owns the review loop under the [review contract](review.md#4-review-loop). Automatic and manual refer to review, not CI. If a PR watch is unavailable, report it; do not claim it was registered.

Opening, synchronizing, reopening or marking a pull request ready starts BE Validation automatically; pushing a work branch is what starts it, so publication and CI are one step here. Draft pull requests are skipped. On a new head, inspect the incremental diff and affected contracts. A new head invalidates the previous review approval and CI evidence; the merge gate re-verifies both on the exact current head. Resolve prerequisite PRs and integrate their accepted changes before final evidence. Reproduce platform failures on the affected platform when possible. Cancel obsolete queued checks only when appropriate and preserve evidence of failed runs.

## CI and merge evidence

[BE Validation](../../.github/workflows/validation.yml) runs automatically on GitHub-hosted runners:

- `pull_request` (opened, synchronize, reopened, ready_for_review; all base branches), using the plain event, never `pull_request_target`. Pushes to `main` do not run this workflow.
- Minimal permissions (`contents: read`, elevated only for the display-status publishers) and no secrets.
- A per-PR concurrency group with `cancel-in-progress: true`, so a new push cancels the superseded run.
- Draft pull requests are skipped; `ready_for_review` starts the run.

After the plan selects the full scope, the workflow calls the [BE headless checks](../../.github/workflows/be-headless.yml) lane: Windows and Linux runners configure the `be-headless-*` preset (tests ON; editor and examples OFF), build with a pinned Qt 6.12.0 Core kit, and run the full ctest roster with the real clang/clangd toolchain. Hosted CI does not run on macOS (macOS stays local/manual). The lane fails closed on any harness toolchain skip, on any skipped/failed/error JUnit case, and on any roster mismatch. The editor configuration is not part of this lane: it needs the PlaygroundUI SDK, which does not exist standalone, and stays covered by Playground CI and manual runs.

This intentionally differs from GE/PG: BE has a single cheap headless lane on GitHub-hosted runners in a public repository, so it runs on every PR head instead of admitting manual dispatches from trusted main.

For recognized Markdown-only changes, the planner ([`be_validation_plan.py`](../../.github/scripts/be_validation_plan.py)) applies the offline documentation policy and the platform lanes are skipped; the `BE Validation` verdict job still binds the exact PR, head and base and emits its proof step. For source, test or build changes, the full headless matrix is required. An unstarted, queued, skipped (other than the docs scope), stale or failed required check is not a pass.

The merge gate is [`tools/git/merge_pr.py`](../../tools/git/merge_pr.py). It merges only when both hold for the exact current head SHA, and any new head invalidates both:

1. **CI evidence:** the latest official automatic `BE Validation` run bound to that head completed successfully, with its one `BE Validation` verdict job and proof step successful on the exact head. A rerun of the same head is accepted; its final attempt is checked. No commit status, PR comment or candidate job substitutes for this run.
2. **Qualifying review:** the latest qualifying review on that head approves it, under the same review-record rules as GE:
   - **Independent route:** a native GitHub `APPROVED` on the exact head by an authorized non-author (OWNER, MEMBER or COLLABORATOR association with repository write access), confirmed by the matching visible, unedited GitHub review node. The structured GitHub state is the verdict; the review body does not override it. A missing or mismatching individual node does not grant approval or prevent a different fully verified approval. Failure to retrieve authoritative review data blocks the check.
   - **Owner-approved route:** the latest exact-head review by the verified repository owner is a visible, unedited native `COMMENTED` review whose first nonempty plain-text line is `승인` or `판정: 승인`; remaining text is explanatory. The verified GitHub review node id is recorded and rechecked at merge time. Call this **owner approval**, not independent review.

An advance of main alone does not invalidate successful exact-head CI. Its proven base must be an ancestor of both the PR head and current main. The merge tool computes the prospective squash tree and reuses the evidence only if the result is byte-identical to the tested head tree and the validation policy has not changed. Changes converging on the same file contents may qualify; a different combined tree, conflict, or changed validation policy requires fresh validation. Today's workflow tests a PR head, so integrate the new inputs before validating them.

Current-head vetoes block both routes. For a native `CHANGES_REQUESTED` review the GitHub state controls. For a native `COMMENTED` review, only a recognized first nonempty plain-text line can set a verdict: `승인` or `수정 요청`, with the compatible `판정:` forms documented in [Review](review.md#4-review-loop). Text below the verdict is explanatory. A textual veto can be reconciled only by a later verified qualifying approval by that reviewer; a comment cannot clear a native change request. Approval alone does not authorize a merge.

Changes to the trusted CI or merge policy (`.github/workflows`, `.github/scripts`, `tools/git`), ownership files, and version/tag/release metadata are delegator-only: the merge tool refuses them and the coordinator reviews and merges them separately. The workflow definition for a `pull_request` run comes from the candidate head, so this delegator gate is what prevents a candidate from authorizing its own policy weakening.

The trusted merge, status and validation-preview commands compute the candidate against the live remote `main` SHA. The PR API may still advertise an older SHA for the same target branch; that snapshot must be a locally verifiable ancestor of live `main`. The remote PR head must match the API exactly, and both refs are checked again before acting. Existing requirements still reject a moved ref, conflict, or change to the previously validated combined tree.

After a successful plan, the PR's commit status shows pending, then its validation result and tested base, linking to the official run. It appears in the PR's Conversation merge-status box, not as a native run in its Checks tab, and is display-only: status contexts are never merge evidence. Rejected or stale plans do not publish a status.

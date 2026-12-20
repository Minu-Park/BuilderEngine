# PR publication, merge and branch cleanup

## Publication preflight

- Start from a committed candidate branch, not the integration branch. Check the tracked tree is clean, fetch the actual remote target and candidate refs, determine the comparison base and inspect the complete diff. Preserve unrelated work; never force-push or overwrite remote commits to publish a fix.
- The push command checks the named PR target and current head against the canonical remote. The live `main` ref, not a possibly stale PR API base SHA, governs preflight and is rechecked before the non-forced push. A candidate with no changes against live `main` is refused.
- Before the first push and each fix push, run `git diff --check <base>...HEAD`, applicable documentation checks, and focused contract checks selected through [test design](test-design.md#purpose-and-selection). Record the exact head and base, checks and exclusions. No unverified result is a pass. Native preflight is selected by acceptance risk, not required merely because a PR contains C++.
- Inspect candidate commit messages and author/committer identities; do not add AI-tool attribution. PR titles, descriptions and ordinary comments follow the same rule. The separate reviewer label in [review](review.md#4-review-loop) is not attribution.
- Publish exactly the checked commit and open or update the BE PR against its intended target with the [BE PR tools](../../tools/git/README.md). Opening or updating a PR starts automatic BE Validation on the exact head; no separate CI dispatch or authorization step exists. A request to address review authorizes validated fixes within that scope, not a merge, new version, tag or release.
- A consumer's pin (for example Playground's submodule or gitlink) is a separate consumer change. Publish an exact BE candidate before a consumer pins it and record the validated revision. Do not require a consumer checkout for BE-only publication.

## Stacked PRs

Declare each prerequisite as `Merges after: #<number>` in the PR body. Never merge a dependent candidate into the final integration branch before its dependencies are integrated. After a prerequisite squash/merge, retarget to the intended integration branch, reconcile the accepted prerequisite and any overlapping target changes, and collect a new exact-head review and CI when the candidate changes. A stacked PR is not permission to merge an active release or integration branch.

## Merge

- Merge requires explicit authorization. The coordinator (not an implementation delegate) verifies qualifying exact-head owner or independent approval under [review](review.md#4-review-loop), the exact-head [CI evidence](validation.md#ci-and-merge-evidence), resolved dependencies, no conflicts or unintegrated overlapping target changes, and repository policy.
- Check the actual remote PR head and target immediately before merging. Refuse stale approvals, missing required checks, skipped required jobs, unresolved P0–P3 findings, or a moved/unverified head. Never accept the candidate's own weakened policy as authorization.
- Use squash merge with a deterministic message identifying the BE PR and its head (or its issue references); never construct the message from AI-attributed branch commits. Submit the expected head SHA, and verify the resulting merge commit and PR state before reporting success.
- Changes to the trusted CI or merge policy, ownership changes, version/tag/release metadata and release branch cutover are coordinator-only and require explicit owner approval. Mark them `Merge: delegator-only`; do not use unattended merging for them.
- Use the trusted BE squash tool for ordinary eligible changes. Its gate does not configure or replace GitHub branch protection. Do not treat GitHub's mergeable flag as evidence of review, CI or policy acceptance. A missing required check blocks merge; an owner-approved change to the required acceptance contract must be recorded explicitly, never silently waived.

## Post-merge branch cleanup

An authorized merge includes cleanup of the finished task's branches, not unrelated branches.

1. Verify the exact reviewed head and merged PR, record the merge commit, and fetch the integration target. Confirm the candidate contains no subsequent unintegrated work.
2. Check whether another open PR, worktree, task or release still needs the branch. Preserve unrelated dirty work. Never force a checkout, reset, clean, stash or remove a worktree to enable deletion.
3. When safe, fast-forward the local integration branch, delete the finished candidate remotely and locally, and prune stale tracking refs. After squash, forced local deletion is allowed only for the exact verified merged candidate with no remaining purpose.
4. Verify the integration checkout matches its upstream and report the merge commit, cleanup, synchronization and any retained branches or unavailable local environment. A failed or unavailable cleanup is unfinished work.

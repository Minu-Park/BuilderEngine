# BuilderEngine PR tools

Run from this repository with Python 3.10+, Git and an authenticated GitHub CLI
(`gh auth status`). The commands expect `origin` to be this repository and do
not configure accounts or change Git identity.

On a clean work branch based on current `origin/main`:

```sh
python3 tools/git/open_pr.py --title "Short title" --body-file /path/to/pr.md --dry-run
python3 tools/git/open_pr.py --title "Short title" --body-file /path/to/pr.md --draft
python3 tools/git/push.py 42 --dry-run
python3 tools/git/push.py 42 --expect-head FULL_LOCAL_HEAD_SHA
```

Dry runs only read state. If commit objects are missing, fetch the relevant
refs explicitly and retry. Open/push do not force-update branches or push
directly to `main`. Opening or updating a PR starts automatic BE Validation
on GitHub-hosted runners; these commands never dispatch CI themselves.

From the trusted, current `main` checkout, first obtain a qualifying
[exact-head review](../../docs/workflow/validation.md#ci-and-merge-evidence).
The authenticated BE owner may approve in a clean native GitHub review,
including on their own PR. Independent native approval remains a separate
route. Fetch that commit and current main so preflight can verify the prospective squash,
then preview the merge gate (read-only; it dispatches nothing):

```sh
git fetch origin refs/pull/42/head
python3 tools/git/validate_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA
```

Review or merge from that trusted checkout after fetching the PR head:

```sh
git fetch origin main
git fetch origin refs/pull/42/head
python3 tools/git/pr_status.py 42 --json
python3 tools/git/merge_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA --dry-run
# Only after explicit merge authorization:
python3 tools/git/merge_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA
```

The merge gate requires both, for the exact current head SHA, and any new
head invalidates both:

1. The latest official automatic BE Validation run on that head completed
   successfully, with its one `BE Validation` verdict job and proof step
   successful on the exact head.
2. The latest qualifying review on that head approves it: an independent
   native `APPROVED` by an authorized non-author, or an owner `COMMENTED`
   review whose first nonempty plain-text line is `승인` or `판정: 승인`.
   Both routes verify a matching visible, unedited GitHub review node. The
   native structured state or first comment line supplies the verdict;
   explanatory body text does not. Current-head vetoes block both routes.


Display-only commit statuses (`BE validation / PR #42`) never satisfy the
merge gate; the tool re-verifies the official run and the review records
directly. Recognized Markdown-only changes may skip platform builds after
the offline docs policy passes; other changes take the full hosted headless
matrix. The docs policy checks ordinary relative file links and fragments
using simple ATX/Setext heading slugs and explicit HTML anchors. It
inspects inbound links to changed Markdown, but does not render full GFM,
fetch external URLs, or check fragments on non-Markdown targets. The inbound
scan fails rather than silently skipping above 512 Markdown files or 16 MiB.

The automatic merge tool refuses changes to its own policy/CI implementation
or other protected publication paths. Those changes (including the bootstrap
that installs this tooling on `main`) require separate owner review and a
delegator merge. GitHub's merge API atomically pins the head, not the base;
repository branch protection is separate. The tool verifies only GitHub-side
branch cleanup and does not delete a branch itself. It does not install a
reviewer, change repository protections, create a release, or add a tag.

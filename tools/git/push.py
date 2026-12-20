#!/usr/bin/env python3
"""Push exactly a preflighted BuilderEngine work-branch commit, never with force."""

from __future__ import annotations

import argparse
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import (MAIN, Refused, branch_pull, git, prepare, pull,
                       push_candidate, remote_tip)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pr", nargs="?", type=int, metavar="PR",
                        help="open PR to update (otherwise infer from the branch)")
    parser.add_argument("--expect-head", metavar="SHA")
    parser.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    args = parser.parse_args(argv)
    try:
        candidate = prepare(args.expect_head)
        if git("rev-parse", f"{candidate.base}^{{tree}}").strip() == git(
                "rev-parse", f"{candidate.head}^{{tree}}").strip():
            raise Refused("the work branch has no changes against current main")
        pr = pull(args.pr) if args.pr is not None else branch_pull(candidate.branch)
        tip = remote_tip(candidate.branch, optional=True)
        if pr is not None:
            # The PR API can lag after main advances. Both reads still
            # verify repository, target ref and old head; prepare() and
            # push_candidate() bind and recheck the actual origin/main SHA.
            if (pr["base"]["ref"], pr["head"]["ref"]) != (MAIN, candidate.branch):
                raise Refused("this is not the PR work branch or its target")
            if pr["head"]["sha"] != tip:
                raise Refused("origin and GitHub disagree about the PR head")
            confirmed = pull(pr["number"])
            if (confirmed["base"]["ref"], confirmed["head"]["ref"], confirmed["head"]["sha"]) != (
                MAIN, candidate.branch, tip
            ):
                raise Refused("PR head or target changed during preflight")
        push_candidate(candidate, tip, dry_run=args.dry_run)
        if args.dry_run:
            print(f"Would push {candidate.head} to origin/{candidate.branch}")
        elif pr is not None:
            print(f"Verified {candidate.head} on {pr['html_url']}")
        else:
            print(f"Verified {candidate.head} on origin/{candidate.branch}")
        return 0
    except Refused as exc:
        print(f"push refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

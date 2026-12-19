#!/usr/bin/env python3
"""Preview the automatic-CI and review evidence for one exact BE PR head.

BE validation runs automatically on every non-draft pull request; nothing is
dispatched here. This command only reports whether both merge-gate halves
already hold for the exact current head: the latest official CI run passed
on that head, and the latest qualifying review on that head approves it.
"""

from __future__ import annotations

import argparse
import sys

# Running the preview must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, preview_validation


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", required=True, metavar="SHA")
    args = parser.parse_args(argv)
    try:
        pr, reviewers, run = preview_validation(args.pr, args.expect_head)
        print(f"Ready: BE PR #{pr['number']} head {pr['head']['sha']}; "
              f"{reviewers.mode}, reviewed by {reviewers.reviewers}; CI run {run.run_id} attempt {run.attempt}")
        print(f"tested_base={run.tested_base}")
        print(f"current_main={pr['base']['sha']}")
        print(f"admission={reviewers.mode}")
        print(f"review_record={reviewers.record}")
        if reviewers.mode == "owner-approved":
            print("Same-account owner approval is not independent review; "
                  "the merge gate still requires the exact-head CI evidence above.")
        return 0
    except Refused as exc:
        print(f"validation refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

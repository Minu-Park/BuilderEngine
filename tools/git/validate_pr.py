#!/usr/bin/env python3
"""Preview review and CI evidence for the exact prospective BE squash.

This command is read-only. An authorized coordinator dispatches validation
separately from trusted main after a qualifying exact-head review.
"""

from __future__ import annotations

import argparse
import sys

# Running the preview must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, preview_validation, proof_title


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", required=True, metavar="SHA")
    args = parser.parse_args(argv)
    try:
        pr, reviewers, run = preview_validation(args.pr, args.expect_head)
        print(f"Ready: {proof_title(pr).removeprefix('Verified ')}; "
              f"{reviewers.mode}, reviewed by {reviewers.reviewers}; CI run {run[0]} attempt {run[1]}")
        print(f"admission={reviewers.mode}")
        print(f"review_record={reviewers.record}")
        if reviewers.mode == "owner-approved":
            print("Same-account owner approval is not independent review; "
                  "the merge gate still requires the verified squash CI evidence above.")
        return 0
    except Refused as exc:
        print(f"validation refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

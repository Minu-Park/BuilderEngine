"""Plan BE validation with trusted main code, never with the PR checkout."""

import json
import os
import re
import subprocess
import sys

from be_validation_plan import SHA, classify, git, records, validate_changed_markdown

REPO = "Minu-Park/BuilderEngine"


def bind_candidate(pr: dict, number: str, head: str, base: str) -> tuple[str, str]:
    if not re.fullmatch(r"[1-9][0-9]{0,9}", number) or not SHA.fullmatch(head) or not SHA.fullmatch(base):
        raise ValueError("expected PR number and full lowercase head/base SHAs")
    if (os.environ["GITHUB_REPOSITORY"].lower() != REPO.lower() or
            os.environ["GITHUB_REF"] != "refs/heads/main" or
            os.environ["GITHUB_SHA"] != base or git("rev-parse", "HEAD").strip().decode() != base):
        raise ValueError("dispatch must use the supplied trusted main revision")
    if (pr["number"] != int(number) or pr["state"] != "open" or pr["draft"] is not False or
            pr["base"]["repo"]["full_name"].lower() != REPO.lower() or pr["base"]["ref"] != "main" or
            pr["head"]["repo"]["full_name"].lower() != REPO.lower() or
            pr["base"]["sha"] != base or pr["head"]["sha"] != head):
        raise ValueError("PR no longer matches the supplied ready same-repository head/base")
    merge_ref = f"refs/pull/{number}/merge"
    git("fetch", "--no-tags", "origin", merge_ref)
    rev, parent_base, parent_head = git("rev-list", "--parents", "-1", "FETCH_HEAD").decode().split()
    if (parent_base, parent_head) != (base, head):
        raise ValueError("GitHub test merge has stale or different parents")
    tree = git("rev-parse", f"{rev}^{{tree}}").strip().decode()
    if git("merge-tree", "--write-tree", base, head).strip().decode() != tree:
        raise ValueError("GitHub test merge differs from the prospective squash tree")
    return rev, tree


def main() -> int:
    try:
        number, head, base = (os.environ[f"BE_VALIDATION_{key}"] for key in ("PR", "HEAD", "BASE"))
        if not re.fullmatch(r"[1-9][0-9]{0,9}", number):
            raise ValueError("invalid PR number")
        pr = json.loads(subprocess.run(
            ["gh", "api", f"repos/{REPO}/pulls/{number}"], check=True, capture_output=True, timeout=30
        ).stdout)
        revision, tree = bind_candidate(pr, number, head, base)
        diff = git("diff", "--raw", "-z", "--no-renames", "--no-ext-diff", "--no-textconv", base, revision, "--")
        scope = classify(diff)
        validate_changed_markdown(records(diff) or [], revision)
        with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
            output.write(f"revision={revision}\ntree={tree}\nscope={scope}\n")
        return 0
    except (KeyError, TypeError, ValueError, OSError, subprocess.SubprocessError) as exc:
        print(f"BE combined validation plan failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())

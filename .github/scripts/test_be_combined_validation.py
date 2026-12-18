"""Temporary Git history checks of the trusted combined validation plan."""

from copy import deepcopy
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import be_combined_validation as plan


class CombinedPlanTests(unittest.TestCase):
    def test_exact_test_merge_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            def git(*args: str) -> bytes:
                return subprocess.run(["git", *args], cwd=root, check=True, capture_output=True).stdout

            def revision(ref: str = "HEAD") -> str:
                return git("rev-parse", ref).decode().strip()

            def commit(name: str) -> str:
                (root / name).write_text(name, encoding="utf-8")
                git("add", "--", name)
                git("commit", "-qm", name)
                return revision()

            git("init", "-q", "-b", "main")
            git("config", "user.email", "test@example.invalid")
            git("config", "user.name", "Test")
            commit("common.cpp")
            git("checkout", "-qb", "topic")
            head = commit("topic.cpp")
            git("checkout", "-q", "main")
            base = commit("base.cpp")
            git("checkout", "-qb", "candidate")
            git("merge", "--no-ff", "--no-edit", head)
            merged, tree = revision(), revision("HEAD^{tree}")
            self.assertNotEqual(tree, revision(f"{head}^{{tree}}"))
            git("update-ref", "refs/pull/42/merge", merged)
            git("remote", "add", "origin", str(root))
            git("checkout", "-q", "main")
            pr = {"number": 42, "state": "open", "draft": False,
                  "base": {"sha": base, "ref": "main", "repo": {"full_name": plan.REPO}},
                  "head": {"sha": head, "ref": "topic", "repo": {"full_name": plan.REPO}}}
            env = {"GITHUB_REF": "refs/heads/main", "GITHUB_SHA": base, "GITHUB_REPOSITORY": plan.REPO}
            with patch.dict(os.environ, env), patch.object(plan, "git", git):
                self.assertEqual(plan.bind_candidate(pr, "42", head, base), (merged, tree))
                self.assertEqual(revision(), base)
                candidate = deepcopy(pr)
                candidate["draft"] = True
                with self.assertRaisesRegex(ValueError, "ready same-repository"):
                    plan.bind_candidate(candidate, "42", head, base)
                with patch.dict(os.environ, {"GITHUB_REF": "refs/heads/candidate"}):
                    with self.assertRaisesRegex(ValueError, "trusted main"):
                        plan.bind_candidate(pr, "42", head, base)
                # Keep the candidate on the remote, but replace the merge ref
                # with a different two-parent revision of the same exact tree.
                wrong_parents = git("commit-tree", tree, "-p", head, "-p", base,
                                    "-m", "wrong parent order").decode().strip()
                git("update-ref", "refs/pull/42/merge", wrong_parents)
                with self.assertRaisesRegex(ValueError, "different parents"):
                    plan.bind_candidate(pr, "42", head, base)
                wrong_tree = git("commit-tree", revision(f"{head}^{{tree}}"), "-p", base, "-p", head,
                                 "-m", "wrong tree").decode().strip()
                git("update-ref", "refs/pull/42/merge", wrong_tree)
                with self.assertRaisesRegex(ValueError, "differs from"):
                    plan.bind_candidate(pr, "42", head, base)

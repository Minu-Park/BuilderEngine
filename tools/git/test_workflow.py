"""Unit and command-entrypoint tests; never access a real GitHub repository."""

from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import _workflow as flow
import merge_pr
import open_pr
import pr_status
import push
import validate_pr

BASE = "a" * 40
HEAD = "b" * 40
OTHER = "c" * 40
TREE = "d" * 40
BRANCH = "topic/pr-tools"
PR = 77
REPO = flow.REPO


def pr_state(*, head=HEAD, base=BASE, draft=False, state="open", repo=REPO):
    return {
        "number": PR, "state": state, "draft": draft, "mergeable": True,
        "user": {"login": "pr-author"}, "title": "Example change",
        "body": "Context\nRefs #4\nCloses #8\n", "html_url": f"https://github.com/{REPO}/pull/{PR}",
        "head": {"ref": BRANCH, "sha": head, "repo": {"full_name": repo}},
        "base": {"ref": "main", "sha": base, "repo": {"full_name": REPO}},
    }


def review(state="APPROVED", *, reviewer="reviewer", head=HEAD, ident=1, association="COLLABORATOR"):
    return {"state": state, "commit_id": head, "id": ident, "submitted_at": "2026-12-17T20:00:00Z",
            "user": {"login": reviewer}, "author_association": association}


def run(*, ident=20, attempt=1, status="completed", conclusion="success",
        head=HEAD, event="pull_request", workflow=8, path=flow.WORKFLOW, branch=BRANCH):
    return {
        "id": ident, "run_attempt": attempt, "run_number": ident,
        "status": status, "conclusion": conclusion,
        "head_sha": head, "head_branch": branch, "workflow_id": workflow,
        "event": event, "path": path, "repository": {"full_name": REPO},
        "display_title": "Example change",
        "head_repository": {"full_name": REPO}, "pull_requests": [],
    }


def job(*, conclusion="success", name=flow.CHECK, head=HEAD, run_id=20, attempt=1, proof=True):
    proof_name = f"Verified BE PR #{PR} head {HEAD} base {BASE}"
    return {"name": name, "status": "completed", "conclusion": conclusion,
            "head_sha": head, "run_id": run_id, "run_attempt": attempt,
            "steps": [{"name": proof_name, "status": "completed", "conclusion": "success"}] if proof else []}


class Fake:
    """Fixture at the subprocess boundary for the real argparse and preflight code."""

    def __init__(self):
        self.pr_exists = True
        self.pr = pr_state()
        self.review_rows = [review()]
        self.prerequisites = {}
        self.runs = [run()]
        self.jobs = [job()]
        self.branch = BRANCH
        self.push_url = f"git@github.com:{REPO}.git"
        self.status = ""
        self.remote = {"main": BASE, BRANCH: HEAD}
        self.ancestor_error = False
        self.common_base = BASE
        self.prospective_tree = TREE
        self.validation_policy_changes = ""
        self.merge_conflict = False
        self.absent_ancestor_pairs = set()
        self.writes = []
        self.calls = []
        self.permission = "write"
        self.merged_tree = TREE
        self.result_commit = "e" * 40
        self.pr_get_count = 0
        self.trusted_tools = True
        self.checkout_head = HEAD
        self.permissions = {}
        self.changed_paths = []
        self.version = "0.1.0"
        self.author = "BE developer"
        self.message = "Scoped change"
        self.cleanup = True
        self.review_node = {}

    def command(self, *args, input_text=None):
        self.calls.append(args)
        if args[0] == "git":
            return self.git(*args[1:])
        assert args[:4] == ("gh", "api", "--hostname", "github.com"), args
        assert args[4] == "-X", args
        method = args[5]
        if args[6] == "graphql":
            assert method == "POST"
            request = json.loads(input_text)
            assert request["query"].lstrip().startswith("query(")
            assert request["variables"] == {"id": self.review_node["id"]}
            return json.dumps({"data": {"node": self.review_node}})
        path = next(x for x in args if x.startswith(f"repos/{REPO}/"))[len(f"repos/{REPO}/"):]
        return json.dumps(self.api(method, path, args, json.loads(input_text) if input_text else None))

    def git(self, operation, *args):
        if operation == "remote":
            return self.push_url + "\n"
        if operation == "check-ref-format":
            return ""
        if operation == "symbolic-ref":
            return self.branch + "\n"
        if operation == "status":
            return self.status
        if operation == "rev-parse":
            return (TREE if args[0].endswith("^{tree}") else self.checkout_head) + "\n"
        if operation == "ls-remote":
            (flag, remote, ref) = args
            assert (flag, remote) == ("--refs", "origin"), args
            branch = ref.removeprefix("refs/heads/")
            return f"{self.remote[branch]}\t{ref}\n" if branch in self.remote else ""
        if operation == "merge-base":
            if args[0] == "--all":
                return self.common_base + "\n"
            if self.ancestor_error or tuple(args[1:]) in self.absent_ancestor_pairs:
                raise flow.Refused("git ancestry returns nonzero")
            return ""
        if operation == "show":
            oid, name = args[0].split(":", 1)
            if name == "CMakeLists.txt":
                return f"project(BuilderEngine VERSION {self.version if oid == HEAD else '0.1.0'})\n"
            return (flow.ROOT / name).read_text(encoding="utf-8") if self.trusted_tools else "old tool\n"
        if operation == "merge-tree":
            if self.merge_conflict:
                raise flow.Refused("conflict")
            return self.prospective_tree + "\n"
        if operation == "diff":
            if args[:3] == ("--name-only", "-z", "--no-renames"):
                return self.validation_policy_changes
            if args[:2] == ("--name-only", "-z"):
                return "\0".join(path for path in self.changed_paths if
                                 any(path == part or path.startswith(part + "/") for part in args[4:]))
            assert args[:2] == ("--no-ext-diff", "--check"), args
            return ""
        if operation == "log":
            return "\x1f".join([HEAD, self.author, "dev@example.com", "BE developer",
                                "dev@example.com", self.message]) + "\0\n"
        if operation == "push":
            assert "--force" not in args and not any(a.startswith("+") for a in args)
            self.writes.append((operation, args))
            self.remote[BRANCH] = HEAD
            self.pr["head"]["sha"] = HEAD
            return ""
        raise AssertionError((operation, args))

    def api(self, method, path, args, fields):
        if method != "GET":
            self.writes.append((method, path, fields))
        if path == "pulls":
            if method == "POST":
                self.pr_exists = True
                return pr_state(draft=fields["draft"])
            assert "--paginate" in args and "--slurp" in args
            return [[self.pr] if self.pr_exists else []]
        if path == f"pulls/{PR}":
            self.pr_get_count += 1
            return self.pr
        if path == f"pulls/{PR}/reviews":
            assert "--paginate" in args and "--slurp" in args
            return [self.review_rows[:1], self.review_rows[1:]]
        if path in self.prerequisites:
            return self.prerequisites[path]
        if path.startswith("collaborators/"):
            username = path.split("/")[1]
            return {"permission": self.permissions.get(username, self.permission), "user": {"login": username}}
        if path == "actions/workflows/validation.yml":
            return {"path": flow.WORKFLOW, "id": 8, "state": "active"}
        if path == "actions/workflows/8/runs":
            assert f"head_sha={HEAD}" in args and "event=pull_request" in args and f"branch={BRANCH}" in args
            return {"total_count": len(self.runs), "workflow_runs": self.runs}
        if path.startswith("actions/runs/"):
            assert "/attempts/" in path, path
            return {"total_count": len(self.jobs), "jobs": self.jobs}
        if path == f"pulls/{PR}/merge":
            if self.cleanup:
                self.remote.pop(BRANCH, None)
            return {"merged": True, "sha": self.result_commit}
        if path == f"git/commits/{self.result_commit}":
            return {"sha": self.result_commit, "tree": {"sha": self.merged_tree}, "parents": [{"sha": BASE}]}
        raise AssertionError((method, path, args, fields))


class ToolTest(unittest.TestCase):
    def setUp(self):
        self.fake = Fake()
        stub = patch.object(flow, "command", self.fake.command)
        stub.start()
        self.addCleanup(stub.stop)

    def cli(self, module, *args, success=True):
        with contextlib.redirect_stdout(io.StringIO()) as stdout, contextlib.redirect_stderr(io.StringIO()) as stderr:
            result = module.main(list(args))
        message = stdout.getvalue() if success else stderr.getvalue()
        self.assertEqual(result, 0 if success else 1, stdout.getvalue() + stderr.getvalue())
        return message

    def merge_dry(self, *, success=True):
        return self.cli(merge_pr, str(PR), "--dry-run", success=success)

    def test_plain_cli_imports_do_not_dirty_a_clean_tree(self):
        filenames = ("open_pr.py", "push.py", "merge_pr.py", "pr_status.py", "validate_pr.py")
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            for name in ("_workflow.py", *filenames):
                shutil.copyfile(flow.ROOT / "tools/git" / name, folder / name)
            clean_env = {key: value for key, value in os.environ.items() if not key.startswith("PYTHON")}
            for name in filenames:
                invocation = subprocess.run([sys.executable, str(folder / name), "--help"], env=clean_env,
                                            capture_output=True, text=True, check=False)
                self.assertEqual(invocation.returncode, 0, invocation.stderr)
            self.assertFalse((folder / "__pycache__").exists())

    def test_all_dry_runs_are_read_only(self):
        self.assertIn("Would squash", self.merge_dry())
        self.assertIn("Would push", self.cli(push, str(PR), "--dry-run"))
        self.fake.pr_exists = False
        with tempfile.TemporaryDirectory() as temp:
            body = Path(temp) / "pr-body.md"
            body.write_text("Review this change", encoding="utf-8")
            self.assertIn("Would open", self.cli(open_pr, "--dry-run", "--title", "Test", "--body-file", str(body)))
        self.assertEqual(self.fake.writes, [])

    def test_push_cannot_target_main_or_dirty_worktree(self):
        self.fake.branch = "main"
        self.assertIn("direct pushes", self.cli(push, "--dry-run", success=False))
        self.fake.branch = BRANCH
        self.fake.status = "?? local.txt"
        self.assertIn("uncommitted", self.cli(push, "--dry-run", success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_rejects_wrong_origin_before_api(self):
        self.fake.push_url = "https://github.com/not-owner/BuilderEngine"
        self.assertIn("origin must have", self.cli(push, success=False))
        self.assertTrue(all(row[0] == "git" for row in self.fake.calls))

    def test_update_non_fast_forward_refused(self):
        self.fake.ancestor_error = True
        with patch.object(flow, "ancestor", side_effect=[None, flow.Refused("would overwrite remote work")]):
            self.assertIn("overwrite", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_verified_commit_only(self):
        self.fake.remote[BRANCH] = OTHER
        self.fake.pr = pr_state(head=OTHER)
        self.assertIn(HEAD, self.cli(push, str(PR), "--expect-head", HEAD))
        self.assertEqual(self.fake.writes, [
            ("push", ("--no-follow-tags", "--recurse-submodules=no", "origin",
                      f"{HEAD}:refs/heads/{BRANCH}")),
        ])

    def test_pr_does_not_publish_duplicate(self):
        with tempfile.TemporaryDirectory() as temp:
            body = Path(temp) / "pr-body.md"
            body.write_text("Review this change", encoding="utf-8")
            self.assertIn("already exists", self.cli(open_pr, "--title", "Test", "--body-file", str(body), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_open_pr_after_checked_push(self):
        self.fake.pr_exists = False
        self.fake.remote.pop(BRANCH)
        with tempfile.TemporaryDirectory() as temp:
            body = Path(temp) / "pr-body.md"
            body.write_text("Review this change", encoding="utf-8")
            self.assertIn(f"/pull/{PR}", self.cli(open_pr, "--draft", "--title", "Test", "--body-file", str(body)))
        self.assertEqual(self.fake.writes[0][0], "push")
        self.assertEqual(self.fake.writes[1], ("POST", "pulls", {
            "title": "Test", "body": "Review this change", "head": BRANCH, "base": "main", "draft": True,
        }))

    def test_merge_refuses_fork_draft_or_unintegrated_base(self):
        self.fake.pr = pr_state(repo="fork/BuilderEngine")
        self.assertIn("no fork", self.merge_dry(success=False))
        self.fake.pr = pr_state(draft=True)
        self.assertIn("draft", self.merge_dry(success=False))
        self.fake.pr = pr_state()
        self.fake.ancestor_error = True
        self.assertIn("not an ancestor", self.merge_dry(success=False))

    def test_stale_self_comment_and_outsider_cannot_approve(self):
        self.fake.review_rows = [review(head=OTHER), review(reviewer="pr-author", ident=2),
                                 review("COMMENTED", ident=3), review(association="CONTRIBUTOR", ident=4)]
        self.assertIn("independent", self.merge_dry(success=False))
        self.fake.review_rows = [review()]
        self.fake.permission = "read"
        self.assertIn("independent", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_latest_effective_decision_controls(self):
        # Creation id order is not submission order for a review saved as a draft.
        later = review("CHANGES_REQUESTED", ident=1)
        later["submitted_at"] = "2026-12-17T21:00:00Z"
        self.fake.review_rows = [review(ident=2), later, review(reviewer="another", ident=3)]
        self.assertIn("changes requested", self.merge_dry(success=False))
        self.fake.review_rows[1]["state"] = "DISMISSED"
        self.assertIn("reviewed by another", self.merge_dry())

    def test_native_only_review_cutover_ignores_text_and_keeps_native_veto(self):
        self.assertFalse(flow.NATIVE_REVIEW_ONLY)
        self.fake.pr["user"]["id"] = 100
        def native(state, reviewer, account_id, ident, *, head=HEAD):
            return {**review(state, reviewer=reviewer, ident=ident, head=head),
                    "user": {"login": reviewer, "id": account_id}}
        approval = native("APPROVED", "reviewer", 200, 1)
        commentary = {**native("COMMENTED", "reviewer", 200, 4), "body": "판정: 수정 필요"}
        requested = native("CHANGES_REQUESTED", "checker", 300, 2)
        self_approval = native("APPROVED", "pr-author", 100, 6)
        old_approval = native("APPROVED", "reviewer", 200, 7, head=OTHER)
        def can_write(login, *, account_id):
            return (login, account_id) in {("reviewer", 200), ("checker", 300)}
        with patch.object(flow, "NATIVE_REVIEW_ONLY", True), patch.object(flow, "can_write", side_effect=can_write):
            self.fake.review_rows = [commentary, self_approval, old_approval]
            with self.assertRaises(flow.IndependentApprovalMissing):
                flow.validation_review(self.fake.pr)
            self.fake.review_rows = [approval, commentary]
            self.assertEqual(flow.validation_review(self.fake.pr).reviewers, "reviewer")
            self.fake.review_rows += [requested]
            with self.assertRaisesRegex(flow.Refused, "changes requested by checker"):
                flow.validation_review(self.fake.pr)
            self.fake.review_rows += [native("APPROVED", "checker", 300, 8)]
            self.assertEqual(flow.validation_review(self.fake.pr).reviewers, "checker, reviewer")
            self.fake.review_rows += [native("DISMISSED", "reviewer", 200, 9)]
            self.assertEqual(flow.validation_review(self.fake.pr).reviewers, "checker")

    def test_native_only_entrypoints_share_merge_gate(self):
        self.fake.pr["user"]["id"] = 100
        approved = {**review(), "user": {"login": "reviewer", "id": 200}}
        veto = {**review("CHANGES_REQUESTED", ident=2, reviewer="checker"),
                "user": {"login": "checker", "id": 300}}
        args = (str(PR), "--expect-head", HEAD)
        with patch.object(flow, "NATIVE_REVIEW_ONLY", True), patch.object(flow, "can_write", return_value=True):
            for row, expected in ((approved, "reviewed by reviewer"),
                                  (veto, "changes requested by checker")):
                self.fake.review_rows = [approved, row]
                success = row is approved
                with self.subTest(state=row["state"]):
                    self.assertIn(expected, self.merge_dry(success=success))
                    self.assertIn(expected, self.cli(pr_status, *args, success=success))
                    self.assertIn(expected, self.cli(validate_pr, *args, success=success))
        self.assertEqual(self.fake.writes, [])

    def test_approval_with_blocking_finding_cannot_merge(self):
        self.fake.review_rows[0]["body"] = "판정: 승인\n- [P2] Behavior regresses\nRef\n- [P3] evidence"
        self.assertIn("changes requested", self.merge_dry(success=False))
        self.fake.review_rows[0]["body"] = "판정: 승인\nRef\n- [P3] evidence"
        self.assertIn("Would squash", self.merge_dry())

    def test_trusted_native_red_comment_blocks_without_granting_approval(self):
        note = review("COMMENTED", ident=3, reviewer="checker")
        note["body"] = "판정: 수정 필요"
        self.fake.review_rows = [review(), note]
        self.assertIn("changes requested by checker", self.merge_dry(success=False))
        note["body"] = "판정: 승인\n2. Severity: [P1] Unsupported dependency"
        self.assertIn("changes requested by checker", self.merge_dry(success=False))
        note["body"] = "판정: 승인\nRef\n2. Severity: [P1] Existing evidence"
        self.fake.review_rows = [note]
        self.assertIn("independent", self.merge_dry(success=False))

    def test_clean_explicit_comment_clears_only_own_textual_veto(self):
        old = {**review("COMMENTED", reviewer="a"), "body": "판정: 수정 필요"}
        clean = {**review("COMMENTED", reviewer="a", ident=2),
                 "body": "리뷰: Maintainer\n판정: 승인\n지적 사항:\n- 없음"}
        b = review(reviewer="b", ident=3)
        self.fake.review_rows = [clean, b, old]
        self.assertIn("reviewed by b", self.merge_dry())
        self.fake.review_rows = [old, clean, {**b, "state": "COMMENTED", "body": "판정: 승인"}]
        self.assertIn("independent", self.merge_dry(success=False))
        native_red = review("CHANGES_REQUESTED", reviewer="a")
        self.fake.review_rows = [native_red, clean, b]
        self.assertIn("changes requested by a", self.merge_dry(success=False))
        self.fake.review_rows = [old, clean, b, {**old, "user": {"login": "c"}, "id": 4}]
        self.assertIn("changes requested by c", self.merge_dry(success=False))

    def test_contradictory_native_approval_veto_is_textual_but_cannot_grant(self):
        original = review(reviewer="a")
        contradictory = {**review(reviewer="a", ident=2),
                         "body": "판정: 승인\n- [P2] Unresolved behavior"}
        reconciled = {**review("COMMENTED", reviewer="a", ident=3), "body": "판정: 승인"}
        other = review(reviewer="b", ident=4)
        self.fake.review_rows = [original, contradictory, other]
        self.assertIn("changes requested by a", self.merge_dry(success=False))
        self.fake.review_rows.append(reconciled)
        self.assertIn("reviewed by b", self.merge_dry())
        self.fake.review_rows.remove(other)
        self.assertIn("independent", self.merge_dry(success=False))
        self.fake.review_rows = [review("CHANGES_REQUESTED", reviewer="a"), contradictory, reconciled, other]
        self.assertIn("changes requested by a", self.merge_dry(success=False))

    def test_stale_implicit_or_forged_comment_cannot_clear_textual_veto(self):
        old = {**review("COMMENTED", reviewer="a"), "body": "판정: 수정 필요"}
        b = review(reviewer="b", ident=5)
        clean = {**review("COMMENTED", reviewer="a", ident=4), "body": "판정: 승인"}
        variants = [
            {**clean, "commit_id": OTHER},
            {**clean, "body": "LGTM"},
            {**clean, "body": "Ref\nThe reviewer wrote `판정: 승인`"},
            {**clean, "author_association": "CONTRIBUTOR"},
            {**clean, "user": {"login": "stranger"}, "body": "리뷰: a\n판정: 승인"},
            {**clean, "id": 6, "submitted_at": "2026-12-17T19:00:00Z"},
        ]
        for invalid in variants:
            with self.subTest(invalid=invalid):
                self.fake.review_rows = [old, b, invalid]
                self.assertIn("changes requested by a", self.merge_dry(success=False))

    def test_suggestion_tags_are_not_p3_findings(self):
        old = {**review("COMMENTED", reviewer="a"), "body": "판정: 변경 요청"}
        b = review(reviewer="b", ident=5)
        for note in ("[P3·제안]", "[P3/suggestion]"):
            for state in ("APPROVED", "COMMENTED"):
                updated = {**review(state, reviewer="a", ident=2), "body": f"판정: 승인\n- {note} Wording"}
                self.fake.review_rows = [old, updated, b]
                self.assertIn("Would squash", self.merge_dry())
        for body in ("판정: 승인\n- [P3] Actual cleanup finding",
                     "판정: 수정 필요\n- [P3/suggestion] Wording",
                     "판정: 승인\n- [P3·제안] Wording\n- [P2] Actual finding"):
            with self.subTest(body=body):
                self.fake.review_rows = [{**review("COMMENTED", reviewer="a"), "body": body}, b]
                self.assertIn("changes requested by a", self.merge_dry(success=False))

    def test_old_green_or_wrong_run_never_substitute(self):
        self.fake.runs = [run(), run(ident=21, status="in_progress", conclusion=None)]
        self.assertIn("21 attempt 1", self.merge_dry(success=False))
        self.fake.runs = [run(event="push"), run(event="workflow_dispatch"),
                          run(ident=21, path=".github/workflows/other.yml")]
        self.assertIn("no official BE validation run", self.merge_dry(success=False))
        for wrong in (run(head=OTHER), run(branch="main"), run(workflow=9),
                      {**run(), "head_repository": {"full_name": "fork/BuilderEngine"}}):
            with self.subTest(wrong=wrong):
                self.fake.runs = [wrong]
                self.assertIn("no official BE validation run", self.merge_dry(success=False))

    def test_proof_step_alone_does_not_prove_successful_validation(self):
        exact = run()
        self.fake.runs = [exact]
        self.assertIn("Would squash", self.merge_dry())
        self.fake.jobs = [job(proof=False)]
        self.assertIn("lacks successful proof", self.merge_dry(success=False))
        self.fake.jobs = [job()]
        for bad in ("wrong-input", "skipped", "duplicate-proof"):
            with self.subTest(bad=bad):
                step = dict(job()["steps"][0])
                steps = [step]
                if bad == "wrong-input":
                    step["name"] = step["name"].replace(HEAD, OTHER)
                if bad == "skipped":
                    step["conclusion"] = "skipped"
                if bad == "duplicate-proof":
                    steps.append(dict(step))
                self.fake.jobs = [{**job(), "steps": steps}]
                self.assertIn("lacks successful proof", self.merge_dry(success=False))

    def test_validate_preview_requires_exact_approval_and_green_ci(self):
        result = self.cli(validate_pr, str(PR), "--expect-head", HEAD)
        self.assertIn("Ready:", result)
        self.assertIn("admission=independent", result)
        self.assertIn("review_record=\n", result + "\n")
        self.assertEqual(self.fake.writes, [])
        self.fake.review_rows = [review(head=OTHER)]
        self.assertIn("independent", self.cli(validate_pr, str(PR), "--expect-head", HEAD, success=False))
        self.assertEqual(self.fake.writes, [])
        self.fake.review_rows = [review()]
        self.fake.runs = [run(status="queued", conclusion=None)]
        self.assertIn("need completed/success", self.cli(validate_pr, str(PR), "--expect-head", HEAD, success=False))
        self.assertEqual(self.fake.writes, [])

    def owner_setup(self):
        account = {"login": "Minu-Park", "id": flow.OWNER_ID}
        self.fake.pr["user"] = dict(account)
        row = {**review("COMMENTED", reviewer="Minu-Park", association="OWNER"),
               "user": dict(account), "body": "판정: 승인\n\n지적 사항:\n- 없음\n\nRef\n- Coverage: All changed files.",
               "node_id": "owner-node"}
        self.fake.review_rows = [row]
        self.fake.review_node = {
            "id": "owner-node", "state": "COMMENTED", "authorAssociation": "OWNER",
            "author": {"login": "Minu-Park", "databaseId": flow.OWNER_ID},
            "commit": {"oid": HEAD}, "pullRequest": {"number": PR, "repository": {"nameWithOwner": REPO}},
            "body": row["body"], "submittedAt": row["submitted_at"], "lastEditedAt": None,
            "includesCreatedEdit": False, "isMinimized": False,
        }
        return row

    def owner_merge_setup(self, *, sole_owner_authored=True):
        row = self.owner_setup()
        if not sole_owner_authored:
            self.fake.pr["user"] = {"login": "teammate", "id": 725}
        self.fake.runs = [run()]
        self.fake.jobs = [job()]
        return row

    def test_owner_approval_supports_formal_squash_without_other_account(self):
        for user_authored in (True, False):
            with self.subTest(user_authored=user_authored):
                self.owner_merge_setup(sole_owner_authored=user_authored)
                args = (str(PR), "--expect-head", HEAD)
                actual = self.cli(validate_pr, *args)
                self.assertIn("admission=owner-approved", actual)
                self.assertIn("review_record=owner-node", actual)
                result = json.loads(self.cli(pr_status, *args, "--json"))
                self.assertEqual((result["review_mode"], result["review_record"], result["run"]),
                                 ("owner-approved", "owner-node", [20, 1]))
        self.assertEqual(self.fake.writes, [])
        self.assertIn(self.fake.result_commit, self.cli(merge_pr, str(PR), "--expect-head", HEAD))
        self.assertEqual(self.fake.writes[0][:2], ("PUT", f"pulls/{PR}/merge"))
        self.assertEqual(self.fake.writes[0][2]["sha"], HEAD)

    def test_owner_route_rejects_current_findings_edits_and_revocation(self):
        for case in ("current-p3", "hidden", "edited", "dismissed", "latest-reopened",
                     "stale-review", "wrong-node-body", "missing-node-fields"):
            with self.subTest(case=case):
                row = self.owner_merge_setup()
                if case == "current-p3":
                    row["body"] = self.fake.review_node["body"] = "판정: 승인\n지적 사항:\n- [P3·제안] Change this."
                elif case == "hidden":
                    self.fake.review_node["isMinimized"] = True
                elif case == "edited":
                    self.fake.review_node["lastEditedAt"] = "2026-12-17T20:00:01Z"
                elif case == "dismissed":
                    row["state"] = "DISMISSED"
                elif case == "latest-reopened":
                    self.fake.review_rows.append({**row, "id": row["id"] + 1, "state": "CHANGES_REQUESTED"})
                elif case == "stale-review":
                    row["commit_id"] = OTHER
                elif case == "wrong-node-body":
                    self.fake.review_node["body"] = "different body"
                elif case == "missing-node-fields":
                    self.fake.review_node.pop("lastEditedAt")
                self.merge_dry(success=False)
        self.assertEqual(self.fake.writes, [])

    def test_automatic_run_attempt_and_job_binding_rules(self):
        self.owner_merge_setup()
        self.fake.review_rows.append(review(ident=4))
        # An independent approval alongside the owner review classifies the
        # review half as independent; CI evidence is checked the same way.
        self.assertIn("reviewed by reviewer", self.merge_dry())
        for choice in ("wrong-run", "skipped", "new-pending", "wrong-workflow",
                       "duplicate-proof", "status-only"):
            with self.subTest(choice=choice):
                self.owner_merge_setup()
                if choice == "wrong-run":
                    self.fake.jobs = [job(run_id=19)]
                elif choice == "skipped":
                    self.fake.jobs = [job(conclusion="skipped")]
                elif choice == "new-pending":
                    self.fake.runs.append(run(ident=21, status="queued", conclusion=None))
                elif choice == "wrong-workflow":
                    self.fake.runs[0]["workflow_id"] = 789
                elif choice == "duplicate-proof":
                    self.fake.jobs[0]["steps"] += job()["steps"]
                elif choice == "status-only":
                    self.fake.jobs = []
                self.merge_dry(success=False)
        self.assertEqual(self.fake.writes, [])

    def test_independent_native_approval_remains_the_merge_grade_ci_route(self):
        self.owner_setup()
        self.fake.review_rows.append(review(ident=4))
        result = self.cli(validate_pr, str(PR), "--expect-head", HEAD)
        self.assertIn("admission=independent", result)
        self.assertIn("Would squash", self.merge_dry())
        self.assertFalse(self.fake.writes)
        self.assertFalse(any(call[6:7] == ("graphql",) for call in self.fake.calls))

    def test_owner_check_refuses_fake_identity_stale_review_or_unmerged_dependency(self):
        common = (str(PR), "--expect-head", HEAD)
        for party in ("reviewer", "association", "stale", "dependency"):
            with self.subTest(party=party):
                row = self.owner_setup()
                self.fake.pr["body"] = ""
                if party == "reviewer":
                    row["user"]["id"] = 999
                elif party == "association":
                    row["author_association"] = "COLLABORATOR"
                elif party == "stale":
                    row["commit_id"] = OTHER
                else:
                    self.fake.pr["body"] = "Merges after: #42"
                    self.fake.prerequisites["pulls/42"] = {**pr_state(), "number": 42}
                self.cli(validate_pr, *common, success=False)
        self.assertFalse(self.fake.writes)

    def test_owner_check_refuses_edited_or_revoked_review(self):
        args = (str(PR), "--expect-head", HEAD)
        for failure in ("edited", "unsupported", "minimized", "moved-body",
                        "dismissed", "later-comment"):
            with self.subTest(failure=failure):
                row = self.owner_setup()
                if failure == "edited":
                    self.fake.review_node["lastEditedAt"] = "2026-12-17T20:01:01Z"
                elif failure == "unsupported":
                    self.fake.review_node.pop("lastEditedAt")
                elif failure == "minimized":
                    self.fake.review_node["isMinimized"] = True
                elif failure == "moved-body":
                    self.fake.review_node["body"] = "changed between reads"
                elif failure == "dismissed":
                    row["state"] = "DISMISSED"
                elif failure == "later-comment":
                    self.fake.review_rows.append({**row, "id": 3, "body": "Not approved yet.",
                                                  "submitted_at": "2026-12-17T20:00:59Z"})
                self.cli(validate_pr, *args, success=False)
        self.assertFalse(self.fake.writes)


    def test_owner_check_ref_cannot_conceal_current_findings(self):
        verdict = "판정: 승인\n"
        empty = "지적 사항:\n- 없음\n"
        historical = "- 이전 지적 처리: `123abcd`의 `[P3·제안]` 해결됨 — 테스트 추가\n"
        ref = "Ref:\n" + historical
        bodies = {
            "approval alone omits explicit empty findings": "",
            "empty heading omits explicit outcome": "지적 사항:",
            "ref without findings": ref,
            "ref without empty declaration": "지적 사항:\n" + ref,
            "current advisory before ref": empty + "- [P3·제안] Fix this now\n" + ref,
            "current finding inside findings": "지적 사항:\n- Fix invalid output\n" + ref,
            "current advisory after ref": empty + ref + "- [P3·제안] Fix this now",
            "current tagged prose after ref": empty + ref + "- New [P1] crash",
            "unresolved historical tag": empty + ref.replace("해결됨", "미해결"),
            "extra advisory same line": empty + ref.rstrip() + " [P3] Not fixed",
            "untagged actionable bullet": empty + ref + "- The cache drops the last item. Fix it.",
            "untagged indented continuation": empty + ref + "  This is still broken; add a fix.",
            "untagged standalone continuation": empty + ref + "Current data loss requires a fix.",
            "untagged after valid metadata": empty + ref + "- 검토 범위: `tests/example.cpp`\n"
            "Please fix the unreleased lock.",
            "unlabelled HTML context": "<div>\n" + empty + ref + "</div>",
            "hidden HTML context": '<span style="display:none">\n' + empty + ref + "</span>",
            "second verdict": empty + ref + "판정: 승인",
            "second ref": empty + ref + "Ref:\n" + historical,
            "second findings section": empty + ref + "## Findings:\n- New broken output",
            "list findings section": empty + ref + "- Findings: new issue",
            "fenced section": empty + "```text\n" + ref + "```",
            "hidden reference": empty + "<!--\n" + ref + "-->",
            "hidden empty finding": "지적 사항:\n<!--\n- 없음\n-->\n" + ref,
            "quoted reference": empty + "> Ref:\n" + historical,
            "indented reference": empty + "    Ref:\n" + historical,
            "malformed reference": empty + "Ref: still needs work\n" + historical,
        }
        for case, body in bodies.items():
            with self.subTest(case=case):
                self.assertFalse(flow.clean_owner_comment(verdict + body))
        self.assertTrue(flow.clean_owner_comment(
            verdict + "Findings: none\n## Ref\n- Previously resolved: [P2] add test coverage"))
        self.assertTrue(flow.clean_owner_comment(
            verdict + empty + "Ref\n- 이전 [P3·제안] 해결 확인: 테스트 추가.\n"
            "- 깊이 등급 (B) 후속 리뷰: `1234abc..5678def` 확인.\n"
            "- 별도 스킬·probe·직접 빌드/테스트 미실행(수동 CI 미트리거)."))
        self.assertTrue(flow.clean_owner_comment(
            verdict + "지적 사항: 없음\nRef:\n- 검토 범위: `tests/example.cpp`"))

    def test_native_owner_review_accepts_first_review_evidence(self):
        body = (
            "판정: 승인\n\n"
            "**✅ 리뷰 결과 (fe76f348, pr-opened)**\n"
            "리뷰: Reviewer (Grok Bot)\n\n"
            "지적 사항:\n- 없음\n\n"
            "Ref:\n"
            "- 깊이 등급: (A) pr-opened 전체 리뷰 (`runtime.hpp`, `runtime.cpp` "
            "`Runtime::loadLibrary`/`releaseCurrentLibrary`/`getParameter`/`setParameter`, "
            "`parameter_parser.cpp`, `tests/engine/runtime_tests.cpp` 전체 관련 경로 대조).\n"
            "- 스킬/probe: 별도 interrogate/blast-radius/probe 미실행"
            "(동시성·수명·ABI 변경 없음, 코드상 반례 의심 없음).\n"
            "- 직접 빌드·테스트 미실행(PR 본문의 macOS `BuilderEngineRuntimeTests` 1/1 통과 기록과 코드·테스트 로직 대조로 판단)."
        )
        self.assertTrue(flow.clean_owner_comment(body))
        row = self.owner_setup()
        row["body"] = body
        self.fake.review_node["body"] = body
        self.assertEqual(flow.validation_review(self.fake.pr).mode, "owner-approved")
        for field, invalid in (("commit_id", "0" * 40), ("author_association", "MEMBER")):
            original = row[field]
            row[field] = invalid
            with self.assertRaises(flow.Refused):
                flow.validation_review(self.fake.pr)
            row[field] = original
        self.fake.review_node["lastEditedAt"] = "2026-01-01T00:00:00Z"
        with self.assertRaisesRegex(flow.Refused, "unedited"):
            flow.validation_review(self.fake.pr)
        for rejected in (
            body.replace("지적 사항:\n- 없음", "지적 사항:\n- 확인 필요"),
            body.replace("Ref:", "Ref: unresolved"),
            body + "\n- [P2] current finding",
            body + "\nAdditional work required.",
        ):
            self.assertFalse(flow.clean_owner_comment(rejected))

    def test_native_owner_review_accepts_lifecycle_reference_code(self):
        body = (
            "판정: 승인\n\n지적 사항:\n- 없음\n\nRef:\n"
            "- 깊이 등급: (A) pr-opened 전체 리뷰.\n"
            "- 수명·재진입 점검: `QPointer<ScriptEditorModel> alive` + "
            "`qScopeGuard`로 재진입과 문서 수명 확인.\n"
            "- 직접 빌드·테스트 미실행(diff 및 코드 검토)."
        )
        row = self.owner_setup()
        row["body"] = body
        self.fake.review_node["body"] = body
        self.assertEqual(flow.validation_review(self.fake.pr).mode, "owner-approved")
        for rejected in (
            body.replace("`QPointer<ScriptEditorModel> alive`", "QPointer<ScriptEditorModel> alive"),
            body.replace("`QPointer<ScriptEditorModel> alive`", "<span hidden>evidence</span>"),
            body.replace("`qScopeGuard`", "<!-- hidden -->"),
            body.replace("`qScopeGuard`", "[P2] unresolved"),
            body.replace("`qScopeGuard`", "[scope](https://example.org/scope)"),
            body.replace("`qScopeGuard`", "<https://example.org/scope>"),
            body + "\n- 제안: unresolved",
            body.replace("- 깊이 등급: (A) pr-opened 전체 리뷰.",
                         "- 깊이 등급: (A) pr-opened 전체 리뷰. `미완성"),
            body.replace(" + `qScopeGuard`로", " + `qScopeGuard로"),
            body.replace(" + `qScopeGuard`로", " + ``qScopeGuard``로"),
        ):
            self.assertFalse(flow.clean_owner_comment(rejected))

    def test_followup_review_history_receipt_is_structured(self):
        prefix = "판정: 승인\n\n지적 사항:\n- 없음\n\nRef:\n"
        receipt = "- 이전 항목 처리: 직전 승인 리뷰(`fe76f348`) 이후 남은 지적 없음."
        depth = "- 깊이 등급: (B) 후속 push 리뷰(`fe76f348..a4f2077a` 비교 및 PR 전체 diff 재확인)."
        verification = "- 직접 빌드·테스트 미실행(코드 변경 없는 `main` 머지 커밋)."
        accepted = "\n".join((prefix + receipt, depth, verification))
        self.assertTrue(flow.clean_owner_comment(accepted))
        for rejection in (
            accepted.replace("남은 지적 없음", "남은 지적 있음"),
            accepted.replace("fe76f348", "unknown", 1),
            accepted.replace(receipt, receipt + " 다만 수정 필요."),
            accepted.replace(receipt, receipt + " [P2] 열린 문제"),
            accepted.replace(receipt, "<!-- " + receipt + " -->"),
            accepted + "\n판정: 수정 필요",
            accepted.replace("지적 사항:\n- 없음", "지적 사항:\n- 다시 검토 필요"),
        ):
            self.assertFalse(flow.clean_owner_comment(rejection))
        row = self.owner_setup()
        row["body"] = accepted
        self.fake.review_node["body"] = accepted
        self.assertEqual(flow.validation_review(self.fake.pr).mode, "owner-approved")

    def test_owner_check_rejects_advisories_and_other_trusted_vetoes(self):
        args = (str(PR), "--expect-head", HEAD)
        for line in ("- [P3·제안] tighten this", "- [P3/suggestion] clarify", "Ref\n- [P3] zero findings",
                     "- P3·제안 refine", "지적 사항:\n- this requires fixing", "Suggestions: polish",
                     "판정: 승인", "판정: 수정 필요"):
            with self.subTest(line=line):
                row = self.owner_setup()
                row["body"] = "판정: 승인\n" + line
                self.fake.review_node["body"] = row["body"]
                self.cli(validate_pr, *args, success=False)
        self.owner_setup()
        self.fake.review_rows.append(review("CHANGES_REQUESTED", ident=4))
        self.assertIn("changes requested", self.cli(validate_pr, *args, success=False))
        self.assertFalse(self.fake.writes)


    def test_ci_proof_base_must_be_in_head(self):
        common = (str(PR), "--expect-head", HEAD)
        self.fake.absent_ancestor_pairs.add((BASE, HEAD))
        self.assertIn("not an ancestor", self.cli(validate_pr, *common, success=False))
        self.assertEqual(self.fake.writes, [])
        self.fake.absent_ancestor_pairs.clear()
        self.assertIn("Ready:", self.cli(validate_pr, *common))

    def test_previous_base_requires_same_tested_tree_and_validation_policy(self):
        self.fake.common_base = OTHER
        self.fake.jobs[0]["steps"][0]["name"] = (
            f"Verified BE PR #{PR} head {HEAD} base {OTHER}")
        self.assertIn("Would squash", self.merge_dry())
        self.assertFalse(self.fake.writes)
        self.fake.prospective_tree = "f" * 40
        self.assertIn("changes the CI-tested inputs", self.merge_dry(success=False))
        self.fake.prospective_tree = TREE
        self.fake.validation_policy_changes = ".github/workflows/validation.yml\0"
        self.assertIn("validation policy changed", self.merge_dry(success=False))
        self.fake.validation_policy_changes = ""
        self.fake.merge_conflict = True
        self.assertIn("prospective squash conflicts", self.merge_dry(success=False))
        self.fake.merge_conflict = False
        self.fake.absent_ancestor_pairs.add((OTHER, BASE))
        self.assertIn("not an ancestor of current main", self.merge_dry(success=False))

    def test_validation_preview_distinguishes_tested_and_current_merge_base(self):
        args = (str(PR), "--expect-head", HEAD)
        output = self.cli(validate_pr, *args)
        self.assertIn(f"tested_base={BASE}", output)
        self.assertIn(f"current_main={BASE}", output)
        self.fake.common_base = OTHER
        self.fake.jobs[0]["steps"][0]["name"] = f"Verified BE PR #{PR} head {HEAD} base {OTHER}"
        output = self.cli(validate_pr, *args)
        self.assertIn(f"tested_base={OTHER}", output)
        self.assertIn(f"current_main={BASE}", output)
        self.assertNotIn(f"tested_base={BASE}", output)
        self.assertFalse(self.fake.writes)

    def test_rerun_of_same_head_is_accepted_and_newer_run_supersedes(self):
        self.fake.runs = [run(ident=19), run(attempt=2)]
        self.fake.jobs = [job(attempt=2)]
        self.assertIn("CI run 20 attempt 2", self.merge_dry())
        self.fake.runs.append(run(ident=21))
        self.fake.jobs = [job(run_id=21)]
        self.assertIn("CI run 21 attempt 1", self.merge_dry())
        self.assertEqual(self.fake.writes, [])

    def test_merge_gate_must_match_current_trusted_main(self):
        self.fake.trusted_tools = False
        self.assertIn("tool differs from current main", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_job_filtered_on_exact_attempt_and_run(self):
        self.assertIn("attempt 1", self.merge_dry())
        self.assertTrue(any("repos/" + REPO + "/actions/runs/20/attempts/1/jobs" in call for call in self.fake.calls))
        for invalid_jobs in ([job(conclusion="skipped")], [job(head=BASE)],
                             [job(run_id=19)], [job(), job()], [job(attempt=2)], []):
            with self.subTest(invalid_jobs=invalid_jobs):
                self.fake.jobs = invalid_jobs
                self.assertIn("one successful", self.merge_dry(success=False))

    def test_handled_api_failure_is_not_a_pass(self):
        with patch.object(flow, "api", side_effect=flow.Refused("GitHub request denied")):
            self.assertIn("denied", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_merge_uses_atomic_head_squash_and_clean_message(self):
        result = self.cli(merge_pr, str(PR), "--expect-head", HEAD)
        self.assertIn(self.fake.result_commit, result)
        self.assertIn("no longer exists", result)
        self.assertEqual(self.fake.writes, [
            ("PUT", f"pulls/{PR}/merge", {
                "sha": HEAD, "merge_method": "squash", "commit_title": f"Example change (#{PR})",
                "commit_message": "Refs #4\nCloses #8",
            }),
        ])
        self.assertGreaterEqual(self.fake.pr_get_count, 2)

    def test_changes_between_plan_and_commit_refuse(self):
        plan = flow.eligibility(PR)
        self.fake.review_rows = [review("CHANGES_REQUESTED")]
        with self.assertRaisesRegex(flow.Refused, "changes requested"):
            flow.squash(plan)
        self.assertEqual(self.fake.writes, [])

    def test_mismatched_merged_tree_stops_release(self):
        self.fake.merged_tree = OTHER
        self.assertIn("do not tag", self.cli(merge_pr, str(PR), "--expect-head", HEAD, success=False))
        self.assertEqual(len(self.fake.writes), 1)


    def test_unmerged_or_invalid_dependency_blocks(self):
        self.fake.pr["body"] = "Merges after: #88"
        target = {"ref": "main", "repo": {"full_name": REPO}}
        self.fake.prerequisites["pulls/88"] = {"number": 88, "state": "closed", "base": target, "merged_at": None}
        self.assertIn("prerequisite PR #88", self.merge_dry(success=False))
        done = self.fake.prerequisites["pulls/88"]
        done.update(merged_at="2026-12-17T22:00:00Z", merge_commit_sha=OTHER)
        self.fake.absent_ancestor_pairs.add((OTHER, BASE))
        self.assertIn("absent from validated main", self.merge_dry(success=False))
        self.fake.absent_ancestor_pairs.clear()
        self.assertIn("Would squash", self.merge_dry())
        self.fake.pr["body"] = "Merges after: example.invalid/pull/88"
        self.assertIn("same-repository", self.merge_dry(success=False))
        self.fake.pr["body"] = f"Depends on: #{PR}"
        self.assertIn("itself", self.merge_dry(success=False))

    def test_self_red_native_review_still_blocks_others(self):
        note = review("COMMENTED", ident=3, reviewer="pr-author")
        note["body"] = "판정: 변경 요청"
        self.fake.review_rows = [review(), note]
        self.assertIn("changes requested by pr-author", self.merge_dry(success=False))

    def test_metadata_and_ai_attribution_gates(self):
        self.fake.pr["body"] = "Generated with Codex"
        self.assertIn("AI-tool attribution", self.merge_dry(success=False))
        self.fake.pr["body"] = "Plain description"
        self.fake.message = "Change\n\nCo-authored-by: Codex <dev@example.com>"
        self.assertIn("AI-tool attribution", self.merge_dry(success=False))
        self.fake.message = "Change"
        self.fake.author = "dot"
        self.assertIn("AI-tool Git identity", self.merge_dry(success=False))

    def test_delegator_required_for_policy_versions_and_ownership_not_docs(self):
        self.fake.changed_paths = [".github/workflows/validation.yml"]
        self.assertIn("CI or merge-policy changes", self.merge_dry(success=False))
        self.fake.changed_paths = [".github/CODEOWNERS"]
        self.assertIn("ownership changes", self.merge_dry(success=False))
        self.fake.changed_paths = ["docs/development.md"]
        self.fake.version = "0.1.1"
        self.assertIn("release/version", self.merge_dry(success=False))
        self.fake.version = "0.1.0"
        self.assertIn("Would squash", self.merge_dry())

    def test_status_read_only_and_execute_requires_saved_head(self):
        data = self.cli(pr_status, str(PR), "--json")
        self.assertEqual(json.loads(data)["head"], HEAD)
        self.assertIn("requires --expect-head", self.cli(merge_pr, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_verified_branch_retention_does_not_delete(self):
        self.fake.cleanup = False
        result = self.cli(merge_pr, str(PR), "--expect-head", HEAD)
        self.assertIn("no deletion attempted", result)
        self.assertEqual(len(self.fake.writes), 1)


if __name__ == "__main__":
    unittest.main()

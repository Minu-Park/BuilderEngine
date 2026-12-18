"""Exercise the path selector and the production verdict shell on a hosted runner."""

import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest.mock import patch

from be_documentation_policy import check_markdown, markdown_anchors
from be_validation_plan import classify, plan

BASE = "a" * 40
HEAD = "b" * 40
OTHER = "c" * 40
PLANNER = Path(__file__).with_name("be_validation_plan.py").resolve()
WORKFLOW = Path(__file__).resolve().parent.parent / "workflows" / "validation.yml"


def raw(path, status=b"M", old_mode=b"100644", new_mode=b"100644"):
    return b":" + b" ".join([old_mode, new_mode, b"abc1234", b"bcd1234", status]) + b"\0" + path + b"\0"


class ScopeTests(unittest.TestCase):
    def test_only_known_regular_markdown_is_docs(self):
        self.assertEqual(classify(raw(b"README.md") + raw(b"docs/a/Guide.md", b"A", b"000000")), "docs")

    def test_other_changes_are_full(self):
        for diff in (
            b"", b"malformed\0", raw(b"docs/a.md")[:-1], raw(b"src/a.md"),
            raw(b"docs/AGENTS.md"), raw(b"docs/data.json"), raw(b"AGENTS.md"),
            raw(b".github/workflows/validation.yml"), raw(b"tools/git/push.py"),
            raw(b"docs/a.md", b"D", new_mode=b"000000"),
            raw(b"docs/a.md", b"T", new_mode=b"120000"), raw(b"docs/a.md", new_mode=b"100755"),
            raw(b"docs/a.md") + raw(b"new/unmapped.path"),
        ):
            with self.subTest(diff=diff):
                self.assertEqual(classify(diff), "full")

    def test_missing_comparison_loads_all_lanes(self):
        with patch("be_validation_plan.git", side_effect=[HEAD.encode(), subprocess.CalledProcessError(1, ["git"])]):
            self.assertEqual(plan(BASE, HEAD)[0], "full")

    def test_wrong_or_invalid_checkout_is_not_validation(self):
        with patch("be_validation_plan.git", return_value=BASE.encode()):
            with self.assertRaises(ValueError):
                plan(BASE, HEAD)
        with patch("be_validation_plan.git", side_effect=AssertionError("must not invoke Git")):
            with self.assertRaises(ValueError):
                plan("--not-a-sha", HEAD)

    def test_real_git_cli_binds_revisions_and_keeps_rename_full(self):
        def run(*args):
            return subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True).stdout.strip()

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            run("init", "--quiet")
            run("config", "user.name", "Test")
            run("config", "user.email", "test@example.invalid")
            (repo / "src").mkdir()
            (repo / "docs").mkdir()
            (repo / "src" / "doc.md").write_text("not under docs in the base\n")
            run("add", ".")
            run("commit", "--quiet", "-m", "base")
            base = run("rev-parse", "HEAD")
            run("mv", "src/doc.md", "docs/doc.md")
            run("commit", "--quiet", "-m", "rename")
            head = run("rev-parse", "HEAD")
            def run_planner(want_scope, event_base, event_head):
                output = repo / "output"
                output.write_text("")
                result = subprocess.run(
                    [sys.executable, "-B", str(PLANNER)], cwd=repo,
                    env={**os.environ, "BE_VALIDATION_BASE": event_base.decode(),
                         "BE_VALIDATION_HEAD": event_head.decode(), "GITHUB_OUTPUT": str(output)},
                    capture_output=True, text=True,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(
                    output.read_text().splitlines(),
                    [f"scope={want_scope}", f"head_sha={event_head.decode()}", f"base_sha={event_base.decode()}"],
                )

            run_planner("full", base, head)
            (repo / "docs" / "doc.md").write_text("under docs in both revisions now\n")
            run("add", "docs/doc.md")
            run("commit", "--quiet", "-m", "edit doc")
            next_head = run("rev-parse", "HEAD")
            run_planner("docs", head, next_head)
            run_planner("full", BASE.encode(), next_head)

            for prefix in ("```inline```\n", "```html\n<!-- literal\n```\n", "`<!--` inline\n"):
                with self.subTest(prefix=prefix):
                    run("reset", "--hard", next_head.decode())
                    (repo / "docs" / "doc.md").write_text(prefix + "[untracked link](target.md)\n")
                    (repo / "docs" / "target.md").write_text("Not in tested commit.\n")
                    run("add", "docs/doc.md")
                    run("commit", "--quiet", "-m", "broken docs")
                    broken_head = run("rev-parse", "HEAD")
                    (repo / "output").write_text("")
                    result = subprocess.run(
                        [sys.executable, "-B", str(PLANNER)], cwd=repo,
                        env={**os.environ, "BE_VALIDATION_BASE": next_head.decode(),
                             "BE_VALIDATION_HEAD": broken_head.decode(), "GITHUB_OUTPUT": str(repo / "output")},
                        capture_output=True, text=True,
                    )
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("missing tracked link target", result.stderr)
                    self.assertEqual((repo / "output").read_text(), "")


    def test_inbound_links_on_unchanged_sources_use_the_exact_head(self):
        def run(*args: str) -> str:
            return subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True, text=True).stdout.strip()

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            run("init", "--quiet")
            run("config", "user.name", "Test")
            run("config", "user.email", "test@example.invalid")
            (repo / "README.md").write_text("[part](guide.md#kept-heading)\n")
            (repo / "guide.md").write_text("## Kept heading\n")
            run("add", ".")
            run("commit", "--quiet", "-m", "base")
            base = run("rev-parse", "HEAD")

            for mode, failure in (
                ("heading", "missing Markdown anchor"),
                ("delete", "missing tracked link target"),
                ("rename", "missing tracked link target"),
                ("preserve", None),
            ):
                with self.subTest(mode=mode):
                    run("reset", "--hard", base)
                    if mode == "delete":
                        run("rm", "guide.md")
                    elif mode == "rename":
                        run("mv", "guide.md", "new-guide.md")
                    else:
                        replacement = "## Another heading\n"
                        if mode == "preserve":
                            replacement += '<a name="kept-heading"></a>\n'
                        (repo / "guide.md").write_text(replacement)
                    run("add", "-A")
                    run("commit", "--quiet", "-m", mode)
                    head = run("rev-parse", "HEAD")
                    # A local untracked/dirty repair cannot make the tested commit pass.
                    (repo / "guide.md").write_text("## Kept heading\n")
                    result = subprocess.run(
                        [sys.executable, "-B", str(PLANNER)], cwd=repo,
                        env={**os.environ, "BE_VALIDATION_BASE": base, "BE_VALIDATION_HEAD": head,
                             "GITHUB_OUTPUT": str(repo / "output")},
                        capture_output=True, text=True,
                    )
                    if failure:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("'README.md':1", result.stderr)
                        self.assertIn(failure, result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    (repo / "output").unlink(missing_ok=True)


class DocumentationTests(unittest.TestCase):
    def test_valid_local_links_and_examples(self):
        links = b"""[guide](Other.md#title)
[spaced](<Sub Dir/file.md>)
[guide][guide-ref]
[guide-ref]: ../README.md "README"
[external](https://example.invalid/no-network)
[anchor](#inside)
## Inside
`[example](ignore-inline.md)`
```markdown
[example](ignore-fenced.md)
""" + b"<" * 7 + b" example content\n```\n"
        targets = {"docs/Guide.md", "docs/Other.md", "docs/Sub Dir/file.md", "README.md"}
        check_markdown("docs/Guide.md", links, targets.__contains__,
                       lambda p: markdown_anchors(links) if p == "docs/Guide.md" else {"title"})

    def test_broken_or_invalid_docs_rejected(self):
        for data, reason in (
            (b"[missing](Missing.md)\n", "missing tracked"),
            (b"[outside](../../outside.md)\n", "escapes repository"),
            (b"[outside](..%2f..%2foutside.md)\n", "escapes repository"),
            (b"not utf-8\xff\n", "not UTF-8"),
            (b"contains\0nul\n", "contains a NUL"),
            (b"<<<<<<< HEAD\n", "unresolved merge conflict"),
            (b"no newline", "without a newline"),
        ):
            with self.subTest(data=data):
                with self.assertRaisesRegex(ValueError, reason):
                    check_markdown("docs/Guide.md", data, lambda _: False, lambda _: set())


    def test_heading_slug_duplicates_formatting_and_explicit_anchors(self):
        source = """# RGB & VTK
## The _engine_  contract
## The _engine_  contract
## Render_Options
## Section 1 <em>point</em>
## Theta Θ
Simple setext
-------------
<a name="stable-contract"></a>
<a id='manual-id'></a>
<a data-id="not-an-anchor" title="id='also-not-an-anchor'"></a>
<!-- <a name="not-rendered"></a> -->
```
# ignored
```
""".encode()
        self.assertEqual(markdown_anchors(source), {
            "rgb--vtk", "the-engine--contract", "the-engine--contract-1", "render_options",
            "section-1-point", "theta-θ", "simple-setext", "stable-contract", "manual-id",
        })

    def test_fragment_targets_are_checked_without_external_or_non_markdown_fragments(self):
        source = (
            b"## Same heading\n"
            b"[same](#same-heading)\n[other](Other.md#repeat-1)\n"
            b"[explicit](Other.md#manual)\n[line](code.py#L50)\n"
            b"[external](https://example.invalid/Other.md#does-not-exist)\n"
        )
        target = b'## Repeat\n## Repeat\n<a id="manual"></a>\n'
        anchors = {
            "docs/Guide.md": markdown_anchors(source),
            "docs/Other.md": markdown_anchors(target),
        }
        tracked = {"docs/Guide.md", "docs/Other.md", "docs/code.py"}.__contains__
        check_markdown("docs/Guide.md", source, tracked, anchors.__getitem__)
        for link in (b"[broken](#bad)\n", b"[old](Other.md#repeat-2)\n"):
            with self.subTest(link=link):
                with self.assertRaisesRegex(ValueError, "missing Markdown anchor"):
                    check_markdown("docs/Guide.md", source + link, tracked, anchors.__getitem__)


    def test_leading_backtick_span_does_not_hide_document_content(self):
        opening = b"  ```inline```\n"
        path = "docs/Guide.md"
        heading = b"## Visible section\n"
        self.assertEqual(markdown_anchors(opening + heading), {"visible-section"})
        for bad, message in (
            (b"[broken](#missing-section)\n", "missing Markdown anchor"),
            (b"[broken](missing.md)\n", "missing tracked link target"),
            (b"<<<<<<< HEAD\n", "unresolved merge conflict"),
        ):
            with self.subTest(bad=bad):
                data = opening + heading + bad
                with self.assertRaisesRegex(ValueError, message):
                    check_markdown(path, data, lambda item: item == path, lambda _: markdown_anchors(data))

    def test_real_fences_keep_invalid_closers_as_literal_content(self):
        path = "docs/Guide.md"
        data = (
            "   ````python\n"
            "```\n"               # Shorter than opening fence.
            "~~~\n"               # Wrong fence marker.
            "````text\n"           # Non-whitespace after closing marker.
            "````\u00a0\n"         # Non-ASCII whitespace is not a closing suffix.
            "[ignored](missing.md)\n"
            "## Ignored backtick heading\n"
            "   ````` \t\n"       # Longer same marker, ASCII trailing whitespace.
            "~~~ info`with`ticks\n"  # Tilde opener info may contain backticks.
            "[ignored](missing.md)\n"
            "## Ignored tilde heading\n"
            "~~~\t\n"
            "## Visible heading\n"
            "[visible](#visible-heading)\n"
        ).encode("utf-8")
        self.assertEqual(markdown_anchors(data), {"visible-heading"})
        check_markdown(path, data, lambda item: item == path, lambda _: markdown_anchors(data))


    def test_code_comments_are_literal_but_real_multiline_comments_hide_markup(self):
        path = "docs/Guide.md"
        for prefix in (b"```html\n<!-- fenced sample\n```\n", b"`<!--` inline example\n"):
            with self.subTest(prefix=prefix):
                data = prefix + b"## Visible\n[broken](missing.md)\n"
                self.assertEqual(markdown_anchors(data), {"visible"})
                with self.assertRaisesRegex(ValueError, "missing tracked link target"):
                    check_markdown(path, data, lambda item: item == path, lambda _: markdown_anchors(data))

        real = (
            b"<!-- real multiline comment\n"
            b"```html\n## Hidden\n[ignored](missing.md)\n"
            b"-->\n"
            b"## Visible\n"
            b"<!-- inline -->[visible](#visible)\n"
        )
        self.assertEqual(markdown_anchors(real), {"visible"})
        check_markdown(path, real, lambda item: item == path, lambda _: markdown_anchors(real))


def step_shell(name):
    workflow = WORKFLOW.read_text(encoding="utf-8")
    block = workflow.split(f"- name: {name}\n", 1)[1]
    body = block.split("        run: |\n", 1)[1]
    body = re.split(r"\n      - |\n  [a-z][a-z-]*:\n", body, maxsplit=1)[0]
    return textwrap.dedent(body)


def workflow_jobs(text):
    return dict(re.findall(r"(?ms)^  ([a-z][a-z-]*):\n(.*?)(?=^  [a-z][a-z-]*:\n|\Z)",
                           text.split("\njobs:\n", 1)[1]))


class PlanStepTests(unittest.TestCase):
    def invoke(self, cwd, **overrides):
        shell = step_shell("Check changed Markdown and select validation lanes")
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            mock = home / "python3"
            mock.write_text('#!/bin/bash\nprintf "base=%s\\nhead=%s\\npr=%s\\n" '
                            '"$BE_VALIDATION_BASE" "$BE_VALIDATION_HEAD" "$BE_VALIDATION_PR" > "$CAPTURE"\n')
            mock.chmod(0o700)
            capture = home / "capture"
            output = home / "output"
            output.write_text("")
            env = {
                **os.environ, "PATH": str(home) + os.pathsep + os.environ["PATH"],
                "GITHUB_EVENT_NAME": "pull_request",
                "BE_VALIDATION_HEAD": HEAD, "BE_VALIDATION_BASE": BASE, "BE_VALIDATION_PR": "35",
                "CAPTURE": str(capture), "GITHUB_OUTPUT": str(output),
                **overrides,
            }
            result = subprocess.run(["bash", "-e", "-o", "pipefail", "-c", shell],
                                    cwd=cwd, env=env, capture_output=True, text=True)
            captured = dict(line.split("=", 1) for line in capture.read_text().splitlines()) if capture.exists() else {}
            return result, captured, output.read_text().splitlines()

    def test_pull_request_plan_binds_event_head_base_and_pr(self):
        result, captured, output = self.invoke(".")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(captured, {"base": BASE, "head": HEAD, "pr": "35"})
        self.assertIn("pr=35", output)

    def test_push_plan_uses_parent_as_base(self):
        def run(*args):
            return subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True, text=True).stdout.strip()

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            run("init", "--quiet")
            run("config", "user.name", "Test")
            run("config", "user.email", "test@example.invalid")
            (repo / "file.txt").write_text("one\n")
            run("add", ".")
            run("commit", "--quiet", "-m", "one")
            parent = run("rev-parse", "HEAD")
            (repo / "file.txt").write_text("two\n")
            run("add", ".")
            run("commit", "--quiet", "-m", "two")
            head = run("rev-parse", "HEAD")
            result, captured, _ = self.invoke(repo, GITHUB_EVENT_NAME="push",
                                              BE_VALIDATION_HEAD=head, BE_VALIDATION_BASE="", BE_VALIDATION_PR="")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(captured, {"base": parent, "head": head, "pr": ""})


class AutomaticTriggerTests(unittest.TestCase):
    def test_automatic_triggers_permissions_concurrency_and_no_secrets(self):
        text = WORKFLOW.read_text(encoding="utf-8")
        self.assertIn("  pull_request:\n    types: [opened, synchronize, reopened, ready_for_review]\n", text)
        self.assertIn("  push:\n    branches: [main]\n", text)
        self.assertNotIn("pull_request_target", text)
        self.assertNotRegex(text, r"(?m)^  workflow_dispatch:")
        self.assertIn("\npermissions:\n  contents: read\n", text)
        self.assertIn("group: be-validation-${{ github.event.pull_request.number || github.ref }}", text)
        self.assertIn("cancel-in-progress: true", text)
        self.assertNotIn("secrets.", text)
        jobs = workflow_jobs(text)
        self.assertEqual(set(jobs), {"plan", "status-pending", "headless", "validation", "status-result"})
        self.assertIn("!github.event.pull_request.draft", jobs["plan"])
        publishers = {name for name, job in jobs.items() if "statuses: write" in job}
        self.assertEqual(publishers, {"status-pending", "status-result"})
        self.assertEqual(re.findall(r"(?m)^\s+([a-z-]+):\s*write\s*$", text), ["statuses", "statuses"])
        self.assertEqual(text.count("uses: ./.github/workflows/be-headless.yml"), 1)
        self.assertNotIn("admission", text)
        headless = WORKFLOW.with_name("be-headless.yml").read_text(encoding="utf-8")
        self.assertIn("\non:\n  workflow_call:\n", headless)
        self.assertNotRegex(headless, r"(?m)^  (?:push|pull_request|pull_request_target|workflow_dispatch):")
        self.assertNotIn("\nconcurrency:", headless)
        self.assertNotIn("secrets.", headless)
        self.assertIn("\npermissions:\n  contents: read\n", headless)

    def test_status_publisher_only_uses_plan_outputs_and_candidate_tree(self):
        caller = WORKFLOW.read_text(encoding="utf-8")
        publish = WORKFLOW.with_name("be-validation-status.yml").read_text(encoding="utf-8")
        self.assertIn("\n  status-pending:\n    needs: plan\n"
                      "    if: ${{ github.event_name == 'pull_request' && needs.plan.result == 'success' }}\n", caller)
        self.assertIn("\n  status-result:\n    needs: [plan, status-pending, validation]\n"
                      "    if: ${{ always() && github.event_name == 'pull_request' && needs.plan.result == 'success' }}\n",
                      caller)
        for name, value in (("pr", "pr"), ("head", "head_sha"), ("base", "base_sha")):
            self.assertEqual(caller.count(f"      {name}: ${{{{ needs.plan.outputs.{value} }}}}"), 2)
        self.assertIn("      result: ${{ needs.validation.result }}", caller)
        self.assertIn("      result: pending", caller)
        self.assertIn("\non:\n  workflow_call:\n", publish)
        self.assertNotRegex(publish, r"(?m)^  (?:push|pull_request|pull_request_target|workflow_dispatch):")
        # The automatic model checks out the candidate head (the base tree
        # may not contain the publisher yet); the script re-verifies the
        # binding through the API and the status is display-only.
        self.assertIn("ref: ${{ inputs.head }}", publish)
        self.assertNotIn("ref: ${{ inputs.base }}", publish)
        self.assertIn("persist-credentials: false", publish)
        self.assertNotIn("admission", publish)
        self.assertEqual(re.findall(r"(?m)^\s+([a-z-]+):\s*write\s*$", publish), ["statuses"])
        self.assertIn("continue-on-error: true", publish)


class VerdictTests(unittest.TestCase):
    def verdict(self, **overrides):
        shell = step_shell("Require all planned validation lanes")
        env = {
            **os.environ, "GITHUB_EVENT_NAME": "pull_request",
            "PLAN_RESULT": "success", "PLAN_SCOPE": "full",
            "EXPECTED_PR": "35", "TESTED_PR": "35",
            "EXPECTED_HEAD": HEAD, "TESTED_HEAD": HEAD,
            "EXPECTED_BASE": BASE, "TESTED_BASE": BASE,
            "HEADLESS": "success",
            **overrides,
        }
        return subprocess.run(["bash", "-e", "-o", "pipefail", "-c", shell],
                              env=env, capture_output=True, text=True)

    def test_proof_steps_bind_pr_and_push_heads_after_the_gate(self):
        lines = WORKFLOW.read_text(encoding="utf-8").splitlines()
        gate = "      - name: Require all planned validation lanes"
        pr_proof = ("      - name: 'Verified BE PR #${{ needs.plan.outputs.pr }} head "
                    "${{ needs.plan.outputs.head_sha }} base ${{ needs.plan.outputs.base_sha }}'")
        push_proof = ("      - name: 'Verified BE push head ${{ needs.plan.outputs.head_sha }} "
                      "base ${{ needs.plan.outputs.base_sha }}'")
        self.assertIn(pr_proof, lines)
        self.assertIn(push_proof, lines)
        self.assertGreater(lines.index(pr_proof), lines.index(gate))
        self.assertGreater(lines.index(push_proof), lines.index(gate))
        self.assertEqual(lines[lines.index(pr_proof) + 1].strip(), "if: github.event_name == 'pull_request'")
        self.assertEqual(lines[lines.index(push_proof) + 1].strip(), "if: github.event_name == 'push'")

    def test_scope_result_pairs(self):
        self.assertEqual(self.verdict().returncode, 0)
        self.assertEqual(self.verdict(PLAN_SCOPE="docs", HEADLESS="skipped").returncode, 0)
        push = self.verdict(GITHUB_EVENT_NAME="push", EXPECTED_PR="", TESTED_PR="", EXPECTED_BASE="")
        self.assertEqual(push.returncode, 0, push.stdout + push.stderr)

    def test_gate_refuses_incomplete_or_mismatched_evidence(self):
        for override in (
            {"PLAN_RESULT": "skipped"}, {"PLAN_RESULT": ""}, {"PLAN_SCOPE": ""}, {"PLAN_SCOPE": "partial"},
            {"TESTED_HEAD": BASE}, {"EXPECTED_HEAD": BASE}, {"TESTED_HEAD": ""},
            {"EXPECTED_PR": "34"}, {"TESTED_PR": ""}, {"TESTED_PR": "35\n"},
            {"TESTED_BASE": HEAD}, {"EXPECTED_BASE": OTHER}, {"TESTED_BASE": ""},
            {"PLAN_SCOPE": "docs"}, {"HEADLESS": "skipped"}, {"HEADLESS": "failure"},
            {"HEADLESS": "cancelled"}, {"HEADLESS": ""}, {"HEADLESS": "neutral"},
            {"GITHUB_EVENT_NAME": "push", "EXPECTED_HEAD": BASE},
        ):
            with self.subTest(override=override):
                self.assertNotEqual(self.verdict(**override).returncode, 0)


if __name__ == "__main__":
    unittest.main()

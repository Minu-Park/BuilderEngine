"""Shared, fail-closed GitHub preflight for the BuilderEngine Git commands."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime
import json
import os
from pathlib import Path
import re
import subprocess
from typing import NamedTuple
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[2]
REPO = "Minu-Park/BuilderEngine"
MAIN = "main"
WORKFLOW = ".github/workflows/validation.yml"
CHECK = "BE Validation"
# Activate only in a separate protected main change after a distinct
# authorized reviewer can submit a real native decision on an exact head.
NATIVE_REVIEW_ONLY = False
REVIEW_NODE_ID = re.compile(r"[A-Za-z0-9_-]{1,160}")
OWNER_LOGIN = "minu-park"
OWNER_ID = 139185865
OWNER_FINDING = re.compile(r"\[\s*P[0-3](?=\s|[\]·/:;–-])", re.I)
OWNER_ADVISORY = re.compile(
    r"^(?:(?:[-+>|]|#{1,6}|\d+[.)])\s*)*(?:Severity\s*:\s*)?"
    r"(?:P[0-3][·/–-]|suggestions?\s*[:：]|제안\s*[:：])", re.I,
)
SHA = re.compile(r"[0-9a-f]{40}")
TRUSTED_ASSOCIATIONS = {"OWNER", "MEMBER", "COLLABORATOR"}
WRITE_ACCESS = {"admin", "maintain", "write"}
REVIEW_FINDING = re.compile(
    r"^(?:(?:[-+>|]|#{1,6}|\d+[.)])\s*)*(?:Severity\s*:\s*)?"
    r"(?:\[P[0-3]\]|P[0-3])(?=\s|[:|]|$)", re.I,
)
REVIEW_VERDICT = re.compile(
    r"^(?:(?:#{1,6}|[-+]|\d+[.)])\s+)?판정\s*:\s*(승인|변경 요청|수정 필요)\s*$"
)
ORIGIN = {
    f"https://github.com/{REPO}",
    f"git@github.com:{REPO}",
    f"ssh://git@github.com/{REPO}",
}
ORIGIN = {entry.casefold() for entry in ORIGIN}

AI_TOOLS = r"(?:dot|codex|chatgpt|copilot|claude|cursor|gemini|qwen|deepseek|opencode|aider)"
AI_NAME = re.compile(rf"^{AI_TOOLS}(?: (?:ai|bot|cli|code|agent))?(?:\[bot\])?$", re.I)
GENERATED_BY = re.compile(rf"\bgenerated\s+(?:with|by)\s+\[?{AI_TOOLS}\b", re.I)
CO_AUTHOR = re.compile(r"^[ \t]*Co-authored-by:[ \t]*(.*?)\s*<([^>]+)>\s*$", re.I | re.M)
DELEGATOR_ONLY = re.compile(r"^\s*Merge:\s*delegator-only\s*$", re.I | re.M)
PREREQUISITES = re.compile(r"^\s*(?:Merges after|Depends on):([^\r\n]*)$", re.I | re.M)
DEPENDENCY_LIST = re.compile(r"\s*#([1-9][0-9]*)(?:[ ,]+#[1-9][0-9]*)*\s*")
PROJECT_VERSION = re.compile(r"(?im)^[ \t]*project\s*\(\s*BuilderEngine\s+VERSION\s+([0-9]+(?:\.[0-9]+){1,3})\b")
OWNER_PATHS = ("CODEOWNERS", ".github/CODEOWNERS", "docs/CODEOWNERS")
TRUSTED_POLICY_PATHS = (".github/workflows", ".github/scripts", "tools/git")


class Refused(RuntimeError):
    """An input, precondition or remote check could not be verified."""


class IndependentApprovalMissing(Refused):
    """A clean independent approval was absent, not vetoed."""


def command(*args: str, input_text: str | None = None) -> str:
    try:
        result = subprocess.run(args, cwd=ROOT, input=input_text, capture_output=True,
                                text=True, timeout=120, check=False,
                                env={**os.environ, 'GIT_OPTIONAL_LOCKS': '0',
                                     'GIT_NO_REPLACE_OBJECTS': '1'})
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise Refused(f"{args[0]} could not complete: {exc}") from exc
    if result.returncode:
        detail = result.stderr.strip() or f"exit {result.returncode}"
        raise Refused(f"{args[0]} {args[1]} failed: {detail}")
    return result.stdout


def git(*args: str) -> str:
    return command("git", *args)


def api(path: str, *, method: str = "GET", pages: bool = False,
        fields: dict | None = None, query: tuple[str, ...] = ()):
    args = ["gh", "api", "--hostname", "github.com", "-X", method]
    if pages:
        args += ["--paginate", "--slurp"]
    args += [f"repos/{REPO}/{path}"]
    for param in query:
        args += ["-f", param]
    if fields is not None:
        args += ["--input", "-"]
    try:
        return json.loads(command(*args, input_text=None if fields is None else json.dumps(fields)))
    except json.JSONDecodeError as exc:
        raise Refused(f"GitHub did not return JSON for {path}") from exc


def pages(path: str, *, query: tuple[str, ...] = ()) -> list[dict]:
    result = api(path, pages=True, query=query)
    if not isinstance(result, list) or not result or any(not isinstance(page, list) for page in result):
        raise Refused(f"GitHub did not return complete paged data for {path}")
    rows = [row for page in result for row in page]
    if any(not isinstance(row, dict) for row in rows):
        raise Refused(f"GitHub returned malformed entries for {path}")
    return rows


def object_value(value, context: str) -> dict:
    if not isinstance(value, dict):
        raise Refused(f"invalid GitHub response: {context}")
    return value


def list_value(value, context: str) -> list[dict]:
    if not isinstance(value, list) or any(not isinstance(row, dict) for row in value):
        raise Refused(f"invalid GitHub response: {context}")
    return value


def positive_id(value, context: str) -> int:
    if type(value) is not int or value <= 0:
        raise Refused(f"invalid positive ID: {context}")
    return value


def sha(value, context: str) -> str:
    if not isinstance(value, str) or not SHA.fullmatch(value):
        raise Refused(f"cannot verify {context}: expected a full Git SHA")
    return value


def branch_name(value: str) -> str:
    if not value or value.startswith("-") or value == "HEAD":
        raise Refused("switch to a named work branch")
    git("check-ref-format", f"refs/heads/{value}")
    return value


def verify_origin() -> None:
    # Read and write must point to the same known repository. get-url expands URL rewrites.
    for flags in ((), ("--push",)):
        urls = git("remote", "get-url", *flags, "--all", "origin").splitlines()
        if len(urls) != 1 or urls[0].casefold().removesuffix(".git") not in ORIGIN:
            raise Refused(f"origin must have exactly one {'push' if flags else 'fetch'} URL: github.com/{REPO}")


def remote_tip(branch: str, *, optional: bool = False) -> str | None:
    ref = f"refs/heads/{branch_name(branch)}"
    output = git("ls-remote", "--refs", "origin", ref).splitlines()
    if not output and optional:
        return None
    fields = output[0].split("\t") if len(output) == 1 else []
    if len(fields) != 2 or fields[1] != ref:
        raise Refused(f"cannot verify origin/{branch}")
    return sha(fields[0], f"origin/{branch}")


def ancestor(older: str, newer: str, message: str) -> None:
    try:
        git("merge-base", "--is-ancestor", older, newer)
    except Refused as exc:
        # Dry-runs never fetch/write the checkout; explicit fetch may be needed first.
        raise Refused(f"{message}; fetch or integrate the latest remote commits, then retry") from exc


def current_branch() -> str:
    branch = branch_name(git("symbolic-ref", "--quiet", "--short", "HEAD").strip())
    if branch == MAIN:
        raise Refused("direct pushes to main are not allowed")
    return branch


def ai_identity(name: str, email: str) -> bool:
    address = email.strip().casefold()
    local, _, domain = address.partition("@")
    login_part = re.sub(r"^[0-9]+\+", "", local)
    return bool(AI_NAME.fullmatch(name.strip()) or
                (domain == "users.noreply.github.com" and AI_NAME.fullmatch(login_part)) or
                address in {"noreply@anthropic.com", "cursoragent@cursor.com", "noreply@aider.chat"})


def check_attribution(value: str, context: str) -> None:
    if GENERATED_BY.search(value) or any(ai_identity(name, email) for name, email in CO_AUTHOR.findall(value)):
        raise Refused(f"{context} carries AI-tool attribution; keep publication metadata clean")


def check_commit_policy(base: str, head: str) -> None:
    git("diff", "--no-ext-diff", "--check", f"{base}..{head}")
    rows = git("log", "--no-show-signature", "--format=%H%x1f%an%x1f%ae%x1f%cn%x1f%ce%x1f%B%x00",
               f"{base}..{head}").split("\0")
    for row in rows:
        if not row.strip():
            continue
        fields = row.lstrip("\r\n").split("\x1f", 5)
        if len(fields) != 6:
            raise Refused("cannot verify commit attribution metadata")
        oid, author, author_email, committer, committer_email, message = fields
        sha(oid, "saved commit")
        if ai_identity(author, author_email) or ai_identity(committer, committer_email):
            raise Refused(f"commit {oid[:12]} carries AI-tool Git identity; use an authorized repository identity")
        check_attribution(message, f"commit {oid[:12]}")


def require_delegator_for_metadata(base: str, head: str, body: str) -> None:
    if DELEGATOR_ONLY.search(body):
        raise Refused("the PR is marked delegator-only")
    paths = git("diff", "--name-only", "-z", f"{base}..{head}", "--", *OWNER_PATHS)
    if paths:
        raise Refused("ownership changes need the delegator to merge")
    if git("diff", "--name-only", "-z", f"{base}..{head}", "--", *TRUSTED_POLICY_PATHS):
        raise Refused("CI or merge-policy changes need the delegator to review and merge")
    versions = [PROJECT_VERSION.findall(git("show", f"{oid}:CMakeLists.txt")) for oid in (base, head)]
    if len(versions[0]) != 1 or versions[0] != versions[1]:
        raise Refused("a release/version change or unverifiable version needs the delegator to merge")


@dataclass(frozen=True)
class Candidate:
    branch: str
    base: str
    head: str


def prepare(expected: str | None = None) -> Candidate:
    verify_origin()
    branch = current_branch()
    if git("status", "--porcelain", "--untracked-files=normal").strip():
        raise Refused("worktree has uncommitted changes; commit or set them aside first")
    head = sha(git("rev-parse", "HEAD").strip(), "local HEAD")
    if expected is not None and head != sha(expected, "expected head"):
        raise Refused("local HEAD does not match --expect-head")
    base = sha(remote_tip(MAIN), "main")
    if head == base:
        raise Refused("there are no commits to publish")
    ancestor(base, head, "the work branch does not include current main")
    check_commit_policy(base, head)
    return Candidate(branch, base, head)


def push_candidate(candidate: Candidate, expected_remote: str | None, *, dry_run: bool) -> None:
    verify_origin()
    if (candidate.branch == MAIN or
        (current_branch(), git("rev-parse", "HEAD").strip()) != (candidate.branch, candidate.head)):
        raise Refused("the local branch or HEAD changed during preflight")
    if git("status", "--porcelain", "--untracked-files=normal").strip():
        raise Refused("the worktree changed during preflight")
    if remote_tip(MAIN) != candidate.base:
        raise Refused("main advanced during preflight; integrate it and retry")
    if remote_tip(candidate.branch, optional=True) != expected_remote:
        raise Refused("the remote work branch changed during preflight")
    if expected_remote:
        ancestor(expected_remote, candidate.head, "the push would overwrite remote work")
    if dry_run or expected_remote == candidate.head:
        return
    git("push", "--no-follow-tags", "--recurse-submodules=no", "origin",
        f"{candidate.head}:refs/heads/{candidate.branch}")
    if remote_tip(candidate.branch) != candidate.head:
        raise Refused("push completed but remote HEAD changed; inspect origin before retrying")


def repo_name(value) -> str:
    if not isinstance(value, dict):
        return ""
    name = value.get("full_name")
    return name.casefold() if isinstance(name, str) else ""


def login(value) -> str:
    if not isinstance(value, dict):
        return ""
    name = value.get("login")
    return name.casefold() if isinstance(name, str) else ""


def verify_pr(pr, number: int, *, ready: bool = False) -> dict:
    pr = object_value(pr, "pull request")
    if pr.get("number") != number or pr.get("state") != "open":
        raise Refused(f"PR #{number} is not open")
    for side in ("head", "base"):
        ref = object_value(pr.get(side), f"PR {side}")
        if repo_name(ref.get("repo")) != REPO.casefold():
            raise Refused("the PR must use branches in this BuilderEngine repository (no fork)")
        sha(ref.get("sha"), f"PR {side}")
        if not isinstance(ref.get("ref"), str):
            raise Refused(f"PR {side} has no valid branch")
        branch_name(ref["ref"])
    if pr["base"]["ref"] != MAIN or pr["head"]["ref"] == MAIN:
        raise Refused("PR must target main from a work branch")
    if ready and pr.get("draft") is not False:
        raise Refused("PR is a draft or its review readiness could not be verified")
    if ready and pr.get("mergeable") is not True:
        raise Refused("GitHub has not confirmed the PR is mergeable; resolve conflicts or retry")
    if pr.get("html_url") != f"https://github.com/{REPO}/pull/{number}":
        raise Refused("cannot verify the PR link")
    return pr


def pull(number: int, *, ready: bool = False) -> dict:
    positive_id(number, "PR")
    return verify_pr(api(f"pulls/{number}"), number, ready=ready)


def branch_pull(branch: str) -> dict | None:
    rows = pages("pulls", query=("state=open", f"head={REPO.split('/')[0]}:{branch}", "per_page=100"))
    if not rows:
        return None
    if len(rows) != 1:
        raise Refused("more than one open PR for the work branch; publication is ambiguous")
    pr = verify_pr(rows[0], positive_id(rows[0].get("number"), "branch PR"))
    if pr["head"]["ref"] != branch:
        raise Refused("GitHub returned an open PR for a different work branch")
    return pr


def pr_binding(pr: dict) -> tuple:
    return (pr["number"], pr["base"]["ref"], pr["base"]["sha"], pr["head"]["ref"], pr["head"]["sha"])


def checked_timestamp(value, context: str) -> datetime:
    try:
        parsed = datetime.fromisoformat((value or "").replace("Z", "+00:00"))
        if parsed.utcoffset() is None:
            raise ValueError("timestamp lacks timezone")
    except (AttributeError, ValueError) as exc:
        raise Refused(f"cannot verify GitHub {context} timestamp") from exc
    return parsed


def review_order(item: dict, time_key: str) -> tuple[datetime, int]:
    return checked_timestamp(item.get(time_key), time_key), positive_id(item.get("id"), "GitHub evidence record ID")


def can_write(actor: str, *, account_id: int | None = None) -> bool:
    permission = object_value(api(f"collaborators/{quote(actor, safe='')}/permission"), "actor permission")
    account = permission.get("user")
    if (login(account) != actor or
            (account_id is not None and account.get("id") != account_id)):
        raise Refused("cannot verify the GitHub actor's permission")
    return permission.get("permission") in WRITE_ACCESS or permission.get("role_name") in WRITE_ACCESS


def check_dependencies(number: int, body: str, base: str) -> None:
    declared = set()
    for line in PREREQUISITES.findall(body):
        if not DEPENDENCY_LIST.fullmatch(line):
            raise Refused("use 'Merges after: #123, #456' for same-repository prerequisites")
        declared.update(int(value) for value in re.findall(r"#([1-9][0-9]*)", line))
    if number in declared:
        raise Refused("the PR declares itself as a prerequisite")
    for item in sorted(declared):
        prerequisite = object_value(api(f"pulls/{item}"), "prerequisite PR")
        target = object_value(prerequisite.get("base"), "prerequisite PR base")
        if (prerequisite.get("number") != item or prerequisite.get("state") != "closed" or
                not prerequisite.get("merged_at") or target.get("ref") != MAIN or
                repo_name(target.get("repo")) != REPO.casefold()):
            raise Refused(f"prerequisite PR #{item} is not merged into this repository's main")
        merged = sha(prerequisite.get("merge_commit_sha"), f"prerequisite PR #{item} merge commit")
        ancestor(merged, base, f"prerequisite PR #{item} merge commit is absent from validated main")


def review_body_decision(body: str) -> str | None:
    if not isinstance(body, str):
        raise Refused("invalid review body")
    verdict_seen = False
    for line in body.lstrip("\ufeff").splitlines():
        line = line.strip().replace("*", "").replace("_", "")
        if verdict_seen and re.fullmatch(r"(?:#+\s*)?Ref\s*:?", line, re.I):
            break
        verdict = REVIEW_VERDICT.fullmatch(line)
        if REVIEW_FINDING.match(line) or (verdict and verdict.group(1) != "승인"):
            return "CHANGES_REQUESTED"
        verdict_seen |= bool(verdict)
    return "APPROVED" if verdict_seen else None


def review_decision(reviews: list[dict], head: str, author: str) -> str:
    """Use current GitHub records; mirror their submitted order, not an immutable edit history."""
    if not author:
        raise Refused("cannot identify the PR author")
    native, textual, revoked = {}, {}, {}
    authorized = {}

    def record(track, reviewer, order, state):
        if reviewer not in track or order > track[reviewer][0]:
            track[reviewer] = (order, state)

    for item in reviews:
        reviewer = login(item.get("user"))
        if (item.get("commit_id") != head or not reviewer or
                item.get("author_association") not in TRUSTED_ASSOCIATIONS):
            continue
        state = item.get("state")
        if state not in {"CHANGES_REQUESTED", "APPROVED", "DISMISSED", "COMMENTED"}:
            continue
        disposition = review_body_decision(item.get("body") or "") if state in {"APPROVED", "COMMENTED"} else None
        if state == "COMMENTED" and disposition is None:
            continue  # Discussion or suggestions alone do not reconcile findings.
        if reviewer not in authorized:
            authorized[reviewer] = can_write(reviewer)
        if not authorized[reviewer]:
            continue
        order = review_order(item, "submitted_at")
        for formal, commentary, no_grant in [(native, textual, revoked)]:
            if state == "COMMENTED":
                # Formal COMMENTED decisions track only this writer's textual
                # veto and cannot clear a native change request.
                record(commentary, reviewer, order, disposition)
                continue
            if disposition == "CHANGES_REQUESTED":
                # A nominal native approval with contradictory body does not
                # grant anything (including an older grant from this writer),
                # but its veto is textual, not a native changes request.
                record(commentary, reviewer, order, disposition)
                record(no_grant, reviewer, order, "NO_APPROVAL")
                continue
            if state == "APPROVED":
                # Formal clean approval also reconciles this writer's own
                # textual veto, but self-review never grants approval.
                record(commentary, reviewer, order, "APPROVED")
                if reviewer == author:
                    continue
            record(formal, reviewer, order, state)

    def blockers(*tracks):
        return sorted({reviewer for track in tracks for reviewer, (_, state) in track.items()
                       if state == "CHANGES_REQUESTED"})

    def granted(formal, no_grant):
        return {
            reviewer for reviewer, (order, state) in formal.items()
            if state == "APPROVED" and (reviewer not in no_grant or order > no_grant[reviewer][0])
        }

    if blocked := blockers(native, textual):
        raise Refused(f"current-head changes requested by {', '.join(blocked)}")
    approvals = granted(native, revoked)
    if not approvals:
        raise IndependentApprovalMissing("need an independent OWNER, MEMBER or COLLABORATOR GitHub approval on the exact current head")
    return ", ".join(sorted(approvals))


def native_review_decision(reviews: list[dict], head: str, author: dict) -> str:
    """Consume native GitHub state, not verdict text or ordinary comments."""
    author_login = login(author)
    if not author_login:
        raise Refused("cannot identify the PR author")
    author_id = positive_id(author.get("id"), "PR author account ID")
    authorized: dict[int, bool] = {}
    decisions: dict[int, tuple] = {}
    for row in reviews:
        state = row.get("state")
        if (row.get("commit_id") != head or state not in {"APPROVED", "CHANGES_REQUESTED", "DISMISSED"}
                or row.get("author_association") not in TRUSTED_ASSOCIATIONS):
            continue
        account = row.get("user")
        reviewer = login(account)
        if not reviewer:
            continue
        reviewer_id = positive_id(account.get("id"), "reviewer account ID")
        if reviewer_id == author_id or reviewer == author_login:
            continue
        if reviewer_id not in authorized:
            authorized[reviewer_id] = can_write(reviewer, account_id=reviewer_id)
        if not authorized[reviewer_id]:
            continue
        order = review_order(row, "submitted_at")
        if reviewer_id not in decisions or order > decisions[reviewer_id][0]:
            decisions[reviewer_id] = (order, state, reviewer)

    if blocked := sorted(reviewer for _, state, reviewer in decisions.values() if state == "CHANGES_REQUESTED"):
        raise Refused(f"current-head changes requested by {', '.join(blocked)}")
    approvals = sorted(reviewer for _, state, reviewer in decisions.values() if state == "APPROVED")
    if not approvals:
        raise IndependentApprovalMissing("need an independent OWNER, MEMBER or COLLABORATOR GitHub approval on the exact current head")
    return ", ".join(approvals)


@dataclass(frozen=True)
class ValidationReview:
    mode: str
    reviewers: str
    record: str = ""


def is_repo_owner(account) -> bool:
    return login(account) == OWNER_LOGIN and account.get("id") == OWNER_ID


def clean_owner_comment(body: str) -> bool:
    # Only an explicit empty current findings section can open a terminal Ref.
    # Historical disposition is not a license to put a new finding after Ref.
    if not isinstance(body, str):
        return False
    lines = body.splitlines()
    nonempty = [line.strip() for line in lines if line.strip()]
    if not nonempty or nonempty[0] != "판정: 승인":
        return False
    verdicts = 0
    in_findings = in_reference = empty = False
    empty_findings = re.compile(r"(?:(?:[-+*]|\d+[.)])\s*)?(?:none|no findings|없음|없습니다|해당 없음|0)[.。]?$", re.I)
    reference = re.compile(r"(?:#{1,6}[ \t]+)?Ref[ \t]*:?", re.I)
    severity = r"`?\[\s*P[0-3][^\]]*\]`?"
    historical_finding = re.compile(
        rf"^[-+*] +(?:이전 지적 처리:.*?{severity} +해결됨(?=\s|[.!。]|$)"
        rf"|이전 +{severity} +해결 확인: +\S"
        rf"|Previously resolved:.*?{severity}(?=\s|[.!。]|$))",
        re.I,
    )
    # A prior-review receipt is evidence, not another findings section.
    # Keep this sentence closed: arbitrary history prose can carry a real veto.
    prior_clearance = re.compile(
        r"[-+*] +이전 항목 처리: +(?:직전|이전) 승인 리뷰"
        r"\(`[0-9a-f]{7,40}`\) 이후 남은 지적 없음[.。]?",
        re.I,
    )
    reference_metadata = re.compile(
        r"[-+*] +(?:(?:깊이 등급(?: \([A-Z]\) 후속 리뷰)?|검토 범위|수명·재진입 점검|스킬/probe|"
        r"review depth|reviewed scope|coverage|verification|skill/probe): +\S.*"
        r"|직접 빌드·테스트 미실행(?:\([^\n]+\))?\.?"
        r"|별도 스킬·probe·직접 빌드/테스트 미실행(?:\(.+\))?\.?)",
        re.I,
    )
    hidden_markup = re.compile(r"<!--|-->|<\?|</?[A-Za-z][A-Za-z0-9-]*(?=[\s/>])")
    # The markup exception is confined to a deliberately small Markdown
    # subset: plain text and paired, line-local single-backtick code spans.
    # If a review uses links, autolinks, or other angle syntax, leave its
    # original text to the ordinary markup guard instead of guessing.
    tick = chr(96)
    template_literal = re.compile(r"QPointer<[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*>(?: [A-Za-z_]\w*)?")

    def supported_code_spans(row: str) -> bool:
        if ("[" in row or "]" in row or tick * 2 in row or
                (chr(92) + tick) in row or row.count(tick) % 2):
            return False
        return all(
            ("<" not in part and ">" not in part)
            or (index % 2 == 1 and template_literal.fullmatch(part) is not None)
            for index, part in enumerate(row.split(tick))
        )

    simple_code_spans = all(supported_code_spans(row) for row in lines)
    for raw in lines:
        visible = raw.rstrip()
        if not visible.strip():
            continue
        line = visible.replace("*", "").replace("_", "").strip()
        # GitHub renders paired single-backtick C++ template tokens as
        # literal code, not as HTML. Limit this to approved Ref metadata.
        markup_input = raw
        if simple_code_spans and in_reference and reference_metadata.fullmatch(visible):
            parts = raw.split(tick)
            for index in range(1, len(parts), 2):
                if template_literal.fullmatch(parts[index]):
                    parts[index] = parts[index].replace("<", "").replace(">", "")
            markup_input = tick.join(parts)
        if hidden_markup.search(markup_input) or re.match(r"^(?:>\s*)*(?:`{3,}|~{3,})", line):
            return False
        if reference.fullmatch(visible):
            if in_reference or verdicts != 1 or not (in_findings and empty):
                return False
            in_reference = True
            continue
        if verdict := REVIEW_VERDICT.fullmatch(line):
            if in_reference or verdict.group(1) != "승인":
                return False
            verdicts += 1
        section = re.fullmatch(r"(?:#+\s*)?(?:findings|지적 사항|지적사항)\s*[:：]?\s*(.*)", line, re.I)
        if in_reference:
            tags = OWNER_FINDING.findall(line)
            if tags:
                if len(tags) != 1 or not historical_finding.match(visible):
                    return False
            elif not (reference_metadata.fullmatch(visible) or prior_clearance.fullmatch(visible)):
                return False
        elif REVIEW_FINDING.match(line) or OWNER_FINDING.search(line) or OWNER_ADVISORY.match(line):
            return False
        elif section:
            if in_findings or visible.startswith((" ", "\t")):
                return False
            in_findings = True
            if section.group(1):
                empty = bool(empty_findings.fullmatch(section.group(1)))
                if not empty:
                    return False
        elif in_findings:
            if not empty_findings.fullmatch(line):
                return False
            empty = True
    return verdicts == 1 and in_findings and empty


OWNER_REVIEW_QUERY = """query($id: ID!) {
  node(id: $id) { ... on PullRequestReview {
    id state authorAssociation author { login ... on User { databaseId } }
    commit { oid } pullRequest { number repository { nameWithOwner } }
    body submittedAt lastEditedAt includesCreatedEdit isMinimized
  } }
}"""


def verify_owner_review_node(item: dict, pr: dict) -> str:
    # REST submitted_at does not change on edit. Independently check this
    # same GitHub review node has never been edited or hidden.
    node_id = item.get("node_id")
    if not isinstance(node_id, str) or not REVIEW_NODE_ID.fullmatch(node_id):
        raise Refused("owner approval requires a verifiable GitHub review node")
    payload = {"query": OWNER_REVIEW_QUERY, "variables": {"id": node_id}}
    try:
        response = object_value(json.loads(command("gh", "api", "--hostname", "github.com", "-X", "POST",
                                                  "graphql", "--input", "-", input_text=json.dumps(payload))),
                                "GitHub owner review response")
    except json.JSONDecodeError as exc:
        raise Refused("owner approval review provenance is unavailable") from exc
    if response.get("errors"):
        raise Refused("owner approval review provenance is unavailable")
    node = object_value(object_value(response.get("data"), "owner review data").get("node"), "owner review node")
    author = object_value(node.get("author"), "owner review author")
    pull_request = object_value(node.get("pullRequest"), "owner review PR")
    repository = object_value(pull_request.get("repository"), "owner review repository")
    commit = object_value(node.get("commit"), "owner review commit")
    if (node.get("id") != node_id or node.get("state") != "COMMENTED" or
            node.get("authorAssociation") != "OWNER" or login(author) != OWNER_LOGIN or
            author.get("databaseId") != OWNER_ID or pull_request.get("number") != pr["number"] or
            str(repository.get("nameWithOwner", "")).casefold() != REPO.casefold() or
            commit.get("oid") != pr["head"]["sha"] or node.get("body") != item.get("body") or
            node.get("submittedAt") != item.get("submitted_at") or
            "lastEditedAt" not in node or node["lastEditedAt"] is not None or
            node.get("includesCreatedEdit") is not False or node.get("isMinimized") is not False):
        raise Refused("owner approval requires the same unedited, visible, exact-head owner review")
    return node_id


def owner_validation_review(rows: list[dict], pr: dict) -> ValidationReview:
    head = pr["head"]["sha"]
    own = [row for row in rows if row.get("commit_id") == head and login(row.get("user")) == OWNER_LOGIN
           and row.get("state") in {"COMMENTED", "APPROVED", "DISMISSED", "CHANGES_REQUESTED"}]
    if not own:
        raise Refused("owner approval requires an exact-head clean owner COMMENTED review")
    latest = max(own, key=lambda row: review_order(row, "submitted_at"))
    if (latest.get("state") != "COMMENTED" or latest.get("author_association") != "OWNER" or
            not is_repo_owner(latest.get("user")) or not clean_owner_comment(latest.get("body"))):
        raise Refused("owner approval requires the latest exact-head owner COMMENTED approval with no findings or suggestions")
    body = pr.get("body") or ""
    if not isinstance(body, str):
        raise Refused("invalid PR body")
    check_dependencies(pr["number"], body, pr["base"]["sha"])
    return ValidationReview("owner-approved", OWNER_LOGIN, verify_owner_review_node(latest, pr))


def validation_review(pr: dict) -> ValidationReview:
    """Return the qualifying exact-head review: independent approval, else the
    verified clean owner approval. Substantive vetoes always propagate."""
    number, head = pr["number"], pr["head"]["sha"]
    rows = pages(f"pulls/{number}/reviews", query=("per_page=100",))
    if NATIVE_REVIEW_ONLY:
        reviewer = native_review_decision(rows, head, pr.get("user"))
        return ValidationReview("independent", reviewer)
    independent = None
    try:
        independent = review_decision(rows, head, login(pr.get("user")))
    except IndependentApprovalMissing:
        if (not is_repo_owner(pr.get("user")) and not
                any(row.get("commit_id") == head and login(row.get("user")) == OWNER_LOGIN for row in rows)):
            raise
    if independent:
        return ValidationReview("independent", independent)
    result = owner_validation_review(rows, pr)
    # The node check catches edits to the selected body; reread the exact
    # head review list to detect a newer veto or withdrawal during verification.
    confirmed = pages(f"pulls/{number}/reviews", query=("per_page=100",))
    if ([row for row in confirmed if row.get("commit_id") == head] !=
            [row for row in rows if row.get("commit_id") == head]):
        raise Refused("GitHub review records changed during owner approval verification")
    return result


def proof_title(pr: dict) -> str:
    return f"Verified BE PR #{pr['number']} head {pr['head']['sha']} base {pr['base']['sha']}"


def run_is_official(run: dict, pr: dict, workflow_id: int) -> bool:
    # Automatic pull_request runs report the PR head commit and head branch
    # directly; that binding, not the run title, identifies the tested head.
    return (run.get("workflow_id") == workflow_id and run.get("event") == "pull_request" and
            run.get("path") == WORKFLOW and run.get("head_sha") == pr["head"]["sha"] and
            run.get("head_branch") == pr["head"]["ref"] and
            repo_name(run.get("repository")) == REPO.casefold() and
            repo_name(run.get("head_repository")) == REPO.casefold())


def run_order(run: dict) -> tuple[int, int, int]:
    return (positive_id(run.get("run_number"), "run number"),
            positive_id(run.get("run_attempt"), "run attempt"),
            positive_id(run.get("id"), "run ID"))


def official_workflow() -> int:
    filename = WORKFLOW.rsplit("/", 1)[-1]
    workflow = object_value(api(f"actions/workflows/{filename}"), "official CI workflow")
    identity = positive_id(workflow.get("id"), "workflow ID")
    if workflow.get("path") != WORKFLOW or workflow.get("state") != "active":
        raise Refused("official BE CI workflow is missing or inactive")
    return identity


def prospective_squash(base: str, head: str) -> tuple[str, str]:
    """Return the single common ancestor and prospective squash tree."""
    common = sha(git("merge-base", "--all", base, head).strip(), "unique merge base")
    if common == base:
        return common, sha(git("rev-parse", f"{head}^{{tree}}").strip(), "reviewed tree")
    try:
        tree = git("merge-tree", "--write-tree", base, head).strip()
    except Refused as exc:
        raise Refused("prospective squash conflicts or could not be verified; integrate main") from exc
    return common, sha(tree, "prospective squash tree")


def verify_prior_base(pr: dict, tested_base: str, tree: str | None) -> None:
    base, head = pr["base"]["sha"], pr["head"]["sha"]
    if tested_base == base:
        ancestor(base, head, "the validated base is not an ancestor of the PR head")
        return
    ancestor(tested_base, base, "the validated base is not an ancestor of current main")
    ancestor(tested_base, head, "the validated base is not an ancestor of the PR head")
    if tree is None:
        _, tree = prospective_squash(base, head)
    tested_tree = sha(git("rev-parse", f"{head}^{{tree}}").strip(), "CI-tested head tree")
    if tree != tested_tree:
        raise Refused("prospective squash changes the CI-tested inputs; integrate main and re-validate the combined tree")
    if git("diff", "--name-only", "-z", "--no-renames", tested_base, base, "--",
           ".github/workflows", ".github/scripts"):
        raise Refused("validation policy changed since the previous CI run; obtain new validation")


class CIProof(NamedTuple):
    run_id: int
    attempt: int
    tested_base: str


def exact_ci(pr: dict, *, tree: str | None = None) -> CIProof:
    """Latest official automatic validation run for the exact PR head.

    The BE Validation verdict job inside that run already requires every
    planned lane (or the docs-only scope) to pass, so the run plus its one
    canonical verdict job and proof step are the CI half of the merge gate.
    A rerun of the same head is accepted: it re-tests the identical commit,
    and its final attempt is the evidence that is checked. Any newer run
    for the head supersedes older evidence, green or not."""
    identity = official_workflow()
    result = object_value(api(f"actions/workflows/{identity}/runs",
                               query=("event=pull_request", f"head_sha={pr['head']['sha']}",
                                      f"branch={pr['head']['ref']}", "per_page=100")),
                          "CI runs")
    eligible = [run for run in list_value(result.get("workflow_runs"), "workflow runs")
                if run_is_official(run, pr, identity)]
    if not eligible:
        raise Refused("no official BE validation run bound to this PR exact head")
    latest = max(eligible, key=run_order)
    _, attempt, run_id = run_order(latest)
    if latest.get("status") != "completed" or latest.get("conclusion") != "success":
        raise Refused(f"latest official BE validation run {run_id} attempt {attempt} is "
                      f"{latest.get('status')}/{latest.get('conclusion')}; need completed/success")
    job_list = object_value(api(f"actions/runs/{run_id}/attempts/{attempt}/jobs",
                                query=("per_page=100",)), "CI attempt jobs")
    attempt_jobs = list_value(job_list.get("jobs"), "CI jobs")
    jobs = [job for job in attempt_jobs if job.get("name") == CHECK]
    if (len(jobs) != 1 or jobs[0].get("status") != "completed" or
            jobs[0].get("conclusion") != "success" or jobs[0].get("head_sha") != pr["head"]["sha"] or
            jobs[0].get("run_id") != run_id or jobs[0].get("run_attempt") != attempt):
        raise Refused("latest official CI run does not have one successful BE Validation job on the exact PR head")
    # Successful job and proof from the workflow itself, never a PR comment,
    # candidate job, or cosmetic commit status.
    steps = list_value(jobs[0].get("steps"), "CI verdict steps")
    prefix = f"Verified BE PR #{pr['number']} head {pr['head']['sha']} base "
    proof = [step for step in steps
             if isinstance(step.get("name"), str) and step["name"].startswith(prefix)]
    if len(proof) != 1 or proof[0].get("status") != "completed" or proof[0].get("conclusion") != "success":
        raise Refused("automatic CI lacks successful proof of the PR, exact tested head and recorded base")
    tested_base = sha(proof[0]["name"].removeprefix(prefix), "CI proof base")
    verify_prior_base(pr, tested_base, tree)
    return CIProof(run_id, attempt, tested_base)


@dataclass(frozen=True)
class MergePlan:
    number: int
    branch: str
    base: str
    head: str
    tree: str
    reviewers: str
    review_mode: str
    review_record: str
    run: tuple[int, int]
    title: str
    message: str


ISSUE_REF = re.compile(r"^(?:Closes|Fixes|Resolves|Refs)\s+#\d+(?:\s*,\s*#\d+)*\s*$", re.I)


def verify_tools_at_base(base: str, paths: tuple[str, ...]) -> None:
    for path in paths:
        try:
            installed = (ROOT / path).read_text(encoding="utf-8")
            trusted = git("show", f"{base}:{path}")
        except (Refused, OSError, UnicodeError) as exc:
            raise Refused("cannot verify this tool against current main; use the trusted main checkout") from exc
        if installed != trusted:
            raise Refused("tool differs from current main; run it from an up-to-date trusted checkout")


def eligibility(number: int, expected: str | None = None) -> MergePlan:
    verify_origin()
    pr = pull(number, ready=True)
    head, base, branch = pr["head"]["sha"], pr["base"]["sha"], pr["head"]["ref"]
    if expected is not None and sha(expected, "expected head") != head:
        raise Refused("PR HEAD does not match --expect-head")
    if remote_tip(MAIN) != base or remote_tip(branch) != head:
        raise Refused("PR and origin disagree about the current base or head")
    common, tree = prospective_squash(base, head)
    verify_tools_at_base(base, ("tools/git/_workflow.py", "tools/git/merge_pr.py"))
    check_commit_policy(common, head)
    title = pr.get("title")
    if not isinstance(title, str) or not title.strip() or "\n" in title or "\r" in title:
        raise Refused("invalid PR title")
    body = pr.get("body") or ""
    if not isinstance(body, str):
        raise Refused("invalid PR body")
    check_attribution(f"{title}\n{body}", "PR title or description")
    require_delegator_for_metadata(common, head, body)
    check_dependencies(number, body, base)
    review = validation_review(pr)
    run = exact_ci(pr, tree=tree)
    confirmed = pull(number, ready=True)
    if (pr_binding(confirmed) != pr_binding(pr) or confirmed.get("body") != pr.get("body") or
            confirmed.get("user") != pr.get("user") or remote_tip(MAIN) != base or remote_tip(branch) != head):
        raise Refused("PR bindings or prerequisite declarations changed while verifying merge evidence")
    links = [line.strip() for line in body.splitlines() if ISSUE_REF.fullmatch(line)]
    message = "\n".join(links) or f"Squash-merged from #{number} at {head[:12]}."
    return MergePlan(number, branch, base, head, tree, review.reviewers, review.mode, review.record,
                     (run.run_id, run.attempt), f"{title} (#{number})", message)


def preview_validation(number: int, expected_head: str) -> tuple[dict, ValidationReview, CIProof]:
    """Read-only check of both merge-gate halves for the exact current head:
    (a) the latest official automatic CI run succeeded on that head, and
    (b) the latest qualifying review on that head approves it."""
    verify_origin()
    pr = pull(number, ready=True)
    head, base, branch = pr["head"]["sha"], pr["base"]["sha"], pr["head"]["ref"]
    if sha(expected_head, "expected head") != head:
        raise Refused("PR HEAD does not match --expect-head")
    if remote_tip(MAIN) != base or remote_tip(branch) != head:
        raise Refused("PR and origin disagree about the current base or head")
    verify_tools_at_base(base, ("tools/git/_workflow.py", "tools/git/validate_pr.py"))
    _, tree = prospective_squash(base, head)
    review = validation_review(pr)
    run = exact_ci(pr, tree=tree)
    confirmed = pull(number, ready=True)
    if pr_binding(confirmed) != pr_binding(pr) or remote_tip(MAIN) != base or remote_tip(branch) != head:
        raise Refused("PR head or base changed during validation preview")
    return pr, review, run


def squash(plan: MergePlan) -> str:
    # Recheck actionable bindings, including review and latest run, before issuing
    # the GitHub atomic expected-head request. GitHub owns branch protection.
    if eligibility(plan.number, plan.head) != plan or remote_tip(MAIN) != plan.base:
        raise Refused("merge evidence changed during preflight")
    result = object_value(api(f"pulls/{plan.number}/merge", method="PUT", fields={
        "sha": plan.head, "merge_method": "squash",
        "commit_title": plan.title, "commit_message": plan.message,
    }), "squash merge")
    if result.get("merged") is not True:
        raise Refused("GitHub did not confirm squash merge; check PR before retrying")
    merged = sha(result.get("sha"), "GitHub squash commit")
    row = object_value(api(f"git/commits/{merged}"), "merged commit tree")
    tree = row.get("tree")
    parents = row.get("parents")
    if (row.get("sha") != merged or not isinstance(tree, dict) or tree.get("sha") != plan.tree or
            not isinstance(parents, list) or len(parents) != 1 or
            not isinstance(parents[0], dict) or parents[0].get("sha") != plan.base):
        raise Refused(f"GitHub merged {merged}, but exact tree/base verification failed; do not tag, inspect main")
    return merged

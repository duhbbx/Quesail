#!/usr/bin/env python3
"""Determine whether a GitHub Actions event requires heavy code CI builds.

Skips heavy builds for:
  - Doc-only changes (docs/, root *.md, GitHub templates/release config)
  - Release version-only changes (docs/release-*.md + VERSION/QUESAIL_VERSION_SUFFIX in CMakeLists.txt)
  - Newly created release/* branches or release/* commits already carrying a v* tag
    (already built by Tagged Release)
"""

from __future__ import annotations

import os
import pathlib
import re
import subprocess
import sys
from typing import Callable, Iterable, List, Optional, Sequence, Tuple

DOC_ONLY_EXACT_PATHS = {
    ".github/release.yml",
    ".github/copilot-instructions.md",
    ".github/workflows/pr-title.yml",
    ".github/PULL_REQUEST_TEMPLATE.md",
}

VERSION_ONLY_LINE_PATTERNS = (
    re.compile(r"^project\(Quesail VERSION [0-9]+\.[0-9]+\.[0-9]+ LANGUAGES C CXX\)$"),
    re.compile(r'^set\(QUESAIL_VERSION_SUFFIX "[^"]*".*\)$'),
)

RELEASE_TAG_RE = re.compile(r"^v[0-9]+\.[0-9]+\.[0-9]+")


def is_doc_only_path(path: str) -> bool:
    norm = path.strip().replace("\\", "/")
    if norm.startswith("docs/"):
        return True
    if "/" not in norm and norm.endswith(".md"):
        return True
    if norm in DOC_ONLY_EXACT_PATHS:
        return True
    if norm.startswith(".github/ISSUE_TEMPLATE/") or norm.startswith(".github/PULL_REQUEST_TEMPLATE/"):
        return True
    return False


def is_version_only_cmake_diff(diff_text: str) -> bool:
    """Return True iff every changed line in a CMakeLists.txt diff is version/suffix only."""
    changed_lines = 0
    for raw_line in diff_text.splitlines():
        if raw_line.startswith("+++") or raw_line.startswith("---"):
            continue
        if not (raw_line.startswith("+") or raw_line.startswith("-")):
            continue
        content = raw_line[1:]
        changed_lines += 1
        if not any(pat.match(content) for pat in VERSION_ONLY_LINE_PATTERNS):
            return False
    return changed_lines > 0


def _git_output(repo_root: pathlib.Path, *args: str) -> Optional[str]:
    proc = subprocess.run(
        ["git", "-C", str(repo_root), *args],
        text=True,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        return None
    return proc.stdout


def _commit_exists(repo_root: pathlib.Path, rev: str) -> bool:
    if not rev:
        return False
    proc = subprocess.run(
        ["git", "-C", str(repo_root), "cat-file", "-e", f"{rev}^{{commit}}"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    return proc.returncode == 0


def _pick_base_commit(
    event: str,
    pr_base_sha: str,
    push_before: str,
    commit_exists: Callable[[str], bool],
) -> Optional[str]:
    candidates: List[str] = []
    if event == "pull_request":
        if pr_base_sha.strip():
            candidates.append(pr_base_sha.strip())
    elif push_before.strip() and set(push_before.strip()) != {"0"}:
        candidates.append(push_before.strip())
    candidates.append("HEAD~1")
    for rev in candidates:
        if commit_exists(rev):
            return rev
    return None


def should_run_code_ci(
    event: str,
    ref: str,
    pr_base_sha: str = "",
    push_before: str = "",
    *,
    head_tags: Sequence[str] = (),
    diff_files: Sequence[str] = (),
    cmake_diff_text: str = "",
    has_base_commit: bool = True,
) -> Tuple[bool, str]:
    """Pure decision logic for CI code-change gating."""
    if event in ("workflow_call", "workflow_dispatch", "schedule"):
        return True, f"event={event}"

    if ref.startswith("refs/tags/"):
        return True, "release/tag ref"

    if event == "push" and ref.startswith("refs/heads/release/"):
        before_clean = push_before.strip()
        if not before_clean or set(before_clean) == {"0"}:
            return False, "initial release/* branch push (covered by Tagged Release)"
        if any(RELEASE_TAG_RE.match(t.strip()) for t in head_tags):
            return False, "release/* HEAD already carries a release tag (covered by Tagged Release)"

    if event not in ("push", "pull_request"):
        return True, f"event={event}"

    if not has_base_commit:
        return True, "no base commit available"

    files = [p.strip() for p in diff_files if p.strip()]
    if not files:
        return True, "empty diff file list"

    for path in files:
        if is_doc_only_path(path):
            continue
        if path == "CMakeLists.txt" and is_version_only_cmake_diff(cmake_diff_text):
            continue
        return True, f"code path changed: {path}"

    return False, "only docs or release version metadata changed"


def evaluate_repo(
    repo_root: pathlib.Path,
    event: str,
    ref: str,
    pr_base_sha: str = "",
    push_before: str = "",
) -> Tuple[bool, str, List[str]]:
    head_tags_out = _git_output(repo_root, "tag", "--points-at", "HEAD") or ""
    head_tags = [line.strip() for line in head_tags_out.splitlines() if line.strip()]

    base = _pick_base_commit(
        event,
        pr_base_sha,
        push_before,
        lambda rev: _commit_exists(repo_root, rev),
    )
    diff_files: List[str] = []
    cmake_diff_text = ""
    if base is not None:
        files_out = _git_output(repo_root, "diff", "--name-only", base, "HEAD")
        if files_out is not None:
            diff_files = [line.strip() for line in files_out.splitlines() if line.strip()]
        if "CMakeLists.txt" in diff_files:
            cmake_diff_text = _git_output(repo_root, "diff", "-U0", base, "HEAD", "--", "CMakeLists.txt") or ""

    code_changed, reason = should_run_code_ci(
        event=event,
        ref=ref,
        pr_base_sha=pr_base_sha,
        push_before=push_before,
        head_tags=head_tags,
        diff_files=diff_files,
        cmake_diff_text=cmake_diff_text,
        has_base_commit=(base is not None),
    )
    return code_changed, reason, diff_files


def _write_github_output(code_changed: bool, reason: str, output_path: Optional[str]) -> None:
    if not output_path:
        return
    with open(output_path, "a", encoding="utf-8") as fh:
        fh.write(f"code_changed={'true' if code_changed else 'false'}\n")
        fh.write(f"reason={reason}\n")


def main(argv: Optional[Iterable[str]] = None) -> int:
    _ = argv
    repo_root = pathlib.Path(os.environ.get("GITHUB_WORKSPACE") or os.getcwd())
    event = os.environ.get("EVENT_NAME", os.environ.get("GITHUB_EVENT_NAME", "")).strip()
    ref = os.environ.get("GITHUB_REF", "").strip()
    pr_base_sha = os.environ.get("PR_BASE_SHA", "").strip()
    push_before = os.environ.get("PUSH_BEFORE_SHA", "").strip()

    code_changed, reason, diff_files = evaluate_repo(
        repo_root=repo_root,
        event=event,
        ref=ref,
        pr_base_sha=pr_base_sha,
        push_before=push_before,
    )
    _write_github_output(code_changed, reason, os.environ.get("GITHUB_OUTPUT"))
    print(f"code_changed={'true' if code_changed else 'false'} ({reason})")
    print(f"Diff files ({len(diff_files)}): {diff_files[:20]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))

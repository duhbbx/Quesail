#!/usr/bin/env python3
"""Prepare a Quesail release or advance main to the next development snapshot.

Supports Cadence A:
  - beta     : vX.Y.0-beta.N (weekly preview from main, pre-release)
  - stable   : vX.Y.0 (bi-weekly release from main / release branch)
  - hotfix   : vX.Y.(Z+1) (urgent patch on release/X.Y)
  - next-dev : bumps minor to X.(Y+1).0-dev on main after cutting a stable release
"""

from __future__ import annotations

import argparse
import datetime
import pathlib
import re
import subprocess
import sys

CMAKE_VERSION_RE = re.compile(r"^(project\(Quesail VERSION )([0-9]+\.[0-9]+\.[0-9]+)( LANGUAGES C CXX\))$", re.MULTILINE)
CMAKE_SUFFIX_RE = re.compile(r'^(set\(QUESAIL_VERSION_SUFFIX ")([^"]*)(".*)$', re.MULTILINE)
CONVENTIONAL_RE = re.compile(
    r"^(?P<kind>[a-zA-Z]+)(?:\((?P<scope>[^)]+)\))?(?P<breaking>!)?:\s*(?P<desc>.+)$"
)
SEMVER_TAG_RE = re.compile(r"^v([0-9]+)\.([0-9]+)\.([0-9]+)(?:-([0-9A-Za-z.-]+))?$")

NOISE_TYPES = {"ci", "test", "style", "build"}
NOISE_SCOPES = {"release", "ci", "deps"}


def run_git(repo_root: pathlib.Path, *args: str) -> str:
    try:
        proc = subprocess.run(
            ["git", "-c", f"safe.directory={repo_root}", "-C", str(repo_root), *args],
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError as exc:
        raise RuntimeError(f"git executable unavailable: {exc}") from exc
    if proc.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {proc.stderr.strip()}")
    return proc.stdout


def parse_cmake(cmake_path: pathlib.Path) -> tuple[int, int, int, str]:
    text = cmake_path.read_text(encoding="utf-8")
    vm = CMAKE_VERSION_RE.search(text)
    if not vm:
        raise RuntimeError(f"Could not find project(Quesail VERSION ...) in {cmake_path}")
    major, minor, patch = (int(part) for part in vm.group(2).split("."))
    sm = CMAKE_SUFFIX_RE.search(text)
    suffix = sm.group(2) if sm else ""
    return major, minor, patch, suffix


def write_cmake(cmake_path: pathlib.Path, version_core: str, suffix: str) -> None:
    text = cmake_path.read_text(encoding="utf-8")
    new_text, count_v = CMAKE_VERSION_RE.subn(rf"\g<1>{version_core}\g<3>", text, count=1)
    if count_v != 1:
        raise RuntimeError(f"Failed to update project version in {cmake_path}")
    if CMAKE_SUFFIX_RE.search(new_text):
        new_text, count_s = CMAKE_SUFFIX_RE.subn(rf"\g<1>{suffix}\g<3>", new_text, count=1)
        if count_s != 1:
            raise RuntimeError(f"Failed to update QUESAIL_VERSION_SUFFIX in {cmake_path}")
    cmake_path.write_text(new_text, encoding="utf-8")


def list_tags(repo_root: pathlib.Path, pattern: str = "v[0-9]*") -> list[str]:
    try:
        out = run_git(repo_root, "tag", "--list", pattern, "--sort=-v:refname").strip()
    except RuntimeError:
        return []
    return [line.strip() for line in out.splitlines() if line.strip()]


def latest_tag_before_head(repo_root: pathlib.Path, stable_only: bool) -> str | None:
    try:
        merged = run_git(repo_root, "tag", "--merged", "HEAD", "--list", "v[0-9]*", "--sort=-v:refname").strip()
    except RuntimeError:
        return None
    for tag in merged.splitlines():
        tag = tag.strip()
        m = SEMVER_TAG_RE.fullmatch(tag)
        if not m:
            continue
        if stable_only and m.group(4):
            continue
        return tag
    return None


def next_beta_number(repo_root: pathlib.Path, major: int, minor: int) -> int:
    prefix = f"v{major}.{minor}.0-beta."
    max_n = 0
    for tag in list_tags(repo_root, f"{prefix}*"):
        tail = tag[len(prefix):]
        if tail.isdigit():
            max_n = max(max_n, int(tail))
    return max_n + 1


def collect_commits(repo_root: pathlib.Path, base_ref: str | None) -> list[tuple[str, str, str]]:
    rev_range = f"{base_ref}..HEAD" if base_ref else "HEAD"
    try:
        out = run_git(repo_root, "log", rev_range, "--no-merges", "--pretty=format:%h%x1f%s%x1f%an")
    except RuntimeError:
        return []
    commits: list[tuple[str, str, str]] = []
    for line in out.splitlines():
        parts = line.split("\x1f")
        if len(parts) == 3:
            commits.append((parts[0].strip(), parts[1].strip(), parts[2].strip()))
    return commits


def classify_commits(
    commits: list[tuple[str, str, str]],
) -> dict[str, list[tuple[str, str, str, str | None]]]:
    buckets: dict[str, list[tuple[str, str, str, str | None]]] = {
        "breaking": [],
        "feat": [],
        "fix": [],
        "perf": [],
        "other": [],
    }
    for sha, subject, author in commits:
        low = subject.lower()
        if low.startswith("v0.") or "release-" in low and low.startswith("chore(release)"):
            continue
        m = CONVENTIONAL_RE.match(subject)
        if m:
            kind = m.group("kind").lower()
            scope = m.group("scope")
            breaking = bool(m.group("breaking"))
            desc = m.group("desc").strip()
            if kind in NOISE_TYPES:
                continue
            if kind == "chore" and (scope or "").lower() in NOISE_SCOPES:
                continue
            if breaking:
                buckets["breaking"].append((sha, desc, author, scope))
            elif kind == "feat":
                buckets["feat"].append((sha, desc, author, scope))
            elif kind in {"fix", "hotfix"}:
                buckets["fix"].append((sha, desc, author, scope))
            elif kind == "perf":
                buckets["perf"].append((sha, desc, author, scope))
            elif kind in {"refactor", "docs", "chore", "revert"}:
                buckets["other"].append((sha, desc, author, scope))
            else:
                buckets["other"].append((sha, subject, author, scope))
        else:
            buckets["other"].append((sha, subject, author, None))
    return buckets


def escape_markdown_angles(text: str) -> str:
    """Escape '<' and '>' outside inline backtick spans so Markdown/Qt never treat them as HTML tags."""
    out: list[str] = []
    i = 0
    n = len(text)
    in_code = False
    fence_len = 0
    while i < n:
        if text[i] == "`":
            j = i
            while j < n and text[j] == "`":
                j += 1
            tick_len = j - i
            out.append(text[i:j])
            if not in_code:
                in_code = True
                fence_len = tick_len
            elif tick_len == fence_len:
                in_code = False
                fence_len = 0
            i = j
            continue
        ch = text[i]
        if not in_code and ch in ("<", ">"):
            prev_bs = 0
            k = len(out) - 1
            while k >= 0 and out[k] == "\\":
                prev_bs += 1
                k -= 1
            if prev_bs % 2 == 0:
                out.append("\\")
            out.append(ch)
        else:
            out.append(ch)
        i += 1
    return "".join(out)


def format_entry(sha: str, desc: str, scope: str | None) -> str:
    prefix = f"**{scope}**: " if scope else ""
    return f"- {prefix}{escape_markdown_angles(desc)} (`{sha}`)"


def render_release_notes(
    full_version: str,
    release_type: str,
    base_ref: str | None,
    repo: str,
    commits: list[tuple[str, str, str]],
) -> str:
    today = datetime.date.today().isoformat()
    channel_label = {
        "beta": "Beta Preview / 每周预览版",
        "stable": "Stable Release / 正式版",
        "hotfix": "Hotfix / 紧急修复版",
    }[release_type]
    buckets = classify_commits(commits)

    lines = [
        f"# Quesail {full_version}",
        "",
        f"> **{channel_label}** · Released `{today}`" + (f" · Based on `{base_ref}`" if base_ref else ""),
        "",
        "## 重点更新 / Highlights",
        "",
    ]

    highlights = (buckets["breaking"] + buckets["feat"] + buckets["fix"])[:5]
    if highlights:
        for sha, desc, _author, scope in highlights:
            lines.append(format_entry(sha, desc, scope))
    else:
        lines.append("- Maintenance, stability, and cross-platform packaging updates.")
    lines.append("")

    section_defs = [
        ("breaking", "## 非兼容变更 / Breaking Changes"),
        ("feat", "## 新功能 / Features"),
        ("fix", "## 问题修复 / Bug Fixes"),
        ("perf", "## 性能优化 / Performance"),
        ("other", "## 其他改进 / Improvements"),
    ]
    for key, heading in section_defs:
        items = buckets[key]
        if not items:
            continue
        lines.append(heading)
        lines.append("")
        for sha, desc, _author, scope in items:
            lines.append(format_entry(sha, desc, scope))
        lines.append("")

    if base_ref:
        lines.append("## 完整变更记录 / Full Changelog")
        lines.append("")
        lines.append(f"- https://github.com/{repo}/compare/{base_ref}...v{full_version}")
        lines.append("")

    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="Prepare a Quesail Cadence A release or advance main to next -dev snapshot.")
    parser.add_argument(
        "--type",
        required=True,
        choices=("beta", "stable", "hotfix", "next-dev"),
        help="Release train action: beta | stable | hotfix | next-dev",
    )
    parser.add_argument("--since", default="", help="Override base git tag/ref for collecting commits")
    parser.add_argument("--version", default="", help="Override target core version X.Y.Z (optional)")
    parser.add_argument("--repo", default="duhbbx/Quesail", help="GitHub owner/repo for compare links")
    parser.add_argument("--dry-run", action="store_true", help="Print result to stdout without writing files")
    args = parser.parse_args()

    repo_root = pathlib.Path(__file__).resolve().parent.parent
    cmake_path = repo_root / "CMakeLists.txt"
    major, minor, patch, current_suffix = parse_cmake(cmake_path)

    if args.version:
        vm = re.fullmatch(r"([0-9]+)\.([0-9]+)\.([0-9]+)", args.version)
        if not vm:
            sys.stderr.write(f"Invalid --version '{args.version}'; expected X.Y.Z\n")
            return 1
        major, minor, patch = int(vm.group(1)), int(vm.group(2)), int(vm.group(3))

    if args.type == "next-dev":
        next_minor = minor + 1
        target_core = f"{major}.{next_minor}.0"
        target_suffix = "dev"
        print(f"Advancing main from {major}.{minor}.{patch}{('-' + current_suffix) if current_suffix else ''} -> {target_core}-{target_suffix}")
        if not args.dry_run:
            write_cmake(cmake_path, target_core, target_suffix)
            print(f"Updated {cmake_path}")
            print("Next steps:")
            print(f"  git add CMakeLists.txt && git commit -m 'chore(release): start {target_core}-dev snapshot'")
        return 0

    if args.type == "beta":
        target_core = f"{major}.{minor}.0"
        beta_n = next_beta_number(repo_root, major, minor)
        target_suffix = f"beta.{beta_n}"
    elif args.type == "stable":
        target_core = f"{major}.{minor}.0"
        target_suffix = ""
    else:  # hotfix
        next_patch = patch + 1
        if next_patch >= 100:
            sys.stderr.write(f"Patch overflow ({major}.{minor}.{next_patch}); expected < 100.\n")
            return 1
        target_core = f"{major}.{minor}.{next_patch}"
        target_suffix = ""

    full_version = f"{target_core}-{target_suffix}" if target_suffix else target_core
    base_ref = args.since.strip() or latest_tag_before_head(repo_root, stable_only=(args.type == "stable"))
    commits = collect_commits(repo_root, base_ref)
    notes_md = render_release_notes(full_version, args.type, base_ref, args.repo, commits)
    notes_path = repo_root / "docs" / f"release-{full_version}.md"

    print(f"Target version : {full_version}")
    print(f"Base tag/ref   : {base_ref or '<initial history>'}")
    print(f"Commits scanned: {len(commits)}")
    print(f"Release notes  : {notes_path}")

    if args.dry_run:
        print("\n--- DRY RUN RELEASE NOTES ---\n")
        print(notes_md)
        return 0

    write_cmake(cmake_path, target_core, target_suffix)
    notes_path.parent.mkdir(parents=True, exist_ok=True)
    notes_path.write_text(notes_md, encoding="utf-8")

    print("\nNext steps:")
    print(f"  1. Review & polish {notes_path.relative_to(repo_root)}")
    print(f"  2. git add CMakeLists.txt {notes_path.relative_to(repo_root)} && git commit -m 'chore(release): prepare v{full_version}'")
    print(f"  3. git tag v{full_version} && git push origin HEAD v{full_version}")
    if args.type == "stable":
        print(f"  4. Create maintenance branch: git branch release/{major}.{minor} v{full_version} && git push origin release/{major}.{minor}")
        print("  5. Advance main to next snapshot: python3 scripts/prepare-release.py --type next-dev")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Check apps/desktop C++/ObjC++ additions for hardcoded hex/RGB/QColor UI colors and unsafe pointSize() arithmetic."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DESKTOP_PREFIX = "apps/desktop/"
ALLOWED_EXTS = {".hpp", ".cpp", ".mm"}
EXEMPT_REL_PATHS = {
    "apps/desktop/quick_action_icons.cpp",
}

ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*theme-allow\s*:")
OBJECT_SELECTOR_RE = re.compile(r"[A-Za-z0-9_\]\s>:]#[A-Za-z_][A-Za-z0-9_-]*")
HEX_COLOR_RE = re.compile(r"(?:(?<=[:\"'(\s,])|^)#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})(?![0-9a-fA-F])")
STRING_RGBA_RE = re.compile(r'"[^"]*\brgba?\s*\(\s*\d{1,3}\s*,')
QCOLOR_RGB_RE = re.compile(
    r'\bQColor(?:\s*::\s*fromRgb(?:a|F)?|\s+[A-Za-z_]\w*)?\s*[({]\s*(?:\d+\s*,\s*\d+\s*,\s*\d+|"#[0-9a-fA-F]+")'
)
UNSAFE_POINT_SIZE_ARITH_RE = re.compile(r"\bsetPointSizeF?\s*\([^;\n]*\bpointSizeF?\s*\(\s*\)")


def check_line(line: str) -> str | None:
    stripped = line.strip()
    if not stripped:
        return None
    if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
        return None
    if stripped.startswith("#"):
        return None
    if ALLOW_MARKER_RE.search(line):
        return None

    # Remove inline comment except when checking for theme-allow above, and ignore QWidget#objectName selectors
    code_only = OBJECT_SELECTOR_RE.sub("", line)
    # Remove trailing // comment before checking hex codes inside comments
    if "//" in code_only and '"' not in code_only.split("//", 1)[1]:
        # Careful with "https://..." inside quotes; check outside quotes cleanly
        in_str = False
        esc = False
        cut = len(code_only)
        for idx, ch in enumerate(code_only):
            if esc:
                esc = False
                continue
            if ch == "\\":
                esc = True
                continue
            if ch == '"':
                in_str = not in_str
            elif ch == "/" and not in_str and idx + 1 < len(code_only) and code_only[idx + 1] == "/":
                cut = idx
                break
        code_only = code_only[:cut]

    if HEX_COLOR_RE.search(code_only):
        return "hardcoded hex color literal (use quesail::activeThemeSpec() or components.hpp)"
    if STRING_RGBA_RE.search(code_only):
        return "hardcoded rgb()/rgba() CSS color literal (use quesail::activeThemeSpec() tokens)"
    if QCOLOR_RGB_RE.search(code_only):
        return "hardcoded QColor(...) literal (use quesail::activeThemeSpec() tokens)"
    if UNSAFE_POINT_SIZE_ARITH_RE.search(code_only):
        return "unsafe pointSize()/pointSizeF() arithmetic on pixel-sized UI QFont (use quesail::ui::adjustedFont or quesail::ui::applyRelativeFont)"
    return None


def is_checked_relpath(rel: str) -> bool:
    p = pathlib.PurePosixPath(rel)
    return rel.startswith(DESKTOP_PREFIX) and p.suffix in ALLOWED_EXTS and rel not in EXEMPT_REL_PATHS


def scan_diff(diff_args: list[str], include_untracked: bool) -> list[tuple[str, int, str, str]]:
    cmd = ["git", "-C", str(ROOT), "diff", "--no-color", "-U0", *diff_args, "--", "apps/desktop"]
    raw = subprocess.check_output(cmd).decode("utf-8", errors="replace")

    findings: list[tuple[str, int, str, str]] = []
    current_file: str | None = None
    cur_line = 0
    hunk_re = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

    for line in raw.splitlines():
        if line.startswith("+++ b/"):
            current_file = line[6:].strip()
            continue
        if line.startswith("+++ "):
            current_file = None
            continue
        m_hunk = hunk_re.match(line)
        if m_hunk:
            cur_line = int(m_hunk.group(1))
            continue
        if line.startswith("+") and not line.startswith("+++"):
            if current_file and is_checked_relpath(current_file):
                content = line[1:]
                reason = check_line(content)
                if reason:
                    findings.append((current_file, cur_line, reason, content.strip()))
            cur_line += 1

    if include_untracked:
        untracked = subprocess.check_output(
            ["git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard", "--", "apps/desktop"]
        ).decode("utf-8", errors="replace").splitlines()
        for rel in untracked:
            if not is_checked_relpath(rel):
                continue
            path = ROOT / rel
            if not path.is_file():
                continue
            for idx, content in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                reason = check_line(content)
                if reason:
                    findings.append((rel, idx, reason, content.strip()))

    return findings


def scan_files(paths: list[str]) -> list[tuple[str, int, str, str]]:
    findings: list[tuple[str, int, str, str]] = []
    for raw_path in paths:
        p = pathlib.Path(raw_path)
        if not p.is_absolute():
            p = ROOT / p
        try:
            rel = p.resolve().relative_to(ROOT.resolve()).as_posix()
        except ValueError:
            rel = str(p)
        for idx, content in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            reason = check_line(content)
            if reason:
                findings.append((rel, idx, reason, content.strip()))
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--diff", nargs="?", const="HEAD", metavar="BASE_REF", help="Scan added lines in git diff (default BASE_REF=HEAD).")
    mode.add_argument("--staged", action="store_true", help="Scan staged additions (git diff --cached).")
    mode.add_argument("--files", nargs="+", metavar="PATH", help="Scan complete file(s) directly.")
    args = parser.parse_args()

    if args.files:
        findings = scan_files(args.files)
    elif args.staged:
        findings = scan_diff(["--cached"], include_untracked=False)
    else:
        base = args.diff or "HEAD"
        diff_args = [f"{base}..HEAD"] if base != "HEAD" else ["HEAD"]
        findings = scan_diff(diff_args, include_untracked=(base == "HEAD"))

    if findings:
        print("Theme hardcode check FAILED:", file=sys.stderr)
        for rel, line_no, reason, snippet in findings:
            print(f"  {rel}:{line_no}: {reason}", file=sys.stderr)
            print(f"    > {snippet}", file=sys.stderr)
        print("\nUse quesail::activeThemeSpec() tokens or add '// theme-allow: <reason>' if strictly intentional.", file=sys.stderr)
        return 1

    print("Theme hardcode check passed (0 violations).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

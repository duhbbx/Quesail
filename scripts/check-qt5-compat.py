#!/usr/bin/env python3
"""Static check for Qt 6-only or C++20-only constructs that break QUESAIL_WIN7 (Qt 5.15 / C++17)."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CHECK_ROOTS = ("apps", "src", "include", "tests")
ALLOWED_EXTS = {".cpp", ".hpp", ".h", ".mm"}
ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*qt5-compat-allow\s*:")

QT6_IF_RE = re.compile(
    r"^\s*#\s*(?:if|elif)\b.*?(?:"
    r"QT_VERSION\s*>=\s*QT_VERSION_CHECK\(\s*[6-9]\s*|"
    r"QT_VERSION\s*>=\s*0x0[6-9]"
    r")"
)
PP_IF_RE = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
PP_ELSE_RE = re.compile(r"^\s*#\s*else\b")
PP_ELIF_RE = re.compile(r"^\s*#\s*elif\b")
PP_ENDIF_RE = re.compile(r"^\s*#\s*endif\b")
HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

RULES: list[tuple[re.Pattern[str], str]] = [
    (
        re.compile(r"\bQByteArrayView\b"),
        "QByteArrayView requires Qt 6 (use QByteArray or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQAnyStringView\b"),
        "QAnyStringView requires Qt 6 (use QString / QStringView or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"(?:->|\.)typeId\s*\(|\bQVariant::typeId\b"),
        "QVariant::typeId() requires Qt 6 (use userType() for Qt 5.15 / Qt 6 compatibility)",
    ),
    (
        re.compile(r"\bstd::erase_if\s*\("),
        "std::erase_if requires C++20 (Win7 MinGW targets C++17; use std::remove_if + erase)",
    ),
    (
        re.compile(r"\bQRegularExpression::AnchoredMatchOption\b"),
        "QRegularExpression::AnchoredMatchOption requires Qt 6 (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQTimeZone::(?:utc\s*\(|UTC\b)"),
        "QTimeZone::utc()/UTC requires Qt 6.5+ (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0))",
    ),
    (
        re.compile(r"(?:->|\.)toInteger\s*\("),
        "QJsonValue::toInteger() requires Qt 6 (use quesail::jsonInteger() from quesail/json_integer.hpp)",
    ),
]


def strip_comments_and_strings(text: str) -> list[str]:
    """Return lines with comments and string literals blanked out for reliable scanning."""
    out: list[str] = []
    cur: list[str] = []
    i = 0
    n = len(text)
    in_line_comment = False
    in_block_comment = False
    in_string = False
    in_char = False
    escape = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "\n":
            in_line_comment = False
            in_string = False
            in_char = False
            escape = False
            out.append("".join(cur))
            cur.clear()
            i += 1
            continue
        if in_line_comment:
            i += 1
            continue
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 2
            else:
                i += 1
            continue
        if in_string:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_string = False
            i += 1
            continue
        if in_char:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == "'":
                in_char = False
            i += 1
            continue
        if ch == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block_comment = True
            i += 2
            continue
        if ch == '"':
            in_string = True
            cur.append('"')
            i += 1
            continue
        if ch == "'":
            in_char = True
            cur.append("'")
            i += 1
            continue
        cur.append(ch)
        i += 1
    out.append("".join(cur))
    return out


def is_checked_relpath(rel: str) -> bool:
    p = pathlib.PurePosixPath(rel)
    return bool(p.parts) and p.parts[0] in CHECK_ROOTS and p.suffix in ALLOWED_EXTS


def check_file(rel: str, target_lines: set[int] | None, use_index: bool = False) -> list[tuple[str, int, str]]:
    if use_index:
        raw_bytes = subprocess.check_output(["git", "-C", str(ROOT), "show", f":{rel}"])
        content = raw_bytes.decode("utf-8", errors="replace")
    else:
        path = ROOT / rel
        if not path.is_file():
            return []
        content = path.read_text(encoding="utf-8", errors="replace")

    raw_lines = content.splitlines()
    code_lines = strip_comments_and_strings(content)

    # Track preprocessor frames as (is_qt6_guard_branch, had_qt6_in_chain)
    stack: list[list[bool]] = []
    findings: list[tuple[str, int, str]] = []

    for lineno, raw_line in enumerate(raw_lines, start=1):
        code_line = code_lines[lineno - 1] if lineno - 1 < len(code_lines) else ""
        if PP_IF_RE.match(raw_line):
            is_qt6 = bool(QT6_IF_RE.match(raw_line))
            stack.append([is_qt6, is_qt6])
            continue
        if PP_ELIF_RE.match(raw_line):
            if stack:
                is_qt6 = bool(QT6_IF_RE.match(raw_line))
                stack[-1][0] = is_qt6
                stack[-1][1] = stack[-1][1] or is_qt6
            continue
        if PP_ELSE_RE.match(raw_line):
            if stack:
                stack[-1][0] = False
            continue
        if PP_ENDIF_RE.match(raw_line):
            if stack:
                stack.pop()
            continue

        if target_lines is not None and lineno not in target_lines:
            continue
        if any(frame[0] for frame in stack):
            continue
        if ALLOW_MARKER_RE.search(raw_line):
            continue

        for pattern, message in RULES:
            if pattern.search(code_line):
                findings.append((rel, lineno, message))
    return findings


def added_lines_from_diff(diff_args: list[str], staged: bool) -> dict[str, set[int]]:
    cmd = ["git", "-C", str(ROOT), "diff", "--no-color", "-U0", *diff_args, "--", *CHECK_ROOTS]
    raw = subprocess.check_output(cmd).decode("utf-8", errors="replace")
    added: dict[str, set[int]] = {}
    current_file: str | None = None
    cur_line = 0

    for line in raw.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:].strip()
            current_file = rel if is_checked_relpath(rel) else None
            continue
        if line.startswith("+++ "):
            current_file = None
            continue
        m = HUNK_RE.match(line)
        if m:
            cur_line = int(m.group(1))
            continue
        if current_file is None:
            continue
        if line.startswith("+") and not line.startswith("+++"):
            added.setdefault(current_file, set()).add(cur_line)
            cur_line += 1
        elif line.startswith("-") and not line.startswith("---"):
            continue
        elif line.startswith(" "):
            cur_line += 1

    if not staged:
        untracked = subprocess.check_output(
            ["git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard", "--", *CHECK_ROOTS]
        ).decode("utf-8", errors="replace").splitlines()
        for rel in untracked:
            rel = rel.strip()
            if is_checked_relpath(rel):
                added[rel] = set()
    return added


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--staged", action="store_true", help="Check staged C++/ObjC++ additions")
    group.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Check diff additions against ref (default: HEAD)")
    group.add_argument("--all", action="store_true", help="Check all source files under apps/, src/, include/, tests/")
    args = parser.parse_args()

    findings: list[tuple[str, int, str]] = []
    checked_count = 0

    if args.all:
        for base in CHECK_ROOTS:
            base_dir = ROOT / base
            if not base_dir.is_dir():
                continue
            for path in sorted(base_dir.rglob("*")):
                if path.suffix in ALLOWED_EXTS and path.is_file():
                    rel = path.relative_to(ROOT).as_posix()
                    checked_count += 1
                    findings.extend(check_file(rel, None, use_index=False))
    else:
        staged = bool(args.staged)
        diff_args = ["--cached"] if staged else [args.diff or "HEAD"]
        changed = added_lines_from_diff(diff_args, staged=staged)
        for rel, line_set in sorted(changed.items()):
            checked_count += 1
            findings.extend(check_file(rel, line_set or None, use_index=staged))

    if findings:
        print(f"Found {len(findings)} Qt 5.15 / C++17 compatibility issue(s):")
        for rel, lineno, msg in findings:
            print(f"  - {rel}:{lineno}: {msg}")
        return 1

    print(f"Qt 5.15 / C++17 compatibility check passed ({checked_count} file(s) inspected, 0 issues).")
    return 0


if __name__ == "__main__":
    sys.exit(main())

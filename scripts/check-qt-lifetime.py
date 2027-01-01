#!/usr/bin/env python3
"""Static Qt lifetime hygiene gate for apps/desktop.

Checks:
  1. QTimer::singleShot(delay, [this / = / &]) without a receiver QObject* context.
  2. 3-argument connect(sender, signal, [this / = / &]) without a receiver QObject* context.
  3. (Incremental --diff / --staged) Newly added modal .exec() calls inside member functions
     that access `this` member fields (`foo_`) afterwards without a QPointer liveness guard.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DESKTOP_DIR = ROOT / "apps" / "desktop"

SUPPRESS_MARKER = "qt-lifetime-ok:"
MEMBER_FIELD_RE = re.compile(r"\b[a-z][A-Za-z0-9]*_\b")
LAMBDA_CAPTURE_RE = re.compile(r"^\[([^\]]*)\]\s*(?:\(|->|mutable\b|\{)")
RISKY_CAPTURE_TOKENS = {"this", "*this", "=", "&"}
METHOD_SIG_RE = re.compile(
    r"^\s*(?:[\w:<>,*&]+\s+)+([A-Za-z_]\w*)::([A-Za-z_~]\w*)\s*\([^;{]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{"
)


def strip_comments_and_strings(text: str) -> str:
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue
        if ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue
        if ch == '"':
            out.append(" ")
            i += 1
            while i < n:
                if text[i] == "\\" and i + 1 < n:
                    out.append("  ")
                    i += 2
                    continue
                if text[i] == '"':
                    out.append(" ")
                    i += 1
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue
        if ch == "'":
            out.append(" ")
            i += 1
            while i < n:
                if text[i] == "\\" and i + 1 < n:
                    out.append("  ")
                    i += 2
                    continue
                if text[i] == "'":
                    out.append(" ")
                    i += 1
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def find_matching(text: str, open_pos: int, open_ch: str, close_ch: str) -> int:
    depth = 0
    for i in range(open_pos, len(text)):
        if text[i] == open_ch:
            depth += 1
        elif text[i] == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return -1


def split_top_level_args(arg_text: str) -> list[str]:
    args: list[str] = []
    start = 0
    paren = 0
    brace = 0
    bracket = 0
    angle = 0
    i = 0
    n = len(arg_text)
    while i < n:
        ch = arg_text[i]
        if ch == "(":
            paren += 1
        elif ch == ")" and paren > 0:
            paren -= 1
        elif ch == "{":
            brace += 1
        elif ch == "}" and brace > 0:
            brace -= 1
        elif ch == "[":
            bracket += 1
        elif ch == "]" and bracket > 0:
            bracket -= 1
        elif ch == "<" and paren == 0 and brace == 0 and bracket == 0:
            angle += 1
        elif ch == ">" and angle > 0 and paren == 0 and brace == 0 and bracket == 0:
            angle -= 1
        elif ch == "," and paren == 0 and brace == 0 and bracket == 0 and angle == 0:
            args.append(arg_text[start:i].strip())
            start = i + 1
        i += 1
    tail = arg_text[start:].strip()
    if tail:
        args.append(tail)
    return args


def is_risky_lambda_arg(arg: str) -> bool:
    arg = arg.strip()
    if not arg.startswith("["):
        return False
    m = LAMBDA_CAPTURE_RE.match(arg)
    if not m:
        return False
    captures = split_top_level_args(m.group(1))
    for cap in captures:
        tok = cap.strip()
        if tok in RISKY_CAPTURE_TOKENS:
            return True
        if tok.startswith("&") and "=" not in tok and tok[1:].strip():
            # Reference capture of a local variable could dangle if used across async boundary,
            # though here we specifically flag implicit/this captures ([this], [*this], [=], [&]).
            continue
        if "=" in tok:
            rhs = tok.split("=", 1)[1].strip()
            if re.search(r"\bthis\b", rhs):
                return True
    return False


def line_has_suppression(raw_lines: list[str], line_no: int) -> bool:
    idx = line_no - 1
    if 0 <= idx < len(raw_lines) and SUPPRESS_MARKER in raw_lines[idx]:
        return True
    if 0 <= idx - 1 < len(raw_lines) and SUPPRESS_MARKER in raw_lines[idx - 1]:
        return True
    return False


def check_text_rules(rel: str, raw: str, check_exec_lines: set[int] | None = None) -> tuple[list[str], int]:
    """Return (violations, advisory_exec_count)."""
    errors: list[str] = []
    advisory_exec = 0
    clean = strip_comments_and_strings(raw)
    raw_lines = raw.splitlines()

    # Rule 1: QTimer::singleShot(delay, [this / = / &])
    for m in re.finditer(r"QTimer::singleShot\s*\(", clean):
        open_pos = m.end() - 1
        close_pos = find_matching(clean, open_pos, "(", ")")
        if close_pos < 0:
            continue
        args = split_top_level_args(clean[open_pos + 1 : close_pos])
        if len(args) == 2 and is_risky_lambda_arg(args[1]):
            line_no = clean.count("\n", 0, m.start()) + 1
            if not line_has_suppression(raw_lines, line_no):
                errors.append(
                    f"{rel}:{line_no}: QTimer::singleShot lambda captures this/=/& without a context QObject*"
                )

    # Rule 2: 3-argument connect(sender, signal, [this / = / &])
    for m in re.finditer(r"\bconnect\s*\(", clean):
        open_pos = m.end() - 1
        close_pos = find_matching(clean, open_pos, "(", ")")
        if close_pos < 0:
            continue
        args = split_top_level_args(clean[open_pos + 1 : close_pos])
        if len(args) == 3 and is_risky_lambda_arg(args[2]):
            line_no = clean.count("\n", 0, m.start()) + 1
            if not line_has_suppression(raw_lines, line_no):
                errors.append(
                    f"{rel}:{line_no}: 3-arg connect() lambda captures this/=/& without a receiver QObject* context"
                )

    # Rule 3: modal .exec() inside member functions followed by member field access without QPointer.
    if rel != "apps/desktop/main.cpp":
        for m in re.finditer(r"(?m)^\s*(?:[\w:<>,*&]+\s+)+[A-Za-z_]\w*::[A-Za-z_~]\w*\s*\([^;{]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{", clean):
            brace_open = clean.rfind("{", m.start(), m.end())
            if brace_open < 0:
                continue
            brace_close = find_matching(clean, brace_open, "{", "}")
            if brace_close < 0:
                continue
            body = clean[brace_open : brace_close + 1]
            if ".exec()" not in body and "->exec()" not in body:
                continue
            if "QPointer<" in body:
                continue
            for exec_m in re.finditer(r"(?:\.|->)exec\s*\(\s*\)", body):
                abs_pos = brace_open + exec_m.start()
                line_no = clean.count("\n", 0, abs_pos) + 1
                if line_has_suppression(raw_lines, line_no):
                    continue
                after = body[exec_m.end() :]
                # Strip trailing brace only; ignore return lines with no member access.
                if MEMBER_FIELD_RE.search(after):
                    if check_exec_lines is not None:
                        if line_no in check_exec_lines:
                            errors.append(
                                f"{rel}:{line_no}: new modal exec() accesses member fields afterwards without QPointer liveness guard"
                            )
                    else:
                        advisory_exec += 1

    return errors, advisory_exec


def git_changed_desktop_files(staged: bool, diff_base: str | None) -> tuple[list[Path], dict[str, set[int]]]:
    cmd = ["git", "diff", "--unified=0", "--diff-filter=ACMR"]
    if staged:
        cmd.append("--cached")
    elif diff_base:
        cmd.append(diff_base)
    else:
        cmd.append("HEAD")
    cmd.extend(["--", "apps/desktop"])
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        return [], {}

    files: set[str] = set()
    added_lines: dict[str, set[int]] = {}
    cur_file: str | None = None
    cur_line = 0
    for line in proc.stdout.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:].strip()
            if rel.endswith((".cpp", ".hpp")):
                cur_file = rel
                files.add(rel)
                added_lines.setdefault(rel, set())
            else:
                cur_file = None
        elif line.startswith("@@ ") and cur_file:
            m = re.search(r"\+(\d+)(?:,\d+)?", line)
            if m:
                cur_line = int(m.group(1))
        elif cur_file and line.startswith("+") and not line.startswith("+++"):
            added_lines[cur_file].add(cur_line)
            cur_line += 1
    return [ROOT / f for f in sorted(files) if (ROOT / f).is_file()], added_lines


def main() -> int:
    parser = argparse.ArgumentParser(description="Check Qt lambda context & modal exec() lifetime hygiene.")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--all", action="store_true", help="Scan all apps/desktop C/C++ files.")
    group.add_argument("--staged", action="store_true", help="Scan staged apps/desktop changes.")
    group.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Scan diff against REF (default HEAD).")
    args = parser.parse_args()

    added_lines_map: dict[str, set[int]] = {}
    if args.all:
        targets = sorted(p for p in DESKTOP_DIR.rglob("*") if p.suffix in (".cpp", ".hpp") and p.is_file())
    else:
        targets, added_lines_map = git_changed_desktop_files(args.staged, args.diff)

    all_errors: list[str] = []
    advisory_exec = 0
    for path in targets:
        rel = path.relative_to(ROOT).as_posix()
        raw = path.read_text(encoding="utf-8", errors="replace")
        check_lines = None if args.all else added_lines_map.get(rel, set())
        errs, adv = check_text_rules(rel, raw, check_lines)
        all_errors.extend(errs)
        advisory_exec += adv

    if all_errors:
        for err in all_errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    extra = f", advisory legacy exec()={advisory_exec}" if args.all else ""
    print(f"Qt lifetime hygiene check passed ({len(targets)} file(s) inspected{extra}, 0 violations).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

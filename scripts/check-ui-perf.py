#!/usr/bin/env python3
"""Check desktop Qt code for main-thread performance and responsiveness anti-patterns."""

from __future__ import annotations

import argparse
import glob
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

ALLOW_MARKER = "perf-allow:"
PROCESS_EVENTS_ALLOWED_FILES = {
    "apps/desktop/context_menu_mac.mm",
}
HOT_DATA_MODEL_FILES = {
    "apps/desktop/result_model.cpp": ("ResultModel::data", "ResultModel::cellTypeForeground"),
    "apps/desktop/data_pane.cpp": ("DataGridModel::data",),
}

NESTED_LOOP_RE = re.compile(r"\bQEventLoop\b.*(?:\.exec\s*\(|->\s*exec\s*\()")
PROCESS_EVENTS_RE = re.compile(r"\bQ(?:Core|Gui)?Application::processEvents\s*\(")
UNBOUNDED_RESIZE_RE = re.compile(r"->\s*resize(?:Columns|Rows)ToContents\s*\(\s*\)")
ACTIVE_THEME_SPEC_RE = re.compile(r"\bactiveThemeSpec\s*\(")
HOT_REGEX_RE = re.compile(r"\bQRegularExpression\b")


def strip_comments_keep_strings(line: str) -> str:
    out: list[str] = []
    i = 0
    n = len(line)
    in_str = False
    escape = False
    while i < n:
        ch = line[i]
        nxt = line[i + 1] if i + 1 < n else ""
        if in_str:
            out.append(ch)
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == "/" and nxt == "/":
            break
        if ch == "/" and nxt == "*":
            end = line.find("*/", i + 2)
            if end == -1:
                break
            i = end + 2
            continue
        if ch == '"':
            in_str = True
        out.append(ch)
        i += 1
    return "".join(out)


def check_hot_model_functions(rel: str, raw_lines: list[str], clean_lines: list[str]) -> list[str]:
    targets = HOT_DATA_MODEL_FILES.get(rel)
    if not targets:
        return []
    violations: list[str] = []
    active_fn: str | None = None
    brace_depth = 0
    entered = False
    for i, (raw, clean) in enumerate(zip(raw_lines, clean_lines)):
        if active_fn is None:
            for fn in targets:
                if f"{fn}(" in clean:
                    active_fn = fn
                    brace_depth = clean.count("{") - clean.count("}")
                    entered = "{" in clean
                    break
            continue
        if not entered and "{" in clean:
            entered = True
        brace_depth += clean.count("{") - clean.count("}")
        if ALLOW_MARKER not in raw:
            if ACTIVE_THEME_SPEC_RE.search(clean):
                violations.append(
                    f"{rel}:{i + 1}: activeThemeSpec() inside hot path {active_fn} "
                    f"(use ResultModel::gridThemeColors() instead)"
                )
            if HOT_REGEX_RE.search(clean) and "static " not in clean:
                violations.append(
                    f"{rel}:{i + 1}: non-static QRegularExpression inside hot path {active_fn} "
                    f"(hoist to static const or avoid regex in data())"
                )
        if entered and brace_depth <= 0:
            active_fn = None
            entered = False
            brace_depth = 0
    return violations


def check_file(path: Path) -> list[str]:
    rel = path.relative_to(ROOT).as_posix()
    raw_lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    clean_lines = [strip_comments_keep_strings(l) for l in raw_lines]
    violations: list[str] = []

    for i, (raw, clean) in enumerate(zip(raw_lines, clean_lines)):
        if ALLOW_MARKER in raw:
            continue
        if NESTED_LOOP_RE.search(clean):
            violations.append(
                f"{rel}:{i + 1}: nested QEventLoop::exec() risks reentrancy stalls "
                f"(use async signals/postToGui or add '// {ALLOW_MARKER} <reason>')"
            )
        if rel not in PROCESS_EVENTS_ALLOWED_FILES and PROCESS_EVENTS_RE.search(clean):
            violations.append(
                f"{rel}:{i + 1}: direct processEvents() call in production desktop code "
                f"(use async worker/timer or add '// {ALLOW_MARKER} <reason>')"
            )
        if UNBOUNDED_RESIZE_RE.search(clean):
            violations.append(
                f"{rel}:{i + 1}: unbounded resizeColumnsToContents()/resizeRowsToContents() "
                f"(use sampled autoFitGridColumns or add '// {ALLOW_MARKER} <reason>')"
            )

    violations.extend(check_hot_model_functions(rel, raw_lines, clean_lines))
    return violations


def collect_target_files(args: argparse.Namespace) -> list[Path]:
    if args.all:
        paths: list[Path] = []
        for pattern in ("apps/desktop/*.hpp", "apps/desktop/*.cpp", "apps/desktop/*.mm"):
            paths.extend(Path(f) for f in glob.glob(str(ROOT / pattern)))
        return sorted(set(paths))

    cmd = ["git", "-C", str(ROOT), "diff", "--name-only"]
    if args.staged:
        cmd.append("--cached")
    elif args.diff:
        cmd.append(args.diff)
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    paths = []
    for raw in res.stdout.splitlines():
        raw = raw.strip()
        if raw.startswith("apps/desktop/") and raw.endswith((".hpp", ".cpp", ".mm")):
            p = ROOT / raw
            if p.is_file():
                paths.append(p)
    return sorted(set(paths))


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check desktop Qt code for UI smoothness and main-thread stall anti-patterns."
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--all", action="store_true", help="Scan all files in apps/desktop/")
    mode.add_argument("--staged", action="store_true", help="Scan staged files in apps/desktop/")
    mode.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Scan git diff files in apps/desktop/")
    args = parser.parse_args()
    if not (args.all or args.staged or args.diff is not None):
        args.all = True

    files = collect_target_files(args)
    all_violations: list[str] = []
    for path in files:
        all_violations.extend(check_file(path))

    if all_violations:
        for item in all_violations:
            print(f"ERROR: {item}", file=sys.stderr)
        print(
            f"Qt UI performance check failed ({len(all_violations)} violation(s)).",
            file=sys.stderr,
        )
        return 1

    print(f"Qt UI performance check passed ({len(files)} file(s) inspected, 0 violations).")
    return 0


if __name__ == "__main__":
    sys.exit(main())

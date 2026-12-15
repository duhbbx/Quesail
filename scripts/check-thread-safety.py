#!/usr/bin/env python3
"""Verify desktop background worker threads/runnables have exception and lifetime guards."""

from __future__ import annotations

import argparse
import glob
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def find_matching_brace(text: str, open_pos: int) -> int:
    depth = 0
    i = open_pos
    n = len(text)
    in_str = False
    in_line_comment = False
    in_block_comment = False
    escape = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
            i += 1
            continue
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 2
                continue
            i += 1
            continue
        if in_str:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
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
            in_str = True
            i += 1
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def check_file(path: Path) -> list[str]:
    rel = path.relative_to(ROOT).as_posix()
    if rel == "apps/desktop/background_job.hpp":
        return []
    text = path.read_text(encoding="utf-8", errors="replace")
    violations: list[str] = []

    # 1. Check QThread::create([...]{...}) and std::thread([...]{...})
    thread_pat = re.compile(
        r"(QThread::create|quesail::ui::createGuardedThread)\s*\([^[]*(\[[^\]]*\])|"
        r"(?:\bstd::thread\b\s+\w+\s*\(|\bworkerThread_\s*=\s*std::thread\s*\()[^[]*(\[[^\]]*\])"
    )
    for m in thread_pat.finditer(text):
        line_no = text.count("\n", 0, m.start()) + 1
        capture = m.group(2) if m.group(2) is not None else m.group(3)
        creator = m.group(1) or "std::thread"
        if capture and re.search(r"\bthis\b", capture):
            violations.append(
                f"{rel}:{line_no}: raw 'this' captured in worker lambda ({capture}); use QPointer + postToGui"
            )
        if creator == "quesail::ui::createGuardedThread":
            continue
        brace_pos = text.find("{", m.end())
        if brace_pos == -1:
            continue
        close_pos = find_matching_brace(text, brace_pos)
        if close_pos == -1:
            continue
        body = text[brace_pos : close_pos + 1]
        if "quesail::ui::safeRunWorker" in body:
            continue
        has_try = bool(re.search(r"\btry\s*\{", body))
        has_catch_all = bool(re.search(r"catch\s*\(\s*\.\.\.\s*\)", body))
        if not (has_try and has_catch_all):
            violations.append(
                f"{rel}:{line_no}: worker thread missing top-level try/catch(...) or createGuardedThread/safeRunWorker"
            )

    # 2. Check inline QRunnable::run() override definitions
    runnable_pat = re.compile(r"\bvoid\s+run\s*\(\s*\)\s*override\s*\{")
    for m in runnable_pat.finditer(text):
        line_no = text.count("\n", 0, m.start()) + 1
        brace_pos = m.end() - 1
        close_pos = find_matching_brace(text, brace_pos)
        if close_pos == -1:
            continue
        body = text[brace_pos : close_pos + 1]
        if "quesail::ui::safeRunWorker" in body:
            continue
        has_try = bool(re.search(r"\btry\s*\{", body))
        has_catch_all = bool(re.search(r"catch\s*\(\s*\.\.\.\s*\)", body))
        if not (has_try and has_catch_all):
            violations.append(
                f"{rel}:{line_no}: QRunnable::run() override missing try/catch(...) or safeRunWorker"
            )

    return violations


def collect_target_files(args: argparse.Namespace) -> list[Path]:
    if args.all:
        files = sorted(glob.glob(str(ROOT / "apps/desktop/*.[ch]pp")))
        return [Path(f) for f in files]

    cmd = ["git", "-C", str(ROOT), "diff", "--name-only"]
    if args.staged:
        cmd.append("--cached")
    elif args.diff:
        cmd.append(args.diff)
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    paths: list[Path] = []
    for raw in res.stdout.splitlines():
        raw = raw.strip()
        if raw.startswith("apps/desktop/") and (raw.endswith(".cpp") or raw.endswith(".hpp")):
            p = ROOT / raw
            if p.is_file():
                paths.append(p)
    return sorted(set(paths))


def main() -> int:
    parser = argparse.ArgumentParser(description="Check desktop worker threads for exception and lifetime guards.")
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
        print(f"Desktop thread safety check failed ({len(all_violations)} violation(s)).", file=sys.stderr)
        return 1

    print(f"Desktop thread safety check passed ({len(files)} file(s) inspected, 0 violations).")
    return 0


if __name__ == "__main__":
    sys.exit(main())

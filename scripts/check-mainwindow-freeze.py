#!/usr/bin/env python3
"""Enforce MainWindow friend & header freeze ratchet (ADR-0007).

Prevents MainWindow from accumulating new friend declarations or unbounded
member/slot growth. New commands belong in apps/desktop/command_registry.{hpp,cpp}.
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
HEADER = ROOT / "apps/desktop/main_window.hpp"

FRIEND_RE = re.compile(r"^\s*friend\b")
TEST_FRIEND_RE = re.compile(r"^\s*friend\s+class\s+[A-Za-z0-9_]*Test\s*;")

# Ratchet ceilings (only tighten downward; never raise without an ADR update).
MAX_NON_TEST_FRIENDS = 16
MAX_TOTAL_FRIENDS = 22
MAX_HEADER_LINES = 610


def main() -> int:
    if not HEADER.exists():
        print(f"ERROR: missing {HEADER}", file=sys.stderr)
        return 1

    lines = HEADER.read_text(encoding="utf-8").splitlines()
    header_lines = len(lines)
    total_friends = 0
    non_test_friends = 0
    for line in lines:
        if FRIEND_RE.match(line):
            total_friends += 1
            if not TEST_FRIEND_RE.match(line):
                non_test_friends += 1

    errors: list[str] = []
    if non_test_friends > MAX_NON_TEST_FRIENDS:
        errors.append(
            f"non_test_friends={non_test_friends} exceeds ceiling {MAX_NON_TEST_FRIENDS} "
            "(register new commands via CommandRegistry instead of adding MainWindow friends)"
        )
    if total_friends > MAX_TOTAL_FRIENDS:
        errors.append(
            f"total_friends={total_friends} exceeds ceiling {MAX_TOTAL_FRIENDS}"
        )
    if header_lines > MAX_HEADER_LINES:
        errors.append(
            f"header_lines={header_lines} exceeds ceiling {MAX_HEADER_LINES} "
            "(move new state/actions into sibling controllers or CommandRegistry)"
        )

    if errors:
        print("MainWindow freeze check FAILED (ADR-0007):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(
        f"MainWindow freeze check passed "
        f"(non_test_friends={non_test_friends}/{MAX_NON_TEST_FRIENDS}, "
        f"total_friends={total_friends}/{MAX_TOTAL_FRIENDS}, "
        f"lines={header_lines}/{MAX_HEADER_LINES})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

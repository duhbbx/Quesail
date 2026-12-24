#!/usr/bin/env python3
"""Enforce capability-driven QueryPane surface boundaries (ADR-0005).

Prevents ad-hoc engine branching and hardcoded workbench buttons from creeping
back into QueryPane. New engine-specific behaviors must go through:
  - apps/desktop/query_surface_spec.{hpp,cpp}
  - apps/desktop/query_toolbar_extensions.{hpp,cpp}
  - apps/desktop/query_result_surface.{hpp,cpp}
  - apps/desktop/query_pane_*_bar.{hpp,cpp}
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

FORBIDDEN_WORKBENCH_MEMBER_RE = re.compile(
    r"\b(?:search|mongo|mq|graph|olapTs|kv)Workbench_\b"
)

DRIVER_FAMILY_HELPER_RE = re.compile(
    r"\b(?:isMongoFamily|isCqlFamily|isRedisFamily|isGraphDatabase|isSearchService|"
    r"supportsSearchIndexManagement|supportsVectorService|supportsMqWorkbench|"
    r"supportsGraphWorkbench|supportsOlapTsWorkbench|supportsKvBrowser)\s*\("
)

DATABASE_KIND_RE = re.compile(r"\bDatabaseKind::(?!Unknown\b|SQLite\b)[A-Za-z0-9_]+")

# Ratchet ceilings (only tighten downward; never raise without an ADR update).
LIMITS = {
    "apps/desktop/query_pane.hpp": {
        "forbidden_workbench_members": 0,
        "driver_family_helpers": 0,
        "database_kind_refs": 0,
    },
    "apps/desktop/query_pane.cpp": {
        "forbidden_workbench_members": 0,
        "driver_family_helpers": 6,
        "database_kind_refs": 13,
    },
    "apps/desktop/data_pane.cpp": {
        "forbidden_workbench_members": 0,
        "driver_family_helpers": 17,
        "database_kind_refs": 39,
    },
    "apps/desktop/query_context_controller.cpp": {
        "forbidden_workbench_members": 0,
        "driver_family_helpers": 8,
        "database_kind_refs": 3,
    },
    "apps/desktop/navigation_pane.cpp": {
        "forbidden_workbench_members": 0,
        "driver_family_helpers": 3,
        "database_kind_refs": 26,
    },
    "apps/desktop/server_accounts_pane.cpp": {
        "forbidden_workbench_members": 0,
        "driver_family_helpers": 0,
        "database_kind_refs": 3,
    },
}


def strip_cpp_comments(text: str) -> str:
    def repl(match: re.Match[str]) -> str:
        s = match.group(0)
        if s.startswith("//") or s.startswith("/*"):
            return re.sub(r"[^\n]", " ", s)
        return s

    pattern = re.compile(
        r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*.*?\*/',
        re.DOTALL,
    )
    return pattern.sub(repl, text)


def scan_file(rel_path: str) -> dict[str, list[tuple[int, str]]]:
    full_path = ROOT / rel_path
    text = strip_cpp_comments(full_path.read_text(encoding="utf-8"))
    findings: dict[str, list[tuple[int, str]]] = {
        "forbidden_workbench_members": [],
        "driver_family_helpers": [],
        "database_kind_refs": [],
    }
    for lineno, line in enumerate(text.splitlines(), 1):
        for m in FORBIDDEN_WORKBENCH_MEMBER_RE.finditer(line):
            findings["forbidden_workbench_members"].append((lineno, m.group(0)))
        for m in DRIVER_FAMILY_HELPER_RE.finditer(line):
            findings["driver_family_helpers"].append((lineno, m.group(0).rstrip("(").strip()))
        for m in DATABASE_KIND_RE.finditer(line):
            findings["database_kind_refs"].append((lineno, m.group(0)))
    return findings


def main() -> int:
    failed = False
    hints: list[str] = []
    for rel_path, limits in LIMITS.items():
        findings = scan_file(rel_path)
        for category, max_allowed in limits.items():
            items = findings[category]
            count = len(items)
            if count > max_allowed:
                failed = True
                print(
                    f"FAIL {rel_path}: {category} = {count} > ratchet limit {max_allowed}",
                    file=sys.stderr,
                )
                for lineno, tok in items:
                    print(f"  {rel_path}:{lineno}: {tok}", file=sys.stderr)
            elif count < max_allowed:
                hints.append(
                    f"  HINT {rel_path}: {category} shrank {max_allowed} -> {count} (tighten LIMITS)"
                )

    for hint in hints:
        print(hint)

    if failed:
        print(
            "\nQueryPane surface boundary violation. See docs/adr/0005-capability-driven-query-surface.md.\n"
            "Move engine-specific branching into:\n"
            "  - apps/desktop/query_surface_spec.{hpp,cpp}\n"
            "  - apps/desktop/query_toolbar_extensions.{hpp,cpp}\n"
            "  - apps/desktop/query_result_surface.{hpp,cpp}\n"
            "  - apps/desktop/query_pane_*_bar.{hpp,cpp}",
            file=sys.stderr,
        )
        return 1

    print(
        f"QueryPane capability-driven surface boundary check passed ({len(LIMITS)} file(s) inspected, 0 violations)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Enforce capability-driven navigation menu boundaries & handler coverage.

Prevents ad-hoc per-engine SQL context menu blocks from creeping back into
include/quesail/node_actions.hpp, and verifies every NodeAction enum value
(except Separator) is wired in apps/desktop/navigation_actions.cpp.
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
NODE_ACTIONS_HPP = ROOT / "include/quesail/node_actions.hpp"
POLICY_HPP = ROOT / "include/quesail/node_action_policy.hpp"
NAV_ACTIONS_CPP = ROOT / "apps/desktop/navigation_actions.cpp"

# Ratchet ceilings (only tighten downward; never raise to add per-engine branches).
MAX_NODE_ACTIONS_LINES = 1105
MAX_BASE_NODE_ACTIONS_LINES = 415
BASE_KIND_LIMITS = {
    "connection": 1,
    "database": 4,
    "schema": 2,
    "tables": 3,
    "table": 3,
    "views": 2,
    "view": 2,
    "materializedViews": 2,
    "materializedView": 2,
    "columns": 1,
    "column": 1,
    "indexes": 2,
    "index": 4,
    "primaryKey": 0,
    "foreignKey": 0,
    "check": 0,
}


def main() -> int:
    errors: list[str] = []

    node_text = NODE_ACTIONS_HPP.read_text(encoding="utf-8")
    total_lines = len(node_text.splitlines())
    if total_lines > MAX_NODE_ACTIONS_LINES:
        errors.append(
            f"include/quesail/node_actions.hpp has {total_lines} lines "
            f"(limit {MAX_NODE_ACTIONS_LINES}); extend navigation_menu_spec instead"
        )

    start = node_text.find("baseNodeActions(")
    end = node_text.find("inline bool supportsFolderBatchCompile(")
    if start < 0 or end <= start:
        errors.append("Could not locate baseNodeActions(...) body in node_actions.hpp")
    else:
        body = node_text[start:end]
        body_lines = len(body.splitlines())
        if body_lines > MAX_BASE_NODE_ACTIONS_LINES:
            errors.append(
                f"baseNodeActions(...) has {body_lines} lines "
                f"(limit {MAX_BASE_NODE_ACTIONS_LINES}); route SQL nodes via navigation_menu_spec"
            )
        for kind, ceiling in BASE_KIND_LIMITS.items():
            pat = re.compile(r'kind\s*==\s*"' + re.escape(kind) + r'"')
            count = len(pat.findall(body))
            if count > ceiling:
                errors.append(
                    f'baseNodeActions(...) has {count} kind=="{kind}" checks '
                    f"(limit {ceiling}); avoid ad-hoc per-engine menu branches"
                )

    policy_text = POLICY_HPP.read_text(encoding="utf-8")
    m = re.search(r"enum class NodeAction\s*\{(.*?)\};", policy_text, re.S)
    if not m:
        errors.append("Could not locate enum class NodeAction in node_action_policy.hpp")
        enum_actions: list[str] = []
    else:
        enum_actions = [a.strip() for a in m.group(1).split(",") if a.strip()]

    nav_text = NAV_ACTIONS_CPP.read_text(encoding="utf-8")
    handled = set(re.findall(r"case\s+A::(\w+)\s*:", nav_text))
    unhandled = [a for a in enum_actions if a != "Separator" and a not in handled]
    if unhandled:
        errors.append(
            "Unhandled NodeAction enum value(s) in apps/desktop/navigation_actions.cpp: "
            + ", ".join(unhandled)
        )

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(
        f"Navigation menu capability boundary check passed "
        f"(node_actions.hpp={total_lines}/{MAX_NODE_ACTIONS_LINES}, "
        f"base={len(body.splitlines())}/{MAX_BASE_NODE_ACTIONS_LINES}, "
        f"actions={len(enum_actions) - 1} all handled)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

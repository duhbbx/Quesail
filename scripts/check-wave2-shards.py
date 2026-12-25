#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Validate scripts/wave2-shards.json for disjointness and 100% coverage."""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "scripts" / "wave2-shards.json"
LEGACY_BASELINE = ROOT / "scripts" / "legacy-ast-boundary-baseline.json"


def main() -> int:
    data = json.loads(MANIFEST.read_text(encoding="utf-8"))
    frozen = data["frozen_files"]
    shards = data["shards"]
    errors: list[str] = []

    if len(shards) != 10:
        errors.append(f"expected exactly 10 shards, got {len(shards)}")

    frozen_set = set(frozen)
    if len(frozen_set) != len(frozen):
        errors.append("duplicate path in frozen_files")
    for path in frozen:
        if not (ROOT / path).is_file():
            errors.append(f"missing frozen file: {path}")

    seen: dict[str, str] = {}
    total_files = 0
    total_lines = 0
    print(f"{'ID':>2}  {'Shard':<28} {'Tier':<4} {'Files':>5} {'Lines':>7}")
    print("-" * 52)
    for shard in shards:
        sid = shard["id"]
        name = shard["name"]
        tier = shard["tier"]
        files = shard["files"]
        lines = 0
        for path in files:
            full = ROOT / path
            if not full.is_file():
                errors.append(f"shard {name}: missing file {path}")
                continue
            if path in frozen_set:
                errors.append(f"shard {name}: overlaps frozen file {path}")
            if path in seen:
                errors.append(f"overlap between {seen[path]} and {name}: {path}")
            seen[path] = name
            lines += sum(1 for _ in full.open("rb"))
        if shard.get("file_count") != len(files):
            errors.append(f"shard {name}: file_count mismatch ({shard.get('file_count')} != {len(files)})")
        if shard.get("line_count") != lines:
            errors.append(f"shard {name}: line_count mismatch ({shard.get('line_count')} != {lines})")
        total_files += len(files)
        total_lines += lines
        print(f"{sid:>2}  {name:<28} {tier:<4} {len(files):>5} {lines:>7}")
    print("-" * 52)
    print(f"    {'TOTAL':<28} {'':<4} {total_files:>5} {total_lines:>7}")

    # Mandatory 100% coverage checks.
    expected_frontends = sorted(
        str(p.relative_to(ROOT)) for p in (ROOT / "src/sql/compiler/frontends").glob("*.cpp")
    )
    expected_models = sorted(
        str(p.relative_to(ROOT))
        for p in (ROOT / "src/sql/compiler").iterdir()
        if p.is_file() and p.name.startswith("model") and p.suffix in {".hpp", ".cpp"}
    )
    expected_routines = sorted(
        str(p.relative_to(ROOT))
        for p in (ROOT / "src/sql/compiler").iterdir()
        if p.is_file() and p.name.startswith("routine") and p.suffix in {".hpp", ".cpp"}
    )
    baseline_data = json.loads(LEGACY_BASELINE.read_text(encoding="utf-8"))
    expected_legacy = sorted(baseline_data["max_internal_compiler_ast_refs"].keys())

    for label, expected in [
        ("frontends", expected_frontends),
        ("model*", expected_models),
        ("routine*", expected_routines),
        ("legacy-ast-baseline", expected_legacy),
    ]:
        missing = [p for p in expected if p not in seen and p not in frozen_set]
        if missing:
            errors.append(f"uncovered {label} files ({len(missing)}): {missing[:10]}")

    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1

    print(
        f"Wave 2 manifest OK: {len(shards)} disjoint shards, {total_files} files, "
        f"{total_lines} lines, {len(frozen)} frozen files; "
        f"100% coverage ({len(expected_frontends)} frontends, {len(expected_models)} model*, "
        f"{len(expected_routines)} routine*, {len(expected_legacy)} legacy-ast-baseline)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

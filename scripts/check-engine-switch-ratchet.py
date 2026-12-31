#!/usr/bin/env python3
"""Enforce Database virtual method count & switch(DatabaseKind) ratchet (ADR-0006).

Freezes quesail::Database at 33 virtual methods (32 legacy + queryTrait) and
ratchets switch statements branching on driver/kind/DatabaseKind downward.
New engine capabilities must use Driver Traits (include/quesail/driver_traits.hpp)
and declarative manifests (resources/engines/*.json).
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DATABASE_HEADER = ROOT / "include/quesail/database.hpp"

SWITCH_RE = re.compile(r"\bswitch\s*\([^)]*(?:driver|kind|DatabaseKind)[^)]*\)")

# Ratchet ceilings (only tighten downward; never raise without an ADR update).
MAX_DATABASE_VIRTUALS = 33
SWITCH_LIMITS = {
    "src/core": 164,
    "src/drivers": 12,
    "apps/desktop": 90,
}
MAX_SWITCH_TOTAL = 266


def count_database_virtuals() -> int:
    text = DATABASE_HEADER.read_text(encoding="utf-8")
    match = re.search(r"class Database\s*\{(.*?)\n\};", text, re.S)
    if not match:
        raise RuntimeError("Could not locate class Database body in include/quesail/database.hpp")
    return len(re.findall(r"^\s*virtual\b", match.group(1), re.M))


def count_switches(rel_dir: str) -> int:
    base = ROOT / rel_dir
    total = 0
    for path in base.rglob("*"):
        if path.suffix in (".hpp", ".cpp"):
            total += len(SWITCH_RE.findall(path.read_text(encoding="utf-8", errors="ignore")))
    return total


def main() -> int:
    virtuals = count_database_virtuals()
    counts = {d: count_switches(d) for d in SWITCH_LIMITS}
    total_switches = sum(counts.values())

    errors: list[str] = []
    if virtuals > MAX_DATABASE_VIRTUALS:
        errors.append(
            f"Database virtual methods={virtuals} exceeds ceiling {MAX_DATABASE_VIRTUALS} "
            "(add an opt-in Trait in include/quesail/driver_traits.hpp instead)"
        )
    for rel_dir, limit in SWITCH_LIMITS.items():
        if counts[rel_dir] > limit:
            errors.append(
                f"{rel_dir} switch(driver/kind)={counts[rel_dir]} exceeds ceiling {limit} "
                "(use EngineRegistry or Driver Traits instead)"
            )
    if total_switches > MAX_SWITCH_TOTAL:
        errors.append(
            f"total switch(driver/kind)={total_switches} exceeds ceiling {MAX_SWITCH_TOTAL}"
        )

    if errors:
        print("Engine switch & Database virtual ratchet FAILED (ADR-0006):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(
        "Engine switch ratchet passed "
        f"(Database virtuals={virtuals}/{MAX_DATABASE_VIRTUALS}, "
        f"src/core={counts['src/core']}/{SWITCH_LIMITS['src/core']}, "
        f"src/drivers={counts['src/drivers']}/{SWITCH_LIMITS['src/drivers']}, "
        f"apps/desktop={counts['apps/desktop']}/{SWITCH_LIMITS['apps/desktop']}, "
        f"total={total_switches}/{MAX_SWITCH_TOTAL})."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

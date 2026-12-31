#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Checks Schema-First RPC contract drift and legacy monolith growth ratchet (ADR-0010)."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Dict, List

ROOT = Path(__file__).resolve().parent.parent
BASELINE_PATH = ROOT / "scripts" / "rpc-contracts-baseline.json"
GEN_SCRIPT = ROOT / "scripts" / "gen-rpc-contracts.py"


def count_lines(path: Path) -> int:
    text = path.read_text(encoding="utf-8")
    if not text:
        return 0
    return len(text.splitlines())


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify RPC contract codegen sync and legacy monolith ratchet.")
    parser.add_argument("--ratchet", action="store_true", help="Tighten baseline ceilings when legacy files shrink.")
    args = parser.parse_args()

    # Step 1: Verify zero drift between schemas/rpc/*.json and generated C++/Go/TS files.
    gen_res = subprocess.run(
        [sys.executable, str(GEN_SCRIPT), "--check"],
        cwd=str(ROOT),
        capture_output=True,
        text=True,
    )
    if gen_res.stdout:
        print(gen_res.stdout.strip())
    if gen_res.returncode != 0:
        if gen_res.stderr:
            print(gen_res.stderr.strip(), file=sys.stderr)
        return 1

    # Step 2: Enforce legacy hand-written RPC monolith ratchet.
    if not BASELINE_PATH.is_file():
        print(f"Missing baseline file: {BASELINE_PATH}", file=sys.stderr)
        return 1
    data = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))
    legacy: Dict[str, int] = data.get("legacy_files", {})
    violations: List[str] = []
    shrunk: List[str] = []
    updated = False
    summary_parts: List[str] = []

    for rel, ceiling in legacy.items():
        path = ROOT / rel
        if not path.is_file():
            violations.append(f"Missing tracked legacy file: {rel}")
            continue
        actual = count_lines(path)
        summary_parts.append(f"{Path(rel).name}={actual}/{ceiling}")
        if actual > ceiling:
            violations.append(
                f"{rel}: {actual} lines exceeds frozen ceiling {ceiling} "
                "(define new RPC contracts in schemas/rpc/ instead)"
            )
        elif actual < ceiling:
            if args.ratchet:
                legacy[rel] = actual
                updated = True
                shrunk.append(f"{rel}: {ceiling} -> {actual}")
            else:
                shrunk.append(f"{rel}: shrank {ceiling} -> {actual} (run --ratchet)")

    if args.ratchet and updated:
        BASELINE_PATH.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        print("Tightened RPC legacy baseline:")
        for line in shrunk:
            print(f"  {line}")
    elif shrunk:
        for line in shrunk:
            print(f"  HINT {line}")

    if violations:
        print("RPC legacy monolith ratchet FAILED:", file=sys.stderr)
        for v in violations:
            print(f"  - {v}", file=sys.stderr)
        return 1

    print(f"RPC legacy monolith ratchet passed ({', '.join(summary_parts)}).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

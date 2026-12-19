#!/usr/bin/env python3
"""Enforce header include fan-out ratchets and CMake target DAG acyclicity."""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import deque
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BASELINE = ROOT / "scripts" / "include-fanout-baseline.json"
DEFAULT_GRAPH = ROOT / "docs" / "architecture-deps.mmd"

TRACKED_HEADERS = [
    "apps/desktop/components.hpp",
    "apps/desktop/theme_style.hpp",
    "apps/desktop/popup_surface.hpp",
    "apps/desktop/query_pane.hpp",
    "apps/desktop/main_window.hpp",
    "include/quesail/database_types.hpp",
    "include/quesail/memory_diagnostics.hpp",
    "include/quesail/types.hpp",
]

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.MULTILINE)
SYSTEM_QT_RE = re.compile(r'^\s*#\s*include\s*<(Q[A-Za-z0-9_]+)(?:\.h)?>', re.MULTILINE)
CMAKE_TARGET_RE = re.compile(
    r"\b(?:add_library|add_executable)\s*\(\s*([A-Za-z0-9_+-]+)\b", re.MULTILINE
)
CMAKE_LINK_RE = re.compile(
    r"\btarget_link_libraries\s*\(\s*([A-Za-z0-9_+-]+)\s+([^)]*)\)", re.DOTALL
)
CMAKE_KEYWORDS = {
    "PRIVATE", "PUBLIC", "INTERFACE", "OBJECT", "STATIC", "SHARED", "MODULE",
    "IMPORTED", "ALIAS", "EXCLUDE_FROM_ALL", "WIN32", "MACOSX_BUNDLE",
    "MANUAL_FINALIZATION",
}


def resolve_local_include(source: Path, inc: str, root: Path) -> Path | None:
    candidates = [
        source.parent / inc,
        root / "include" / inc,
        root / "apps" / "desktop" / inc,
        root / "src" / "core" / inc,
        root / "src" / "drivers" / inc,
    ]
    for cand in candidates:
        if cand.is_file():
            try:
                resolved = cand.resolve()
                resolved.relative_to(root.resolve())
                return resolved
            except ValueError:
                return None
    return None


def compute_header_fanout(header_rel: str, root: Path = ROOT) -> dict[str, int]:
    start = (root / header_rel).resolve()
    if not start.is_file():
        return {"direct_local": 0, "transitive_local": 0, "transitive_qt": 0}
    seen: set[Path] = {start}
    qt_headers: set[str] = set()
    queue: deque[Path] = deque([start])
    direct_local = 0
    first = True
    while queue:
        cur = queue.popleft()
        text = cur.read_text(encoding="utf-8", errors="replace")
        for qt in SYSTEM_QT_RE.findall(text):
            qt_headers.add(qt)
        for inc in INCLUDE_RE.findall(text):
            target = resolve_local_include(cur, inc, root)
            if target is None or target == start:
                continue
            if first:
                direct_local += 1
            if target not in seen:
                seen.add(target)
                queue.append(target)
        first = False
    return {
        "direct_local": direct_local,
        "transitive_local": len(seen) - 1,
        "transitive_qt": len(qt_headers),
    }


def collect_cmake_files(root: Path = ROOT) -> list[Path]:
    files: list[Path] = []
    cm = root / "CMakeLists.txt"
    if cm.is_file():
        files.append(cm)
    cmake_dir = root / "cmake"
    if cmake_dir.is_dir():
        files.extend(sorted(cmake_dir.glob("Quesail*.cmake")))
    for sub in sorted((root / "src" / "sql").glob("*/CMakeLists.txt")):
        files.append(sub)
    return files


def strip_cmake_comments(text: str) -> str:
    out: list[str] = []
    for line in text.splitlines():
        if "#" in line:
            line = line.split("#", 1)[0]
        out.append(line)
    return "\n".join(out)


def parse_cmake_target_graph(cmake_files: list[Path]) -> tuple[set[str], dict[str, set[str]]]:
    targets: set[str] = set()
    raw_edges: dict[str, set[str]] = {}
    for path in cmake_files:
        text = strip_cmake_comments(path.read_text(encoding="utf-8", errors="replace"))
        for m in CMAKE_TARGET_RE.finditer(text):
            name = m.group(1)
            if name.startswith("quesail") and "$" not in name:
                targets.add(name)
        for m in CMAKE_LINK_RE.finditer(text):
            src = m.group(1)
            if not src.startswith("quesail") or "$" in src:
                continue
            body = m.group(2)
            for tok in re.split(r"[\s\"]+", body):
                tok = tok.strip()
                if not tok or tok in CMAKE_KEYWORDS or "$" in tok or "::" in tok or tok.startswith("-"):
                    continue
                if tok.startswith("quesail") and tok != src:
                    raw_edges.setdefault(src, set()).add(tok)
    edges = {
        src: {dst for dst in dsts if dst in targets and dst != src}
        for src, dsts in raw_edges.items()
        if src in targets
    }
    return targets, {k: v for k, v in sorted(edges.items()) if v}


def find_cycles(targets: set[str], edges: dict[str, set[str]]) -> list[list[str]]:
    state: dict[str, int] = {}  # 0=unvisited, 1=visiting, 2=done
    stack: list[str] = []
    cycles: list[list[str]] = []

    def dfs(node: str) -> None:
        state[node] = 1
        stack.append(node)
        for nxt in sorted(edges.get(node, ())):
            st = state.get(nxt, 0)
            if st == 0:
                dfs(nxt)
            elif st == 1:
                pos = stack.index(nxt)
                cycles.append(stack[pos:] + [nxt])
        stack.pop()
        state[node] = 2

    for t in sorted(targets):
        if state.get(t, 0) == 0:
            dfs(t)
    return cycles


def render_mermaid(targets: set[str], edges: dict[str, set[str]]) -> str:
    # Focus the diagram on core libraries & desktop/app targets (exclude individual *-tests leaves)
    def keep(name: str) -> bool:
        return not (name.endswith("-tests") or name.endswith("-test") or name.endswith("-regression") or name.endswith("-fuzzer"))

    kept_targets = sorted(t for t in targets if keep(t))
    kept_set = set(kept_targets)
    lines = [
        "```mermaid",
        "flowchart LR",
    ]
    for src in sorted(edges):
        if src not in kept_set:
            continue
        for dst in sorted(edges[src]):
            if dst not in kept_set:
                continue
            src_id = src.replace("-", "_")
            dst_id = dst.replace("-", "_")
            lines.append(f'    {src_id}["{src}"] --> {dst_id}["{dst}"]')
    lines.append("```")
    lines.append("")
    return "\n".join(lines)


def evaluate_fanout(actual: dict[str, dict[str, int]], baseline: dict) -> list[str]:
    base_headers = baseline.get("headers", {})
    errors: list[str] = []
    for rel, metrics in sorted(actual.items()):
        if rel not in base_headers:
            continue
        b = base_headers[rel]
        for key in ("direct_local", "transitive_local", "transitive_qt"):
            allowed = int(b.get(key, metrics[key]))
            if metrics[key] > allowed:
                errors.append(f"{rel}: {key}={metrics[key]} exceeds baseline {allowed}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Enforce header include fan-out ratchet and CMake target DAG.")
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--graph", type=Path, default=DEFAULT_GRAPH)
    parser.add_argument("--check", action="store_true", help="Verify fan-out ratchet against baseline")
    parser.add_argument("--ratchet", action="store_true", help="Write/tighten fan-out baseline JSON")
    parser.add_argument("--generate-graph", action="store_true", help="Generate docs/architecture-deps.mmd")
    parser.add_argument("--check-graph", action="store_true", help="Assert zero target cycles and graph is up-to-date")
    args = parser.parse_args()

    if not any((args.check, args.ratchet, args.generate_graph, args.check_graph)):
        args.check = True
        args.check_graph = True

    actual = {rel: compute_header_fanout(rel, ROOT) for rel in TRACKED_HEADERS}
    baseline = json.loads(args.baseline.read_text(encoding="utf-8")) if args.baseline.is_file() else {"version": 1, "headers": {}}

    if args.ratchet:
        new_headers: dict[str, dict[str, int]] = {}
        old_headers = baseline.get("headers", {})
        for rel, metrics in sorted(actual.items()):
            if rel in old_headers:
                new_headers[rel] = {
                    k: min(int(old_headers[rel].get(k, metrics[k])), metrics[k])
                    for k in ("direct_local", "transitive_local", "transitive_qt")
                }
            else:
                new_headers[rel] = metrics
        baseline = {"version": 1, "headers": new_headers}
        args.baseline.write_text(json.dumps(baseline, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"Updated include fan-out baseline: {args.baseline}")

    failed = False
    if args.check:
        errors = evaluate_fanout(actual, baseline)
        if errors:
            for err in errors:
                print(f"ERROR: {err}", file=sys.stderr)
            failed = True
        else:
            print(f"Include fan-out check passed ({len(actual)} tracked header(s), 0 regressions).")

    if args.generate_graph or args.check_graph:
        cmake_files = collect_cmake_files(ROOT)
        targets, edges = parse_cmake_target_graph(cmake_files)
        cycles = find_cycles(targets, edges)
        if cycles:
            for cyc in cycles:
                print(f"ERROR: CMake target dependency cycle: {' -> '.join(cyc)}", file=sys.stderr)
            return 1
        mermaid = render_mermaid(targets, edges)
        if args.generate_graph:
            args.graph.parent.mkdir(parents=True, exist_ok=True)
            args.graph.write_text(mermaid, encoding="utf-8")
            print(f"Generated target dependency graph: {args.graph} ({len(targets)} targets, 0 cycles).")
        elif args.check_graph:
            if not args.graph.is_file():
                print(f"ERROR: missing {args.graph}; run with --generate-graph", file=sys.stderr)
                failed = True
            elif args.graph.read_text(encoding="utf-8") != mermaid:
                print(
                    f"ERROR: {args.graph} is out of date; run python3 scripts/check-include-fanout.py --generate-graph",
                    file=sys.stderr,
                )
                failed = True
            else:
                print(f"Target dependency DAG check passed ({len(targets)} targets, 0 cycles, graph synced).")

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

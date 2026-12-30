#!/usr/bin/env python3
"""Static check for cross-TU ODR duplicate type definitions in include/, src/, and apps/."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
BASELINE_PATH = ROOT / "scripts" / "odr-types-baseline.json"
SCAN_ROOTS = ("include", "src", "apps")
SCAN_EXTS = {".hpp", ".h", ".cpp", ".cc", ".cxx", ".mm"}
ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*odr-allow\s*:")

PP_IF_RE = re.compile(r"^\s*#\s*(if|ifdef|ifndef)\b(.*)$")
PP_ELIF_RE = re.compile(r"^\s*#\s*elif\b(.*)$")
PP_ELSE_RE = re.compile(r"^\s*#\s*else\b")
PP_ENDIF_RE = re.compile(r"^\s*#\s*endif\b")

NAMESPACE_RE = re.compile(r"^\s*(?:inline\s+)?namespace\s+([A-Za-z_]\w*(?:::[A-Za-z_]\w*)*)?\s*\{")
ANON_NAMESPACE_RE = re.compile(r"^\s*(?:inline\s+)?namespace\s*\{")
EXTERN_C_RE = re.compile(r'^\s*extern\s+"C"\s*\{')
TEMPLATE_RE = re.compile(r"^\s*template\s*<")

# Matches struct/class/union/enum class/enum struct/enum definitions (not forward declarations).
# Preserves full qualified name (e.g. Outer::Inner) so nested out-of-line defs do not collide with Outer.
TYPE_DEF_RE = re.compile(
    r"^\s*(?:typedef\s+)?(?:alignas\([^)]*\)\s+)?"
    r"(struct|class|union|enum\s+class|enum\s+struct|enum)\s+"
    r"(?:\[\[[^\]]*\]\]\s+)*"
    r"(?:[A-Z0-9_]+_EXPORT\s+|Q_[A-Z_]+\s+)?"
    r"([A-Za-z_]\w*(?:::[A-Za-z_]\w*)*)"
    r"(?:\s+final)?\s*"
    r"(?::[^{;]+)?\{"
)

PLATFORM_MACRO_RE = re.compile(
    r"\b(?:_WIN32|_WIN64|__APPLE__|__linux__|__unix__|Q_OS_WIN|Q_OS_MAC|Q_OS_MACOS|Q_OS_LINUX|QUESAIL_WIN7)\b"
)


def strip_comments_and_strings(text: str) -> list[str]:
    """Strip comments and string/char literal bodies while preserving line numbers."""
    out: list[str] = []
    cur: list[str] = []
    i = 0
    n = len(text)
    in_line = False
    in_block = False
    in_str = False
    in_char = False
    esc = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "\n":
            in_line = False
            in_str = False
            in_char = False
            esc = False
            out.append("".join(cur))
            cur.clear()
            i += 1
            continue
        if in_line:
            i += 1
            continue
        if in_block:
            if ch == "*" and nxt == "/":
                in_block = False
                i += 2
            else:
                i += 1
            continue
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
                cur.append('"')
            i += 1
            continue
        if in_char:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == "'":
                in_char = False
                cur.append("'")
            i += 1
            continue
        if ch == "/" and nxt == "/":
            in_line = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block = True
            i += 2
            continue
        if ch == '"':
            in_str = True
            cur.append('"')
            i += 1
            continue
        if ch == "'":
            in_char = True
            cur.append("'")
            i += 1
            continue
        cur.append(ch)
        i += 1
    out.append("".join(cur))
    return out


def normalize_platform_guard(pp_stack: list[tuple[str, bool]]) -> str | None:
    """Return a coarse platform tag if active branch is strictly platform-exclusive."""
    tags: list[str] = []
    for cond, negated in pp_stack:
        if not PLATFORM_MACRO_RE.search(cond):
            continue
        prefix = "!" if negated else ""
        compact = re.sub(r"\s+", "", cond)
        tags.append(f"{prefix}{compact}")
    return "|".join(tags) if tags else None


def extract_types_from_text(rel: str, text: str) -> list[tuple[str, str, int, str, str | None]]:
    """Return list of (qualified_name, kind, lineno, rel_path, platform_guard)."""
    raw_lines = text.splitlines()
    code_lines = strip_comments_and_strings(text)

    # Scope stack entries: (kind, name, brace_depth_at_open)
    # kind in {"namespace", "anon_namespace", "extern_c", "other"}
    scopes: list[tuple[str, str, int]] = []
    pp_stack: list[tuple[str, bool]] = []
    brace_depth = 0
    pending_template = False
    pending_anon_ns = False
    pending_ns_name: str | None = None
    pending_type: tuple[str, str, int, bool] | None = None  # (kind, name, lineno, allowed)
    in_pp_continuation = False

    results: list[tuple[str, str, int, str, str | None]] = []

    for lineno, raw_line in enumerate(raw_lines, start=1):
        code_line = code_lines[lineno - 1] if lineno - 1 < len(code_lines) else ""
        stripped = code_line.strip()
        allowed = bool(ALLOW_MARKER_RE.search(raw_line))

        if in_pp_continuation:
            in_pp_continuation = raw_line.rstrip().endswith("\\")
            continue

        if not stripped:
            continue

        # Preprocessor tracking (only care about platform guards).
        m_if = PP_IF_RE.match(raw_line)
        if m_if:
            pp_stack.append((m_if.group(2).strip(), m_if.group(1) == "ifndef"))
            in_pp_continuation = raw_line.rstrip().endswith("\\")
            continue
        m_elif = PP_ELIF_RE.match(raw_line)
        if m_elif:
            if pp_stack:
                pp_stack[-1] = (m_elif.group(1).strip(), False)
            in_pp_continuation = raw_line.rstrip().endswith("\\")
            continue
        if PP_ELSE_RE.match(raw_line):
            if pp_stack:
                cond, neg = pp_stack[-1]
                pp_stack[-1] = (cond, not neg)
            in_pp_continuation = raw_line.rstrip().endswith("\\")
            continue
        if PP_ENDIF_RE.match(raw_line):
            if pp_stack:
                pp_stack.pop()
            in_pp_continuation = raw_line.rstrip().endswith("\\")
            continue
        if stripped.startswith("#"):
            in_pp_continuation = raw_line.rstrip().endswith("\\")
            continue

        # Determine if current scope is namespace-level (not inside a class/struct/function/anon namespace).
        in_non_ns = any(k in ("anon_namespace", "other") for k, _, _ in scopes)
        ns_prefix = "::".join(name for k, name, _ in scopes if k == "namespace" and name)

        if not in_non_ns:
            # Handle template<...> specialization / primary template header before struct/class.
            if TEMPLATE_RE.match(stripped):
                # Check for explicit full specialization `template<>` or template definition.
                if re.search(r";\s*$", stripped):
                    pending_template = False
                elif "{" not in stripped:
                    pending_template = True
                    # Still might be a one-line `template <...> struct Foo { ... };`
                else:
                    # Inline template definition on same line: skip recording as non-template ODR collision.
                    pending_template = False
                    # Fall through to brace tracking.

            # Multi-line namespace opener: `namespace foo` followed by `{` on next line.
            if pending_ns_name is not None and stripped.startswith("{"):
                scopes.append(("namespace", pending_ns_name, brace_depth + 1))
                pending_ns_name = None
                brace_depth += code_line.count("{") - code_line.count("}")
                continue
            if pending_anon_ns and stripped.startswith("{"):
                scopes.append(("anon_namespace", "", brace_depth + 1))
                pending_anon_ns = False
                brace_depth += code_line.count("{") - code_line.count("}")
                continue
            if pending_type is not None:
                if stripped.startswith("{"):
                    tkind, tname, tline, tallowed = pending_type
                    pending_type = None
                    if not tallowed and not pending_template:
                        qname = f"{ns_prefix}::{tname}" if ns_prefix else tname
                        results.append((qname, tkind, tline, rel, normalize_platform_guard(pp_stack)))
                    pending_template = False
                    scopes.append(("other", tname, brace_depth + 1))
                    # Process remaining braces on this line.
                    brace_depth += code_line.count("{") - code_line.count("}")
                    while scopes and brace_depth < scopes[-1][2]:
                        scopes.pop()
                    continue
                if stripped.endswith(";") and "{" not in stripped:
                    pending_type = None
                    pending_template = False
                    continue

            # Anonymous namespace on one line.
            m_anon = ANON_NAMESPACE_RE.match(stripped)
            if m_anon:
                scopes.append(("anon_namespace", "", brace_depth + 1))
                brace_depth += 1
                tail = stripped[m_anon.end() :].strip()
                if tail:
                    # Only track braces inside anonymous namespace; don't emit types.
                    brace_depth = max(0, brace_depth + tail.count("{") - tail.count("}"))
                    while scopes and brace_depth < scopes[-1][2]:
                        scopes.pop()
                continue
            if re.match(r"^(?:inline\s+)?namespace\s*$", stripped):
                pending_anon_ns = True
                continue

            # Named namespace on one line.
            m_ns = NAMESPACE_RE.match(stripped)
            if m_ns and m_ns.group(1):
                ns_name = m_ns.group(1)
                scopes.append(("namespace", ns_name, brace_depth + 1))
                brace_depth += 1
                tail = stripped[m_ns.end() :].strip()
                if tail:
                    # Handle inline single-line `namespace foo { struct Bar { ... }; }`
                    m_tail_type = TYPE_DEF_RE.match(tail)
                    if m_tail_type and "=" not in tail[: m_tail_type.end() - 1] and "(" not in tail[: m_tail_type.end() - 1]:
                        tname = m_tail_type.group(2)
                        tkind = re.sub(r"\s+", " ", m_tail_type.group(1))
                        if not allowed and "::" not in tname:
                            full_ns = f"{ns_prefix}::{ns_name}" if ns_prefix else ns_name
                            results.append((f"{full_ns}::{tname}", tkind, lineno, rel, normalize_platform_guard(pp_stack)))
                    brace_depth = max(0, brace_depth + tail.count("{") - tail.count("}"))
                    while scopes and brace_depth < scopes[-1][2]:
                        scopes.pop()
                continue
            m_ns_bare = re.match(r"^(?:inline\s+)?namespace\s+([A-Za-z_]\w*(?:::[A-Za-z_]\w*)*)\s*$", stripped)
            if m_ns_bare:
                pending_ns_name = m_ns_bare.group(1)
                continue

            if EXTERN_C_RE.match(stripped):
                scopes.append(("extern_c", "", brace_depth + 1))
                brace_depth += code_line.count("{") - code_line.count("}")
                while scopes and brace_depth < scopes[-1][2]:
                    scopes.pop()
                continue

            # Skip friend/using/typedef aliases without brace body.
            if re.match(r"^(?:friend|using)\b", stripped):
                brace_depth = max(0, brace_depth + code_line.count("{") - code_line.count("}"))
                while scopes and brace_depth < scopes[-1][2]:
                    scopes.pop()
                continue

            # Skip lines containing `template <...>` right before struct/class (we don't flag templates).
            if pending_template and re.match(r"^(?:struct|class|union)\b", stripped):
                if "{" in stripped:
                    pending_template = False
                    scopes.append(("other", "", brace_depth + 1))
                    brace_depth += code_line.count("{") - code_line.count("}")
                    while scopes and brace_depth < scopes[-1][2]:
                        scopes.pop()
                    continue
                if stripped.endswith(";"):
                    pending_template = False
                    continue

            # Skip variable/function declarations like `struct Foo bar;` or `class Foo* fn() {`.
            is_template_line = bool(TEMPLATE_RE.match(stripped))
            if not is_template_line and not pending_template:
                m_type = TYPE_DEF_RE.match(stripped)
                if m_type:
                    tkind = re.sub(r"\s+", " ", m_type.group(1))
                    tname = m_type.group(2)
                    # Reject lines that look like `struct Foo x = {` or `enum Foo bar() {`.
                    prefix_before_brace = stripped[: m_type.end() - 1]
                    if "=" not in prefix_before_brace and "(" not in prefix_before_brace:
                        # Skip out-of-line nested type definitions (e.g. `class Outer::Inner {`) because
                        # their uniqueness is already scoped to Outer's declaration in its header.
                        if not allowed and "::" not in tname:
                            qname = f"{ns_prefix}::{tname}" if ns_prefix else tname
                            results.append((qname, tkind, lineno, rel, normalize_platform_guard(pp_stack)))
                        scopes.append(("other", tname, brace_depth + 1))
                        brace_depth += code_line.count("{") - code_line.count("}")
                        while scopes and brace_depth < scopes[-1][2]:
                            scopes.pop()
                        continue

                # Handle multi-line type definition header (`struct Foo` / `class Foo final : public Bar` then `{` on next line).
                m_type_head = re.match(
                    r"^(?:alignas\([^)]*\)\s+)?(struct|class|union|enum\s+class|enum\s+struct|enum)\s+"
                    r"(?:\[\[[^\]]*\]\]\s+)*"
                    r"(?:[A-Z0-9_]+_EXPORT\s+|Q_[A-Z_]+\s+)?"
                    r"([A-Za-z_]\w*(?:::[A-Za-z_]\w*)*)"
                    r"(?:\s+final)?"
                    r"(?:\s*:[^{;=]*)?\s*$",
                    stripped,
                )
                if m_type_head and not stripped.endswith(";"):
                    tkind = re.sub(r"\s+", " ", m_type_head.group(1))
                    tname = m_type_head.group(2)
                    pending_type = (tkind, tname, lineno, allowed or ("::" in tname))
                    continue

            if pending_template and stripped.endswith(";"):
                pending_template = False

        # Generic brace tracking for nested scopes.
        opens = code_line.count("{")
        closes = code_line.count("}")
        if opens > 0 and not in_non_ns:
            # Entering a function or block body at namespace scope.
            for _ in range(opens):
                scopes.append(("other", "", brace_depth + 1))
                brace_depth += 1
            for _ in range(closes):
                brace_depth = max(0, brace_depth - 1)
                while scopes and brace_depth < scopes[-1][2]:
                    scopes.pop()
        else:
            brace_depth = max(0, brace_depth + opens - closes)
            while scopes and brace_depth < scopes[-1][2]:
                scopes.pop()

        # Cancel stale pending headers on unrelated semicolons.
        if stripped.endswith(";"):
            pending_ns_name = None
            pending_anon_ns = False
            pending_type = None
            pending_template = False

    return results


def is_mutually_exclusive_platform(guards: list[str | None]) -> bool:
    """Return True if all definitions carry distinct negated/positive platform guards."""
    if any(g is None for g in guards):
        return False
    # Simple conservative check: if one is e.g. "_WIN32" and another is "!_WIN32", or distinct OS macros.
    normalized = [g for g in guards if g is not None]
    if len(set(normalized)) != len(normalized):
        return False
    os_keys = []
    for g in normalized:
        if "_WIN32" in g or "_WIN64" in g or "Q_OS_WIN" in g:
            os_keys.append("neg_win" if g.startswith("!") else "win")
        elif "__APPLE__" in g or "Q_OS_MAC" in g:
            os_keys.append("neg_mac" if g.startswith("!") else "mac")
        elif "__linux__" in g or "Q_OS_LINUX" in g:
            os_keys.append("neg_linux" if g.startswith("!") else "linux")
        else:
            return False
    if len(set(os_keys)) == len(os_keys):
        # Allow win/mac/linux or x / neg_x pairs.
        pos = {k for k in os_keys if not k.startswith("neg_")}
        neg = {k[4:] for k in os_keys if k.startswith("neg_")}
        if not neg:
            return True
        if len(os_keys) == 2 and pos == neg:
            return True
    return False


def find_duplicates(
    root: pathlib.Path,
) -> tuple[int, list[tuple[str, list[tuple[str, int, str]]]]]:
    defs: dict[str, list[tuple[str, int, str, str | None]]] = {}
    scanned = 0
    for base in SCAN_ROOTS:
        base_dir = root / base
        if not base_dir.is_dir():
            continue
        for path in sorted(base_dir.rglob("*")):
            if path.suffix not in SCAN_EXTS or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            text = path.read_text(encoding="utf-8", errors="replace")
            scanned += 1
            for qname, tkind, lineno, rpath, guard in extract_types_from_text(rel, text):
                defs.setdefault(qname, []).append((rpath, lineno, tkind, guard))

    collisions: list[tuple[str, list[tuple[str, int, str]]]] = []
    for qname, entries in sorted(defs.items()):
        distinct_files = {e[0] for e in entries}
        if len(distinct_files) < 2:
            continue
        guards = [e[3] for e in entries]
        if is_mutually_exclusive_platform(guards):
            continue
        collisions.append((qname, [(e[0], e[1], e[2]) for e in entries]))
    return scanned, collisions


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--all", action="store_true", help="Scan all files under include/, src/, apps/")
    parser.add_argument("--root", default=str(ROOT), help="Repository root to scan")
    parser.add_argument("--baseline", default=None, help="Optional baseline JSON path (defaults to scripts/odr-types-baseline.json when scanning ROOT)")
    parser.add_argument("--write-baseline", action="store_true", help="Write current findings to scripts/odr-types-baseline.json")
    args = parser.parse_args()

    root = pathlib.Path(args.root).resolve()
    scanned, collisions = find_duplicates(root)

    if args.write_baseline:
        data = {
            "description": "Ratchet baseline of pre-existing cross-TU duplicate type names; must only shrink.",
            "entries": sorted(qname for qname, _ in collisions),
        }
        BASELINE_PATH.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        print(f"Wrote {len(data['entries'])} baseline entry(ies) to {BASELINE_PATH.relative_to(ROOT).as_posix()}.")
        return 0

    baseline_set: set[str] = set()
    baseline_file = pathlib.Path(args.baseline) if args.baseline else (BASELINE_PATH if root == ROOT.resolve() else None)
    if baseline_file and baseline_file.is_file():
        loaded = json.loads(baseline_file.read_text(encoding="utf-8"))
        baseline_set = set(loaded.get("entries", []))

    new_collisions = [(qname, entries) for qname, entries in collisions if qname not in baseline_set]
    stale = sorted(baseline_set - {qname for qname, _ in collisions})

    if new_collisions:
        print(f"Found {len(new_collisions)} NEW cross-TU ODR duplicate type definition(s):")
        for qname, entries in new_collisions:
            print(f"  - {qname}:")
            for rel, lineno, tkind in entries:
                print(f"      {rel}:{lineno} ({tkind})")
        print("Rename one type, move it into an anonymous namespace, or annotate with '// odr-allow: <reason>'.")
        return 1

    suffix = f", {len(baseline_set)} ratcheted legacy" if baseline_set else ""
    if stale:
        suffix += f", {len(stale)} resolved (run --write-baseline to tighten)"
    print(f"Cross-TU ODR type check passed ({scanned} file(s) inspected, 0 new duplicates{suffix}).")
    return 0


if __name__ == "__main__":
    sys.exit(main())

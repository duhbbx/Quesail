#!/usr/bin/env python3
"""Read-only SQL Lab corpus pull, triage, and local Quesail recheck tool.

Never mutates or writes to the remote SQL Lab server.
"""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import json
import pathlib
import re
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from typing import Any

DEFAULT_BASE_URL = "http://127.0.0.1:18766"
DEFAULT_DIALECTS = (
    "dameng,postgresql,opengauss,mysql,mariadb,oracle,"
    "sqlserver,clickhouse,duckdb,sparksql,hive,snowflake"
)
DEFAULT_CLI_BIN = "build/bin/quesail-sql"
DEFAULT_OUT = "/tmp/sql-lab-snapshot.json"
DEFAULT_REPORT = "/tmp/sql-lab-triage.md"

CATALOG_MISSING_RULES = {"UnknownColumn", "UnknownTable", "AmbiguousColumn"}
LINE_COL_PREFIX_RE = re.compile(r"^L\d+:\d+\s+\[[^\]]+\]\s*")
SINGLE_QUOTED_RE = re.compile(r"'(?:''|[^'])*'")
DOUBLE_QUOTED_RE = re.compile(r'"(?:""|[^"])*"')
MULTISPACE_RE = re.compile(r"\s+")
UNION_WORD_RE = re.compile(r"\bUNION\b", re.IGNORECASE)
UNSUPPORTED_FAMILY_RE = re.compile(
    r"^(statement family is not supported by the local parser:\s*)(\S+)(.*)$",
    re.IGNORECASE,
)
UNRECOGNIZED_START_RE = re.compile(
    r"^(unrecognized SQL statement start:\s*)(\S+)(.*)$",
    re.IGNORECASE,
)
MISPLACED_CLAUSE_RE = re.compile(
    r"^(unsupported or misplaced clause:\s*)(\S+)(.*)$",
    re.IGNORECASE,
)
INVALID_ARG_COUNT_RE = re.compile(
    r"^(invalid argument count for\s+)([A-Za-z0-9_$.]+)(.*)$",
    re.IGNORECASE,
)
SCRAPER_MARKER_PATTERNS = (
    ("omitted_marker", re.compile(r"--\s*omitted\b|/\*\s*\.\.\.\s*\*/", re.IGNORECASE)),
    ("template_braces", re.compile(r"\{\{|\}\}")),
    ("harness_hash_tag", re.compile(r"(?:^|\n)\s*#\s*#(?:begin|end)\b", re.IGNORECASE)),
    ("conflict_or_heredoc", re.compile(r"<<<")),
)


def fetch_json(url: str, timeout: float = 30.0) -> Any:
    req = urllib.request.Request(url, headers={"Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        raw = resp.read().decode("utf-8", errors="replace")
    return json.loads(raw)


def normalize_message(rule_id: str, message: str) -> str:
    msg = LINE_COL_PREFIX_RE.sub("", (message or "").strip())
    msg = MULTISPACE_RE.sub(" ", msg)
    if not msg:
        return f"<{rule_id or 'Unknown'}>"

    for pat in (UNSUPPORTED_FAMILY_RE, UNRECOGNIZED_START_RE, MISPLACED_CLAUSE_RE, INVALID_ARG_COUNT_RE):
        m = pat.match(msg)
        if m:
            return f"{m.group(1)}{m.group(2).upper()}{m.group(3)}"

    msg = SINGLE_QUOTED_RE.sub("'<STR>'", msg)
    msg = DOUBLE_QUOTED_RE.sub('"<IDENT>"', msg)
    return msg


def primary_diagnostic(item: dict[str, Any]) -> tuple[str, str]:
    diags = item.get("last_diagnostics") or []
    if isinstance(diags, list):
        for diag in diags:
            if not isinstance(diag, dict):
                continue
            sev = str(diag.get("severity") or "").lower()
            if sev in ("", "error"):
                return (
                    str(diag.get("ruleId") or "Unknown"),
                    str(diag.get("message") or "").strip(),
                )
        if diags and isinstance(diags[0], dict):
            return (
                str(diags[0].get("ruleId") or "Unknown"),
                str(diags[0].get("message") or "").strip(),
            )
    harness = str(item.get("last_harness_output") or "").strip()
    if harness:
        first_line = harness.splitlines()[0].strip()
        m = re.match(r"^(?:L\d+:\d+\s+)?\[([^\]]+)\]\s*(.*)$", first_line)
        if m:
            return m.group(1).strip(), m.group(2).strip()
        return "HarnessError", first_line
    return "Unknown", ""


CROSS_DIALECT_PG_PATTERNS = (
    ("snowflake_split_to_table", re.compile(r"\bTABLE\s*\(\s*SPLIT_TO_TABLE\s*\(", re.IGNORECASE)),
    ("snowflake_positional_col", re.compile(r"\b[A-Za-z_][A-Za-z0-9_]*\.\$\d+\b")),
    ("non_pg_qualify", re.compile(r"\bQUALIFY\s+", re.IGNORECASE)),
    ("snowflake_asof_match_condition", re.compile(r"\bASOF\s+JOIN\b[\s\S]*?\bMATCH_CONDITION\b", re.IGNORECASE)),
    ("bigquery_unnest_with_offset", re.compile(r"\bUNNEST\s*\([^)]*\)\s+WITH\s+OFFSET\b", re.IGNORECASE)),
    ("bigquery_duckdb_star_modifier", re.compile(r"\*\s+(?:EXCEPT|REPLACE)\s*\(", re.IGNORECASE)),
    ("snowflake_duckdb_star_exclude", re.compile(r"\*\s+EXCLUDE\s*\(", re.IGNORECASE)),
    ("backtick_identifier", re.compile(r"`[^`\n]+`")),
    ("spark_duckdb_semi_anti_join", re.compile(r"\b(?:SEMI|ANTI)\s+JOIN\b", re.IGNORECASE)),
    ("duckdb_map_literal", re.compile(r"\{\s*['\"][^'\"]+['\"]\s*:")),
    ("bigquery_duckdb_struct_literal", re.compile(r"\bSTRUCT\s*\([^)]*\bAS\b[^)]*\)", re.IGNORECASE)),
)


def classify_cross_dialect(dialect: str, sql_text: str) -> str:
    if dialect != "postgresql":
        return ""
    # Strip single-quoted string literals so markers inside data strings don't false-positive.
    stripped = SINGLE_QUOTED_RE.sub("''", sql_text or "")
    for reason, pat in CROSS_DIALECT_PG_PATTERNS:
        if reason == "duckdb_map_literal":
            if pat.search(sql_text or ""):
                return reason
            continue
        if pat.search(stripped):
            return reason
    return ""


def classify_sample(item: dict[str, Any], rule_id: str, message: str) -> tuple[str, str]:
    sql_text = str(item.get("sql_text") or "")
    stripped = sql_text.strip()
    catalog_sql = str(item.get("catalog_sql") or "").strip()

    if not stripped:
        return "dirty_or_incomplete", "empty_sql"

    if rule_id in CATALOG_MISSING_RULES and not catalog_sql:
        return "dirty_or_incomplete", f"missing_catalog:{rule_id}"

    for reason, pat in SCRAPER_MARKER_PATTERNS:
        if pat.search(sql_text):
            return "dirty_or_incomplete", reason

    msg_low = message.lower()
    if (
        "search and cycle require a recursive union cte" in msg_low
        and not UNION_WORD_RE.search(sql_text)
    ):
        return "dirty_or_incomplete", "missing_union_fragment"

    if "unterminated" in msg_low and ("string" in msg_low or "comment" in msg_low):
        return "dirty_or_incomplete", "truncated_literal_or_comment"

    if not re.search(
        r"\b(select|with|insert|update|delete|merge|create|alter|drop|truncate|"
        r"show|desc|describe|explain|set|use|call|exec|execute|declare|begin|"
        r"grant|revoke|commit|rollback|savepoint|analyze|vacuum|optimize|repair|"
        r"check|flush|kill|copy|load|unload|import|export|pragma|values|table|"
        r"replace|refresh|backup|restore|comment|rename|lock|unlock|prepare|"
        r"deallocate|reset|cluster|reindex|listen|notify|unlisten|do|print|"
        r"dbcc|handler|delimiter|install|uninstall|audit|noaudit|flashback|"
        r"purge|discard|attach|detach|put|get|list|remove|undrop|clone|if|"
        r"while|loop|for|repeat|open|fetch|close|raise|throw|raiserror|waitfor|"
        r"deny|enable|disable|shutdown|help|signal|resignal|checkpoint|bulk|go)\b",
        stripped,
        re.IGNORECASE,
    ):
        return "dirty_or_incomplete", "non_sql_prose"

    cross_reason = classify_cross_dialect(str(item.get("dialect") or "").strip().lower(), sql_text)
    if cross_reason:
        return "cross_dialect_misclassified", cross_reason

    return "genuine_parser_gap", ""


def snippet_one_line(sql_text: str, limit: int = 180) -> str:
    clean = MULTISPACE_RE.sub(" ", (sql_text or "").strip())
    if len(clean) > limit:
        return clean[: limit - 3] + "..."
    return clean


def pull_corpus(
    base_url: str,
    dialects: list[str],
    max_per_dialect: int,
    page_size: int = 200,
) -> dict[str, Any]:
    base_url = base_url.rstrip("/")
    engine_data = fetch_json(f"{base_url}/api/sql/engine")
    dialect_meta_map: dict[str, dict[str, Any]] = {}
    for entry in engine_data.get("dialects") or []:
        if isinstance(entry, dict) and entry.get("key"):
            dialect_meta_map[str(entry["key"])] = entry

    dialect_summaries: dict[str, dict[str, Any]] = {}
    samples: list[dict[str, Any]] = []

    for dialect in dialects:
        collected: list[dict[str, Any]] = []
        total_fail = 0
        page = 1
        while len(collected) < max_per_dialect:
            query = urllib.parse.urlencode(
                {
                    "status": "fail",
                    "outcome_group": "valid_only",
                    "dialect": dialect,
                    "sort": "updated",
                    "page": page,
                    "page_size": min(page_size, max_per_dialect - len(collected)),
                }
            )
            url = f"{base_url}/api/sql/samples?{query}"
            data = fetch_json(url, timeout=45.0)
            if page == 1:
                total_fail = int(data.get("filtered_total") or data.get("total") or 0)
            batch = data.get("items") or data.get("samples") or []
            if not batch:
                break
            collected.extend(batch)
            if len(collected) >= total_fail or len(batch) < min(page_size, max_per_dialect - (len(collected) - len(batch))):
                break
            page += 1

        # Guard exact cap
        collected = collected[:max_per_dialect]
        genuine_count = 0
        dirty_count = 0
        cross_count = 0
        dirty_reasons: collections.Counter[str] = collections.Counter()
        cross_reasons: collections.Counter[str] = collections.Counter()

        for item in collected:
            rule_id, message = primary_diagnostic(item)
            norm_msg = normalize_message(rule_id, message)
            classification, reason = classify_sample(item, rule_id, message)
            if classification == "genuine_parser_gap":
                genuine_count += 1
            elif classification == "cross_dialect_misclassified":
                cross_count += 1
                cross_reasons[reason] += 1
            else:
                dirty_count += 1
                dirty_reasons[reason] += 1

            enriched = dict(item)
            enriched["_triage"] = {
                "ruleId": rule_id,
                "message": message,
                "normalized_message": norm_msg,
                "classification": classification,
                "dirty_reason": reason if classification == "dirty_or_incomplete" else "",
                "cross_dialect_reason": reason if classification == "cross_dialect_misclassified" else "",
            }
            samples.append(enriched)

        meta = dialect_meta_map.get(dialect, {})
        dialect_summaries[dialect] = {
            "label": meta.get("label", dialect),
            "cpp_dialect": meta.get("cpp_dialect", ""),
            "cpp_ext": meta.get("cpp_ext", ""),
            "total_fail_in_lab": total_fail,
            "pulled": len(collected),
            "genuine_gap": genuine_count,
            "cross_dialect_misclassified": cross_count,
            "dirty_or_incomplete": dirty_count,
            "dirty_reasons": dict(dirty_reasons.most_common()),
            "cross_dialect_reasons": dict(cross_reasons.most_common()),
        }
        print(
            f"[pull] {dialect:12s} fail_in_lab={total_fail:5d} pulled={len(collected):3d} "
            f"genuine={genuine_count:3d} cross={cross_count:3d} dirty={dirty_count:3d}",
            flush=True,
        )

    return {
        "base_url": base_url,
        "engine": engine_data.get("engine") or {},
        "dialects": dialects,
        "dialect_meta": {d: dialect_meta_map.get(d, {}) for d in dialects},
        "dialect_summaries": dialect_summaries,
        "samples": samples,
    }


def render_report(snapshot: dict[str, Any]) -> str:
    dialects: list[str] = snapshot["dialects"]
    summaries: dict[str, dict[str, Any]] = snapshot["dialect_summaries"]
    samples: list[dict[str, Any]] = snapshot["samples"]

    lines: list[str] = [
        "# SQL Lab Failure Triage Report",
        "",
        f"- Source: `{snapshot.get('base_url')}` (read-only)",
        f"- Dialects inspected: `{len(dialects)}`",
        f"- Total samples pulled: `{len(samples)}`",
        "",
        "## 1. Per-Dialect Totals",
        "",
        "| Dialect | total_fail_in_lab | pulled | genuine_gap | cross_dialect | dirty_or_incomplete | Top Dirty Reasons |",
        "|---|---:|---:|---:|---:|---:|---|",
    ]

    total_genuine = 0
    total_cross = 0
    total_dirty = 0
    for d in dialects:
        s = summaries[d]
        total_genuine += s["genuine_gap"]
        total_cross += s.get("cross_dialect_misclassified", 0)
        total_dirty += s["dirty_or_incomplete"]
        reasons = ", ".join(f"{k}:{v}" for k, v in list(s["dirty_reasons"].items())[:3]) or "-"
        lines.append(
            f"| `{d}` | {s['total_fail_in_lab']} | {s['pulled']} | "
            f"{s['genuine_gap']} | {s.get('cross_dialect_misclassified', 0)} | {s['dirty_or_incomplete']} | {reasons} |"
        )
    lines.append(
        f"| **TOTAL** | - | **{len(samples)}** | **{total_genuine}** | **{total_cross}** | **{total_dirty}** | - |"
    )
    lines.append("")

    # All Dameng failures in full
    dameng_items = [x for x in samples if str(x.get("dialect")) == "dameng"]
    lines.append(f"## 2. All Dameng Failures ({len(dameng_items)})")
    lines.append("")
    if not dameng_items:
        lines.append("_No Dameng failing-valid samples returned._")
        lines.append("")
    else:
        for idx, item in enumerate(dameng_items, 1):
            tri = item["_triage"]
            lines.append(
                f"### Dameng #{idx} (id={item.get('id')}, class={tri['classification']}"
                + (f", reason={tri['dirty_reason']}" if tri["dirty_reason"] else "")
                + ")"
            )
            lines.append(f"- Title: {item.get('title')}")
            lines.append(f"- Category: `{item.get('category')}` / `{item.get('subcategory')}`")
            lines.append(f"- Source: `{item.get('source_repo')}` `{item.get('source_ref')}`")
            lines.append(f"- Rule: `{tri['ruleId']}`")
            lines.append(f"- Message: `{tri['message']}`")
            if item.get("catalog_sql"):
                lines.append("- Catalog SQL:")
                lines.append("```sql")
                lines.append(str(item["catalog_sql"]).rstrip())
                lines.append("```")
            lines.append("- SQL:")
            lines.append("```sql")
            lines.append(str(item.get("sql_text") or "").rstrip())
            lines.append("```")
            lines.append("")

    # Global genuine parser gap clusters
    global_clusters: dict[tuple[str, str], list[dict[str, Any]]] = collections.defaultdict(list)
    by_dialect_clusters: dict[str, dict[tuple[str, str], list[dict[str, Any]]]] = (
        collections.defaultdict(lambda: collections.defaultdict(list))
    )
    for item in samples:
        tri = item["_triage"]
        if tri["classification"] != "genuine_parser_gap":
            continue
        key = (tri["ruleId"], tri["normalized_message"])
        global_clusters[key].append(item)
        by_dialect_clusters[str(item.get("dialect"))][key].append(item)

    lines.append("## 3. Top 25 Global Genuine Parser Gap Clusters")
    lines.append("")
    sorted_global = sorted(global_clusters.items(), key=lambda kv: (-len(kv[1]), kv[0]))
    for rank, ((rule_id, norm_msg), items) in enumerate(sorted_global[:25], 1):
        d_counts = collections.Counter(str(x.get("dialect")) for x in items)
        d_str = ", ".join(f"{k}:{v}" for k, v in d_counts.most_common())
        lines.append(f"{rank}. **[{len(items)}]** `{rule_id}`: `{norm_msg}`")
        lines.append(f"   - Dialects: {d_str}")
        seen_snips: set[str] = set()
        shown = 0
        for it in items:
            snip = snippet_one_line(str(it.get("sql_text") or ""))
            if snip in seen_snips:
                continue
            seen_snips.add(snip)
            lines.append(f"   - Example (`{it.get('dialect')}` id={it.get('id')}): `{snip}`")
            shown += 1
            if shown >= 2:
                break
    lines.append("")

    # Top 8 genuine clusters per dialect
    lines.append("## 4. Top 8 Genuine Clusters Per Dialect")
    lines.append("")
    for d in dialects:
        if d == "dameng":
            continue
        clusters = by_dialect_clusters.get(d, {})
        lines.append(f"### `{d}` (genuine={summaries[d]['genuine_gap']} / pulled={summaries[d]['pulled']})")
        if not clusters:
            lines.append("- _No genuine parser gap clusters._")
            lines.append("")
            continue
        sorted_d = sorted(clusters.items(), key=lambda kv: (-len(kv[1]), kv[0]))
        for rank, ((rule_id, norm_msg), items) in enumerate(sorted_d[:8], 1):
            snip = snippet_one_line(str(items[0].get("sql_text") or ""), limit=150)
            lines.append(f"{rank}. **[{len(items)}]** `{rule_id}`: `{norm_msg}` — e.g. `{snip}`")
        lines.append("")

    cross_items = [
        x for x in samples
        if x.get("_triage", {}).get("classification") == "cross_dialect_misclassified"
    ]
    lines.append(f"## 5. Cross-Dialect Misclassified Samples ({len(cross_items)})")
    lines.append("")
    if not cross_items:
        lines.append("_No cross-dialect misclassified samples detected._")
    else:
        cross_counts: collections.Counter[tuple[str, str]] = collections.Counter(
            (str(x.get("dialect") or ""), str(x.get("_triage", {}).get("cross_dialect_reason") or "unknown"))
            for x in cross_items
        )
        for (d, reason), cnt in cross_counts.most_common():
            lines.append(f"- `{d}` / `{reason}`: **{cnt}**")
    lines.append("")
    return "\n".join(lines)


def recheck_single(
    cli_bin: str,
    item: dict[str, Any],
    timeout_s: float = 8.0,
) -> tuple[bool, str, str]:
    dialect = str(item.get("dialect") or "").strip()
    sql_text = str(item.get("sql_text") or "")
    cmd = [cli_bin, "--dialect", dialect, "--ast", "-"]
    try:
        proc = subprocess.run(
            cmd,
            input=sql_text,
            text=True,
            capture_output=True,
            timeout=timeout_s,
            check=False,
        )
    except subprocess.TimeoutExpired:
        return False, "Timeout", f"exceeded {timeout_s}s"
    except OSError as exc:
        return False, "ExecError", str(exc)

    if proc.returncode == 0:
        return True, "", ""

    stderr = (proc.stderr or proc.stdout or "").strip()
    first = stderr.splitlines()[0].strip() if stderr else f"exit={proc.returncode}"
    m = re.match(r"^(?:L?\d+:\d+\s+)?\[([^\]]+)\]\s*(.*)$", first)
    if m:
        return False, m.group(1).strip(), m.group(2).strip()
    return False, "CliFail", first


def run_recheck(snapshot_path: str, cli_bin: str, jobs: int, only_genuine: bool, report_path: str = "") -> int:
    data = json.loads(pathlib.Path(snapshot_path).read_text(encoding="utf-8"))
    samples: list[dict[str, Any]] = data.get("samples") or []
    cross_counts: collections.Counter[str] = collections.Counter()
    reclassified: list[dict[str, Any]] = []
    for it in samples:
        tri = dict(it.get("_triage") or {})
        cls = tri.get("classification", "")
        if cls == "genuine_parser_gap":
            cross_reason = classify_cross_dialect(str(it.get("dialect") or "").strip().lower(), str(it.get("sql_text") or ""))
            if cross_reason:
                tri["classification"] = "cross_dialect_misclassified"
                tri["cross_dialect_reason"] = cross_reason
                cross_counts[cross_reason] += 1
        elif cls == "cross_dialect_misclassified":
            cross_counts[str(tri.get("cross_dialect_reason") or "unknown")] += 1
        new_it = dict(it)
        new_it["_triage"] = tri
        reclassified.append(new_it)

    if only_genuine:
        targets = [x for x in reclassified if x.get("_triage", {}).get("classification") == "genuine_parser_gap"]
    else:
        targets = list(reclassified)

    if not pathlib.Path(cli_bin).exists():
        sys.stderr.write(f"CLI binary not found: {cli_bin}\n")
        return 2

    per_dialect_total: collections.Counter[str] = collections.Counter()
    per_dialect_pass: collections.Counter[str] = collections.Counter()
    new_clusters: collections.Counter[tuple[str, str]] = collections.Counter()
    crash_count = 0

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futs = {pool.submit(recheck_single, cli_bin, it): it for it in targets}
        for fut in concurrent.futures.as_completed(futs):
            it = futs[fut]
            d = str(it.get("dialect") or "")
            ok, rule_id, msg = fut.result()
            per_dialect_total[d] += 1
            if ok:
                per_dialect_pass[d] += 1
            else:
                if "exit=-" in msg or "SIGSEGV" in msg or "signal" in msg.lower():
                    crash_count += 1
                new_clusters[(rule_id, normalize_message(rule_id, msg))] += 1

    total = len(targets)
    passed = sum(per_dialect_pass.values())
    total_cross = sum(cross_counts.values())
    out_lines: list[str] = []
    out_lines.append(f"Recheck total: {passed}/{total} passed ({(100.0 * passed / total if total else 0.0):.1f}%)")
    out_lines.append(f"Cross-dialect misclassified (filtered): {total_cross}")
    if cross_counts:
        for reason, cnt in cross_counts.most_common():
            out_lines.append(f"  - {reason}: {cnt}")
    out_lines.append(f"CRASH COUNT: {crash_count} / {total}")
    for d in data.get("dialects") or sorted(per_dialect_total.keys()):
        t = per_dialect_total[d]
        if t == 0:
            continue
        p = per_dialect_pass[d]
        out_lines.append(f"  {d:12s}: {p:3d}/{t:3d} passed ({100.0 * p / t:.1f}%)")
    out_lines.append("\nTop remaining clusters:")
    for (rule_id, norm_msg), cnt in new_clusters.most_common(15):
        out_lines.append(f"  [{cnt:3d}] {rule_id}: {norm_msg}")
    summary = "\n".join(out_lines)
    print(summary)
    if report_path:
        rp = pathlib.Path(report_path)
        rp.parent.mkdir(parents=True, exist_ok=True)
        rp.write_text("# SQL Lab Recheck Report\n\n```text\n" + summary + "\n```\n", encoding="utf-8")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Read-only SQL Lab corpus pull, triage, and local Quesail recheck."
    )
    parser.add_argument("--pull", action="store_true", help="Pull failing valid samples (default action)")
    parser.add_argument("--base-url", default=DEFAULT_BASE_URL)
    parser.add_argument("--dialects", default=DEFAULT_DIALECTS)
    parser.add_argument("--max-per-dialect", type=int, default=400)
    parser.add_argument("--page-size", type=int, default=200)
    parser.add_argument("--out", default=DEFAULT_OUT)
    parser.add_argument("--report", default=DEFAULT_REPORT)
    parser.add_argument("--recheck", default="", help="Recheck a saved snapshot JSON with local quesail-sql")
    parser.add_argument("--cli-bin", default=DEFAULT_CLI_BIN)
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--include-dirty", action="store_true", help="Also recheck dirty_or_incomplete samples")
    args = parser.parse_args()

    if args.recheck:
        return run_recheck(args.recheck, args.cli_bin, args.jobs, only_genuine=not args.include_dirty, report_path=args.report)

    dialects = [d.strip() for d in args.dialects.split(",") if d.strip()]
    if not dialects:
        sys.stderr.write("No dialects specified.\n")
        return 2

    try:
        snapshot = pull_corpus(args.base_url, dialects, args.max_per_dialect, args.page_size)
    except urllib.error.URLError as exc:
        sys.stderr.write(f"Failed to query {args.base_url}: {exc}\n")
        return 1

    out_path = pathlib.Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(snapshot, ensure_ascii=False), encoding="utf-8")

    report_md = render_report(snapshot)
    report_path = pathlib.Path(args.report)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(report_md, encoding="utf-8")

    print(f"\nSaved snapshot: {out_path}")
    print(f"Saved report  : {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

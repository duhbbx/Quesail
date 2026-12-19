#!/usr/bin/env python3
"""Pull SQL syntax completeness cases from SQLite (or RepoPulse HTTP) and verify via quesail-sql-syntax-tests.

Usage:
  # Direct SQLite mode (default: $QUESAIL_SQL_CORPUS_DB or docs/local-audits/issue-hub/hub.sqlite)
  python3 scripts/verify-sql-from-sqlite.py --origin quesail-syntax --write-back

  # Pull from running RepoPulse server
  python3 scripts/verify-sql-from-sqlite.py --url http://127.0.0.1:18766 --origin quesail-syntax

  # Single dialect check against all SQL (including crawled & manual)
  python3 scripts/verify-sql-from-sqlite.py --dialect postgresql --origin all
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.parse
import urllib.request

SAFE_DIALECT_RE = re.compile(r"^[a-z0-9][a-z0-9_-]*$")
SAFE_VERSION_RE = re.compile(r"^[0-9]+(\.[0-9]+){0,3}$")
SAFE_DIAG_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_]{0,63}$")
ALLOWED_OUTCOMES = frozenset({
    "valid",
    "routine-valid",
    "script-valid",
    "syntax-error",
    "semantic-error",
    "unsupported",
    "routine-error",
    "script-error",
    "routine-runtime",
})
DIAG_OUTCOMES = frozenset({"syntax-error", "semantic-error", "routine-error", "script-error"})


def _utc_now() -> str:
    return datetime.now(timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def _normalize_block_text(text: str) -> str:
    cleaned = (text or "").replace("\r\n", "\n").replace("\r", "\n")
    if cleaned and not cleaned.endswith("\n"):
        cleaned += "\n"
    return cleaned


def _choose_sqltest_delimiter(text: str) -> str:
    line_set = {ln.rstrip("\r") for ln in text.splitlines()}
    for cand in ("SQL", "QSQL", "SQL_END", "SQL_BLOCK", "END_SQL"):
        if cand not in line_set:
            return cand
    i = 1
    while f"SQL_END_{i}" in line_set:
        i += 1
    return f"SQL_END_{i}"


def _build_id_keyed_sqltest(dialect: str, rows: list[sqlite3.Row]) -> str:
    lines = [f"# Exported from SQLite for dialect={dialect}"]
    cat_map: dict[str, str] = {}
    row_cat: list[str] = []
    for idx, r in enumerate(rows):
        csql = _normalize_block_text(str(r["catalog_sql"] or "")).strip("\n")
        if not csql.strip():
            row_cat.append("")
            continue
        if csql in cat_map:
            row_cat.append(cat_map[csql])
            continue
        cname = f"c_{idx}"
        cat_map[csql] = cname
        row_cat.append(cname)
        cdelim = _choose_sqltest_delimiter(csql)
        lines.extend([f"catalog {cname} <<{cdelim}", csql, cdelim, ""])

    keys = set(rows[0].keys()) if rows else set()
    for idx, r in enumerate(rows):
        sql_body = _normalize_block_text(str(r["sql_text"] or "")).rstrip("\n")
        delim = _choose_sqltest_delimiter(sql_body)
        outcome = str(r["expect_outcome"] or "valid").strip().lower()
        if outcome not in ALLOWED_OUTCOMES:
            outcome = "valid"
        opts: list[str] = []
        diag_code = str(r["expect_diagnostic"] or "").strip() if "expect_diagnostic" in keys else ""
        if (
            diag_code
            and SAFE_DIAG_RE.match(diag_code)
            and outcome in DIAG_OUTCOMES
            and not (outcome == "syntax-error" and diag_code == "UnsupportedSyntax")
        ):
            opts.append(diag_code)
        if row_cat[idx]:
            opts.append(f"catalog={row_cat[idx]}")
        ver = str(r["server_version"] or "").strip()
        if ver and SAFE_VERSION_RE.match(ver):
            opts.append(f"version={ver}")
        opt_s = (" " + " ".join(opts)) if opts else ""
        lines.extend([f"case r-{int(r['id'])} {outcome}{opt_s} <<{delim}", sql_body, delim, ""])
    return "\n".join(lines).rstrip("\n") + "\n"


def _load_bundle_from_sqlite(db_path: Path, dialect: str, origin: str) -> tuple[dict[str, str], int]:
    if not db_path.is_file():
        raise FileNotFoundError(f"SQLite corpus DB not found: {db_path}")
    clauses: list[str] = []
    args: list[str] = []
    if dialect and dialect != "all":
        clauses.append("dialect = ?")
        args.append(dialect)
    if origin == "quesail-syntax":
        clauses.append("source_ref LIKE 'quesail:tests/sql/syntax/%'")
    elif origin == "quesail":
        clauses.append("source_ref LIKE 'quesail:%'")
    elif origin == "crawled":
        clauses.append("(source_ref LIKE 'github:%' OR source_ref LIKE 'doc:%' OR source_ref LIKE 'issue:%')")
    elif origin == "manual":
        clauses.append(
            "(source_ref = '' OR (source_ref NOT LIKE 'quesail:%' AND source_ref NOT LIKE 'github:%' "
            "AND source_ref NOT LIKE 'doc:%' AND source_ref NOT LIKE 'issue:%'))"
        )
    elif origin != "all":
        raise ValueError(f"Unsupported origin: {origin}")

    where_sql = f"WHERE {' AND '.join(clauses)}" if clauses else ""
    conn = sqlite3.connect(str(db_path), timeout=30)
    conn.row_factory = sqlite3.Row
    try:
        cols = {str(r[1]) for r in conn.execute("PRAGMA table_info(sql_samples)").fetchall()}
        diag_col = "expect_diagnostic" if "expect_diagnostic" in cols else "'' AS expect_diagnostic"
        rows = conn.execute(
            f"SELECT id, dialect, sql_text, catalog_sql, server_version, expect_outcome, {diag_col} "
            f"FROM sql_samples {where_sql} ORDER BY dialect, id",
            args,
        ).fetchall()
    finally:
        conn.close()

    by_dialect: dict[str, list[sqlite3.Row]] = {}
    for r in rows:
        dk = str(r["dialect"] or "").strip().lower()
        if dk and SAFE_DIALECT_RE.match(dk):
            by_dialect.setdefault(dk, []).append(r)
    bundle = {d: _build_id_keyed_sqltest(d, drows) for d, drows in sorted(by_dialect.items())}
    return bundle, len(rows)


def _load_bundle_from_http(base_url: str, dialect: str, origin: str) -> tuple[dict[str, str], int]:
    params: dict[str, str] = {"origin": origin}
    if dialect and dialect != "all":
        params["dialect"] = dialect
    url = f"{base_url.rstrip('/')}/api/sql/export-sqltest?{urllib.parse.urlencode(params)}"
    with urllib.request.urlopen(url, timeout=60) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    if not data.get("ok"):
        raise RuntimeError(f"Server returned error: {data}")
    dialects = data.get("dialects") or {}
    return {str(k): str(v) for k, v in dialects.items()}, int(data.get("total_cases") or 0)


def _token_end_column(line_text: str, start_col: int) -> int:
    n = len(line_text)
    idx = max(0, start_col - 1)
    if idx >= n:
        return start_col
    ch = line_text[idx]
    if ch.isalnum() or ch in ("_", "$"):
        end = idx + 1
        while end < n and (line_text[end].isalnum() or line_text[end] in ("_", "$")):
            end += 1
        return end + 1
    if ch.isspace():
        return idx + 2
    return min(n, idx + 1) + 1


def _byte_col_to_char_col(line_text: str, byte_col: int) -> int:
    if byte_col <= 1 or not line_text:
        return max(1, byte_col)
    raw = line_text.encode("utf-8")
    prefix = raw[: max(0, byte_col - 1)].decode("utf-8", errors="ignore")
    return len(prefix) + 1


def _extract_sql_map_from_bundle(bundle: dict[str, str]) -> dict[int, str]:
    out: dict[int, str] = {}
    for content in bundle.values():
        lines = content.splitlines()
        i = 0
        n = len(lines)
        while i < n:
            hdr = lines[i].strip()
            i += 1
            m = re.match(r"^case\s+r-(\d+)\s+.*\s<<(\S+)$", hdr)
            if not m:
                continue
            rid = int(m.group(1))
            delim = m.group(2)
            body: list[str] = []
            while i < n:
                ln = lines[i]
                i += 1
                if ln == delim:
                    break
                body.append(ln)
            out[rid] = "\n".join(body)
    return out


def _write_back_results(db_path: Path, results: dict[int, dict[str, object]]) -> None:
    if not results:
        return
    now = _utc_now()
    updates = [
        (
            "pass" if entry["ok"] else "fail",
            1 if entry["ok"] else 0,
            0 if entry["ok"] else max(1, len(entry["diagnostics"])),  # type: ignore[arg-type]
            json.dumps([] if entry["ok"] else entry["diagnostics"], ensure_ascii=False),
            str(entry["summary"])[:1000],
            now,
            rid,
        )
        for rid, entry in results.items()
    ]
    conn = sqlite3.connect(str(db_path), timeout=30)
    try:
        conn.executemany(
            "UPDATE sql_samples SET last_check_status = ?, last_check_ok = ?, "
            "last_error_count = ?, last_diagnostics_json = ?, last_harness_output = ?, last_checked_at = ? WHERE id = ?",
            updates,
        )
        conn.commit()
    finally:
        conn.close()


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    default_db = os.environ.get("QUESAIL_SQL_CORPUS_DB", "").strip()
    if not default_db:
        default_db = str(repo_root / "docs" / "local-audits" / "issue-hub" / "hub.sqlite")
    default_bin = str(repo_root / "build" / "src" / "sql" / "compiler" / "quesail-sql-syntax-tests")

    parser = argparse.ArgumentParser(description="Verify Quesail SQL syntax cases pulled from SQLite or RepoPulse HTTP.")
    parser.add_argument("--db", default=default_db, help="Path to SQLite corpus DB (default: $QUESAIL_SQL_CORPUS_DB or local hub.sqlite)")
    parser.add_argument("--url", default="", help="RepoPulse base URL (e.g. http://127.0.0.1:18766); overrides --db")
    parser.add_argument("--bin", default=default_bin, help="Path to quesail-sql-syntax-tests executable")
    parser.add_argument("--dialect", default="", help="Optional single dialect filter")
    parser.add_argument(
        "--origin",
        default="quesail-syntax",
        choices=("quesail-syntax", "quesail", "manual", "crawled", "all"),
        help="Subset of sql_samples to verify (default: quesail-syntax)",
    )
    parser.add_argument("--write-back", action="store_true", help="Write pass/fail status back to SQLite (only in --db mode)")
    parser.add_argument("--max-fail-print", type=int, default=30, help="Maximum failing lines to print")
    args = parser.parse_args()

    bin_path = Path(args.bin).resolve()
    if not bin_path.is_file() or not os.access(bin_path, os.X_OK):
        print(f"ERROR: quesail-sql-syntax-tests binary not executable: {bin_path}", file=sys.stderr)
        return 2

    dialect = (args.dialect or "").strip().lower()
    if dialect and dialect != "all" and not SAFE_DIALECT_RE.match(dialect):
        print(f"ERROR: invalid dialect name: {dialect}", file=sys.stderr)
        return 2

    t0 = time.perf_counter()
    if args.url:
        bundle, total_cases = _load_bundle_from_http(args.url, dialect, args.origin)
        source_label = f"HTTP {args.url}"
    else:
        db_path = Path(args.db).expanduser().resolve()
        bundle, total_cases = _load_bundle_from_sqlite(db_path, dialect, args.origin)
        source_label = f"SQLite {db_path}"

    if not bundle or total_cases == 0:
        print(f"ERROR: no SQL cases found for origin={args.origin}, dialect={dialect or 'all'} in {source_label}", file=sys.stderr)
        return 2

    passed = 0
    failed = 0
    fail_lines: list[str] = []
    results_by_id: dict[int, dict[str, object]] = {}
    sql_by_id = _extract_sql_map_from_bundle(bundle)

    with tempfile.TemporaryDirectory(prefix="quesail-sqlite-sql-") as tmpdir:
        tmp_root = Path(tmpdir)
        for dk, content in bundle.items():
            ddir = tmp_root / dk
            ddir.mkdir(parents=True, exist_ok=True)
            (ddir / "suite.sqltest").write_text(content, encoding="utf-8", newline="\n")

        proc = subprocess.run(
            [str(bin_path), str(tmp_root)],
            capture_output=True,
            timeout=120,
            check=False,
        )
        combined = proc.stdout.decode("utf-8", errors="replace") + "\n" + proc.stderr.decode("utf-8", errors="replace")
        header_re = re.compile(r"^(PASS|FAIL)\s+(\S+):(\d+)\s+\[r-(\d+)\](?::\s*(.*))?$")
        diag_re = re.compile(r"^\s+(\d+):(\d+)\s+([A-Za-z][A-Za-z0-9_]*)\s*-\s*(.+)$")
        current_rid: int | None = None
        current_hdr_line = 0
        printing_current = False

        for raw_ln in combined.splitlines():
            ln = raw_ln.strip()
            m = header_re.match(ln)
            if m:
                ok = m.group(1) == "PASS"
                current_hdr_line = int(m.group(3))
                rid = int(m.group(4))
                msg = (m.group(5) or m.group(1)).strip()
                results_by_id[rid] = {"ok": ok, "summary": msg, "diagnostics": []}
                if ok:
                    passed += 1
                    current_rid = None
                    printing_current = False
                else:
                    failed += 1
                    current_rid = rid
                    printing_current = len(fail_lines) < args.max_fail_print
                    if printing_current:
                        fail_lines.append(f"  {ln}")
                continue
            if current_rid is not None:
                dm = diag_re.match(raw_ln)
                if dm:
                    suite_line = int(dm.group(1))
                    byte_col = int(dm.group(2))
                    code = dm.group(3)
                    dmsg = dm.group(4).strip()
                    sql_lines = sql_by_id.get(current_rid, "").split("\n")
                    sql_line = max(1, suite_line - current_hdr_line)
                    line_text = sql_lines[sql_line - 1] if 1 <= sql_line <= len(sql_lines) else ""
                    start_col = _byte_col_to_char_col(line_text, byte_col)
                    end_col = _token_end_column(line_text, start_col)
                    entry = results_by_id[current_rid]
                    diags = entry["diagnostics"]
                    assert isinstance(diags, list)
                    diags.append({
                        "ruleId": code,
                        "severity": "error",
                        "message": dmsg,
                        "startLine": sql_line,
                        "startColumn": start_col,
                        "endLine": sql_line,
                        "endColumn": end_col,
                    })
                    if len(diags) == 1:
                        entry["summary"] = f"L{sql_line}:{start_col} [{code}] {dmsg}"
                    if printing_current:
                        fail_lines.append(f"    -> L{sql_line}:{start_col} [{code}] {dmsg}")
                    continue
                if ln and not raw_ln.startswith("  "):
                    current_rid = None
                    printing_current = False

    if args.write_back and not args.url:
        _write_back_results(Path(args.db).expanduser().resolve(), results_by_id)

    elapsed_ms = round((time.perf_counter() - t0) * 1000, 1)
    total_checked = passed + failed
    if fail_lines:
        print("First failures:")
        for fl in fail_lines:
            print(fl)
    print(
        f"{passed}/{total_checked} SQL fixtures passed from {source_label} "
        f"(origin={args.origin}, dialects={len(bundle)}, expected={total_cases}, failed={failed}, {elapsed_ms}ms)"
    )
    if total_checked != total_cases or proc.returncode != 0 or failed > 0:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

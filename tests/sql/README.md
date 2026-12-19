# `tests/sql/` Layout

This directory organizes all SQL compiler, CST, semantic, optimizer, IDE, and corpus fixtures.

| Path | Contents | Automated Target / Usage |
| --- | --- | --- |
| `syntax/` | Dialect syntax suites (135 dialects, 773 `.sqltest` files, 17,642 cases) | `quesail-sql-syntax` (`LABELS "sql;unit"`) |
| `samples/` | Standalone `.sql` scripts (`mysql-select.sql`, `postgresql-select.sql`, `postgresql-nested-select.sql`, `pg-test-case.sql`) | `quesail-sql-corpus` (`LABELS "sql;unit"`), which also enforces that zero loose `.sql` files sit in `tests/sql/` |
| `corpus/native-probes.json` & `corpus/postgresql-ddl-probes.json` | 258 native-verified MySQL / PostgreSQL / SQLite probes | `quesail-sql-corpus-probes` (`LABELS "sql;unit"`) |
| `corpus/imported-dialect-samples/` | 3 imported `.sqltest` collections (4,278 cases: MySQL, Oracle, PostgreSQL) | `quesail-sql-corpus-probes` (`LABELS "sql;unit"`): 100% no-crash + lossless CST round-trip + `valid`-case compile-pass ratchet via `imported-dialect-samples/baseline.json` |
| `corpus/reference-sources.json`, `corpus/sqlserver-keyword-probes.json`, `corpus/postgresql-*-reviews*.json`, `corpus/postgresql-validation-*.json` | Offline grammar audit and reference archives | Consumed manually by `scripts/audit-sql-*.py`, `scripts/probe-sql-*.py`, and `scripts/generate-sql-grammar-probes.py` (paths preserved in place) |
| `editor-regressions.md` | Cross-reference index for SQL editor regressions | Documentation |
| `sql_fuzzer.cpp` | `libFuzzer` harness for SQL frontend/IDE | Built when `-DQUESAIL_ENABLE_FUZZERS=ON` (scheduled/manual CI) |
| `*.cpp`, `grammar_tools_test.py` | Unit and regression test suites | Registered as `quesail-sql-*` CTest targets (`LABELS "sql;unit"`) |

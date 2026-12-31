# ADR 0012: Extract `quesail_dba` Standalone CMake Target

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

`quesail_core` accumulated 44 DBA source files alongside database drivers, RPC handling, and core services. Only 5 of those DBA families (`cassandra_dba`, `dameng_dba`, `doris_dba`, `oracle_dba`, `sqlserver_dba`) are referenced internally by `src/core/`, while the remaining 36 files are pure leaf modules consumed only by the desktop application and unit tests.

Headless binaries (`quesail-cli`, `quesail-worker`, `quesail-federate`, `quesail-local-databases`) were therefore paying compile, link, and binary-size overhead for 36 DBA modules they do not call.

## Decision

Extract the 36 zero-inbound-reference leaf DBA `.cpp` files into a dedicated static library target **`quesail_dba`** (`cmake/QuesailDba.cmake`):
- `quesail_dba` links `PUBLIC quesail_core` (zero Qt Widgets dependencies, zero cycles).
- `quesail_desktop_core` and `quesail_desktop` link `quesail_dba`.
- The 5 core-referenced DBA modules remain in `quesail_core` to keep the target graph strictly acyclic.
- `tests/dba_module_boundary_test.cpp` verifies `quesail_dba` links and functions independently of desktop UI libraries.

## Consequences

- `quesail_core` drops 36 translation units, shrinking `libquesail_core.dylib` and decoupling headless tools from leaf DBA code.
- `docs/architecture-deps.mmd` explicitly tracks the `quesail_dba -> quesail_core` boundary (checked by `scripts/check-include-fanout.py --check-graph`).
- Future DBA modules should be added to `cmake/QuesailDba.cmake` instead of `cmake/QuesailCore.cmake`.

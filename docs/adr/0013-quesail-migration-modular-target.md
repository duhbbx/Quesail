# ADR 0013: Extract `quesail_migration` Standalone CMake Target

- **Status:** Accepted
- **Date:** 2026-12-31

## Context

Following ADR-0012 (`quesail_dba`), cross-database migration logic (19 `.cpp` files covering IR, dialect capability lowering, procedural rewrite, migration engine, assessment, partitioning, memory, task persistence, MariaDB migration, and worker migration RPC handlers) remained inside `quesail_core`. Only two inbound references from `quesail_core` prevented extraction:

1. `src/core/worker_protocol.cpp` directly included `src/core/worker_migration_rpc.hpp` for lane classification and RPC dispatch.
2. `src/core/data_transfer.cpp` directly included `quesail/migration_ir.hpp` and `src/core/migration_dialect_caps.hpp` for cross-dialect column default reconciliation and index migration rewriting.

## Decision

Introduce two lightweight runtime hook registries in `quesail_core`:

- `include/quesail/worker_migration_hooks.hpp` / `src/core/worker_migration_hooks.cpp` (`WorkerMigrationRpcHook`)
- `DataTransferMigrationHooks` in `include/quesail/data_transfer.hpp`

Move all 19 migration source files plus `src/core/migration_runtime.cpp` (`installMigrationRuntimeHooks()`) into a new static library target `quesail_migration` defined in `cmake/QuesailMigration.cmake` (`PUBLIC quesail_core`). Runtime hosts (`quesail-worker`, `DataTransferPane`, and migration RPC tests) invoke `installMigrationRuntimeHooks()` idempotently.

## Consequences

- `quesail-cli`, `quesail-federate`, and `quesail-local-databases` no longer link the 19 migration modules.
- `quesail_desktop_transfer`, `quesail_desktop`, `quesail-worker`, and migration-focused core test targets explicitly depend on `quesail_migration`.
- The target dependency DAG remains acyclic and strictly enforces `quesail_core` independence from migration internals.

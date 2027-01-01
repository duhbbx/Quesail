# ADR 0016: Extract `quesail_compare` Standalone CMake Target

- **Status:** Accepted
- **Date:** 2027-01-01

## Context

Following ADR-0015 (`quesail_datagen`), schema/data comparison and ER layout/compare/routing/SVG-export modules (10 `.cpp` files: `data_compare`, `schema_data_compare`, `schema_compare`, `schema_compare_partitions`, `firebird_schema_compare`, `mariadb_schema_compare`, `er_compare`, `er_layout`, `er_routing`, `er_svg_export`) still lived inside `quesail_core`.

Shared ER reverse-engineering and model foundation files (`er_model.cpp`, `er_diagrams.cpp`, `er_reverse.cpp`, `er_reverse_ext_queries.cpp`) remain in `quesail_core` because `database_tools.cpp`, `agent_governance.cpp`, `data_transfer_batch_meta.cpp`, and `navigation_menu_spec.cpp` depend on them directly. Only three remaining inbound seams from `quesail_core` touched the 10 extracted modules:

1. `src/core/fulltext_data_search.cpp` called `collectScopeTables` (defined in `schema_data_compare.cpp`).
2. `src/core/automation_pipeline.cpp` invoked `compareSchemas` and `compareTableData`.
3. `src/core/worker_data_rpc_handlers.cpp` invoked `compareSchemas`, `generateSchemaSyncSql`, `compareTableData`, and `generateDataSyncSql`.

## Decision

Introduce a lightweight mutex-guarded core hook registry (`include/quesail/compare_hooks.hpp`, `src/core/compare_hooks.cpp`) inside `quesail_core`:

- Move `collectScopeTables` verbatim into `src/core/compare_hooks.cpp` so `fulltext_data_search.cpp` and `scope_catalog_service.cpp` link cleanly against `quesail_core` with zero changes.
- Provide `CompareRuntimeHooks`, `registerCompareRuntimeHooks`, and `compareRuntimeHooks()` covering `compareSchemas`, `generateSchemaSyncSql`, `compareTableData`, and `generateDataSyncSql`.
- Route `automation_pipeline.cpp` and `worker_data_rpc_handlers.cpp` through `compareRuntimeHooks()`.
- Move the 10 compare/ER `.cpp` files plus `src/core/compare_runtime.cpp` (`installCompareRuntimeHooks()`) into a new static library target `quesail_compare` defined in `cmake/QuesailCompare.cmake` (`PUBLIC quesail_core`).
- Runtime hosts (`apps/desktop/main.cpp`, `apps/tools/quesail_worker.cpp`) and compare/automation/worker tests call `installCompareRuntimeHooks()` idempotently.
- Headless targets (`quesail-federate`, `quesail-local-databases`, `quesail-driver-host`) do not link `quesail_compare`; `quesail-cli` links `quesail_compare` for its `schema-diff` CI command (`apps/tools/cli_ci_commands.cpp`).

## Consequences

- `quesail_core` sheds 10 compare and ER rendering/layout translation units while keeping shared ER reverse-engineering intact.
- `quesail-federate`, `quesail-local-databases`, and `quesail-driver-host` no longer link compare or ER layout/SVG export code.
- `tests/compare_module_boundary_test.cpp` verifies hook activation idempotency, ER compare/layout/SVG export, and SQLite schema/data compare via hooks.
- The target dependency DAG (`docs/architecture-deps.mmd`) remains acyclic.

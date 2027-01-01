# ADR 0015: Extract `quesail_datagen` Standalone CMake Target

- **Status:** Accepted
- **Date:** 2027-01-01

## Context

Following ADR-0012 (`quesail_dba`), ADR-0013 (`quesail_migration`), and ADR-0014 (`quesail_ai`), synthetic relational and document data-generation modules (11 `.cpp` files covering rule engines, regex generators, conflict resolution, unique tracking, pushdown, external loaders, scaling, document generation, and saved configuration presets) still lived inside `quesail_core`.

Only two inbound references from `quesail_core` prevented clean extraction:

1. `src/core/navigation_menu_spec.cpp` called `dataGenerationTargetKind` / `supportsUnifiedDataGeneration` from `quesail/document_data_generation.hpp`.
2. `src/core/table_actions.cpp` called `generation::generateTable` from `src/core/data_generation_internal.hpp` when executing `TableAction::GenerateData`.

## Decision

Introduce a lightweight core hook registry (`include/quesail/datagen_hooks.hpp`, `src/core/datagen_hooks.cpp`) inside `quesail_core`:

- Move the two capability predicates (`dataGenerationTargetKind`, `supportsUnifiedDataGeneration`) into `src/core/datagen_hooks.cpp` so `navigation_menu_spec.cpp` has zero caller changes.
- Provide `registerTableGenerateDataHook` / `tableGenerateDataHook` / `invokeTableGenerateData` backed by an atomic function pointer so `table_actions.cpp` no longer depends on `data_generation_internal.hpp`.
- Move all 11 data-generation `.cpp` files plus `src/core/datagen_runtime.cpp` (`installDatagenRuntimeHooks()`) into a new static library target `quesail_datagen` defined in `cmake/QuesailDatagen.cmake` (`PUBLIC quesail_core`).
- Runtime hosts (`apps/desktop/main.cpp`, `TableTaskDialog`) and data-generation test suites call `installDatagenRuntimeHooks()` idempotently.
- Headless targets (`quesail-cli`, `quesail-worker`, `quesail-federate`, `quesail-local-databases`, `quesail-driver-host`) do not link `quesail_datagen`.

## Consequences

- `quesail_core` sheds 11 data-generation translation units with a single atomic hook seam.
- `quesail-cli`, `quesail-worker`, and other headless binaries no longer link synthetic data-generation code.
- `tests/datagen_module_boundary_test.cpp` verifies hook activation idempotency, target capability predicates, document generation preview, and configuration JSON round-trip.
- The target dependency DAG (`docs/architecture-deps.mmd`) remains acyclic.

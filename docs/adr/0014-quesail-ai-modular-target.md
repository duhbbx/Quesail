# ADR 0014: Extract `quesail_ai` Standalone CMake Target

- **Status:** Accepted
- **Date:** 2027-01-01

## Context

Following ADR-0012 (`quesail_dba`) and ADR-0013 (`quesail_migration`), AI assistant runtime modules (`ai_agent`, `ai_completion`, `ai_local_cli`, `ai_rag_advisor`, `ai_skills`) and ChangePlan audit persistence (`change_plan_audit`) still lived inside the monolithic `quesail_core` target.

Link-time analysis confirmed zero inbound references from `quesail_core` itself to those 5 `.cpp` files (only `src/core/migration_memory.cpp`, which already lives in `quesail_migration`, includes `quesail/ai_rag_advisor.hpp`). By contrast, `ai_completion.cpp` + `ai_protocol.cpp` (used by `ai_profiles.cpp`) and `change_plan_pipeline.cpp` + `change_plan_rules.cpp` (used by `rpc_contract_adapters.cpp` and `quesail_engine.cpp`) remain in `quesail_core` so no runtime hook indirection is needed.

## Decision

Extract 5 zero-inbound-ref `.cpp` implementation files and 2 `Q_OBJECT` public headers (`ai_agent.hpp`, `ai_local_cli.hpp`) into a new static library target `quesail_ai` defined in `cmake/QuesailAi.cmake` (`PUBLIC quesail_core ${QUESAIL_QT}::Network`).

- `quesail_migration` links `quesail_ai` publicly (for `migration_memory.cpp`).
- `quesail_desktop_ui` links `quesail_ai` publicly (serving `ai_change_plan_bridge.cpp`, `change_plan_audit_dialog.cpp`, `lineage_plan_pane.cpp`, and `ai_assistant.cpp`).
- `quesail-cli` links `quesail_ai` directly.
- Headless targets (`quesail-worker`, `quesail-driver-host`, `quesail-federate`, `quesail-local-databases`) do not link `quesail_ai`.
- `tests/ai_module_boundary_test.cpp` verifies standalone linking and execution against `quesail_ai`.

## Consequences

- `quesail_core` shrinks further with zero runtime hooks or caller breakage.
- Changes to AI agent/completion/CLI/RAG/skills/audit modules no longer force relinking unrelated headless tools.
- The target dependency DAG (`docs/architecture-deps.mmd`) stays acyclic (238 targets, 0 cycles) and is enforced by `scripts/check-include-fanout.py --check --check-graph`.

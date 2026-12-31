# ADR 0011: `QuesailEngine` Dual-Mode Headless Control Plane

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

Across M1–M3, Quesail introduced foundational building blocks in `quesail_core`:
- `EngineRegistry` (declarative dialect manifests)
- `SemanticGraph` (4-layer structural, lineage, storage/PII, and script graph)
- `CapabilityCatalog` (unified action/tool definitions and policy gate)
- `ChangePlan` pipeline (compiler + graph + policy + rollback verification)
- Schema-First RPC contracts (`quesail::rpc`)

Without a single facade coordinating these services, desktop panes, CLI commands, MCP servers, and the resident worker daemon would each wire them independently.

## Decision

Introduce **`quesail::QuesailEngine`** (`include/quesail/quesail_engine.hpp`, `src/core/quesail_engine.cpp`) inside `quesail_core` (zero Qt Widgets dependencies):
1. **In-Process Mode (default for Desktop)**: callers invoke direct C++ methods (`ingestMetadataSnapshot`, `attachStorageSnapshot`, `attachComplianceReport`, `verifyChangePlan`, `computeDropImpact`, `buildRagContextForSql`) with zero JSON serialization overhead.
2. **Daemon Mode (for Web / CLI / MCP / Remote)**: `startDaemon(socketPath)` binds an owner-only (`0600`) local Unix domain socket speaking length-prefixed JSON-RPC 2.0 using the exact same `dispatchJsonRpc()` handler table and `quesail::rpc` DTOs.
3. **Structured Event Bus**: thread-safe `subscribeEvents` / `unsubscribeEvents` / `recentEvents` emitting bounded, monotonically sequenced `EngineEvent` records whenever graph state, change plans, or daemon lifecycle changes occur.
4. **Extensible RPC Table**: `registerRpcHandler` / `unregisterRpcHandler` allows host binaries (`quesail-worker`, CLI, tests) to attach domain handlers without modifying the core engine header.

## Consequences

- Desktop keeps zero-copy in-process performance while Web/CLI/MCP converge on a single control-plane contract.
- Parity between In-Process and Daemon execution is enforced by `tests/quesail_engine_test.cpp`.
- No existing UI or worker flows are broken; callers migrate incrementally.

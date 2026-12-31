# ADR 0008: Unified Semantic Graph (`SemanticGraph` Layer 1–4)

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

Metadata snapshots (`MetadataSnapshot`), column lineage (`ColumnLineageGraph`), object dependencies, server storage usage (`DatabaseStorageSnapshot`), and PII compliance findings currently live in disconnected caches with inconsistent object keys. As a result, SQL hover tracing, `DROP / ALTER COLUMN` impact pre-checks, storage advisors, and AI context retrieval each re-query or re-normalize metadata independently, causing duplicate probes and divergent answers.

## Decision

1. **Introduce `quesail::SemanticGraph` (`include/quesail/semantic_graph.hpp`, `src/core/semantic_graph.cpp`)**:
   - Lives in `quesail_core` with pure QtCore/C++ types (zero Qt Widgets or desktop UI dependencies).
   - Thread-safe for read-heavy workloads via `QReadWriteLock`, exposing a monotonically increasing `revision()`.
2. **Canonical `EntityId` Keying**:
   - Normalize every entity to `EntityId = { profileId, database, schema, kind, name, column }` with case-sensitive `profileId` and case-folded SQL identifiers in `canonicalKey()`.
3. **Four-Layer Incremental Rollout**:
   - **Layer 1 (M1.4)**: Structural nodes and edges projected from `MetadataSnapshot` (`Table`, `View`, `MaterializedView`, `Routine`, `Trigger`, `Sequence`, `Column`, `Contains`, `ForeignKey`) with scope-atomic replacement that preserves attached runtime aspects across refreshes.
   - **Layer 2 (M2)**: Static semantic edges (`ViewSource`, `RoutineReference`) derived from `column_lineage` and `object_dependencies`.
   - **Layer 3 (M1.4 seed / M2)**: Runtime and governance aspects (`StorageAspect` from `DatabaseStorageSnapshot`, PII classification).
   - **Layer 4 (M2)**: Workspace SQL script references (`ScriptReference`).
4. **Shared Bounded Graph Query**:
   - Provide `collectImpactSubgraph(seed, maxDepth, maxNodes)` as the bounded BFS derived view shared by DDL impact analysis, hover lineage, and AI Graph RAG.

## Consequences & Enforcement

- **Layer Isolation**: Verified by `scripts/check-arch-boundaries.py` (no Qt Widgets includes in `include/quesail/` or `src/core/`).
- **Compatibility**: Fully compatible with Qt 5.15 / C++17 (`QUESAIL_WIN7`).
- **Incremental Adoption**: Existing consumers continue running unchanged until migrated in M2.

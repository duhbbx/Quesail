# ADR 0006: Declarative `EngineRegistry` & Opt-In Driver Traits

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

`quesail::DatabaseKind` has grown to 245 engines (~6,679 references, 354 `switch (driver)` statements, and 32 virtual methods on `quesail::Database`). Adding a new engine or rolling out a cross-cutting feature currently creates $O(M \times N)$ fan-out across `src/core/`, `src/drivers/`, and `apps/desktop/`.

Existing capability descriptors such as `QuerySurfaceSpec`, `DataSurfaceSpec`, and `CatalogSurfaceSpec` (ADR-0005) have already proven the value of centralizing per-engine rules at the UI boundary. The next step is to apply the same declarative, opt-in capability model to the driver and engine-metadata layers without breaking Qt 5.15 / C++17 (`QUESAIL_WIN7`) builds or forcing a big-bang rewrite.

## Decision

1. **Typed Capability Traits on `Database`**:
   - Add `enum class DriverTraitId`, `virtual void *queryTrait(DriverTraitId)`, and `template <typename T> T *asTrait()` to `quesail::Database` (`include/quesail/database.hpp`).
   - Freeze the base `Database` virtual method count at 33 (32 legacy virtuals + `queryTrait`). New engine capabilities must be declared as opt-in Trait interfaces (starting with `IStorageInspector`, `ICatalogProvider`, and `ITableDesigner`) instead of adding more virtual methods to `Database`.
   - Using `queryTrait` avoids RTTI / `dynamic_cast` overhead and keeps full compatibility with Qt 5.15 / C++17 (`QUESAIL_WIN7`).
2. **Declarative `EngineRegistry` & Engine Manifest Packs (`resources/engines/*.json`)**:
   - Centralize static engine metadata (family, default port, icon, SQL dialect, scope mode, capability flags, storage/catalog strategies) into declarative JSON manifests loaded once into `EngineRegistry`.
   - Migrate hand-maintained `switch (DatabaseKind)` tables incrementally rather than in one risky rewrite.
3. **Ratchet Enforcement**:
   - Enforce downward-only ratchets on `switch (DatabaseKind)` sites and `Database` virtual method counts via `scripts/check-engine-switch-ratchet.py` (`[22/22]` in `scripts/check-ui-standards.sh`) so legacy sites shrink monotonically and new engines target $O(1)$ manifest + trait wiring.

## Checklist for Adding a New Engine Capability

1. Define a focused Trait interface (e.g., `IStorageInspector`) with a new `DriverTraitId` value instead of adding a virtual method to `quesail::Database`.
2. Return the trait pointer from `queryTrait(DriverTraitId)` only in drivers that implement it (all other drivers inherit the default `nullptr`).
3. Record capability flags and static metadata in `EngineRegistry` / engine manifests rather than scattering new `switch (driver)` branches.

## Consequences & Enforcement

- **Compatibility**: Fully compatible with `QUESAIL_WIN7` (Qt 5.15 / C++17).
- **Incremental Rollout**: Existing drivers continue compiling and running unchanged while traits and manifests are adopted one vertical slice at a time during M1–M2.
- **Trade-off**: `queryTrait` relies on a strict `DriverTraitId` ↔ interface-type mapping (enforced via `asTrait<T>()` static trait ID binding).

# ADR 0009: Verifiable `ChangePlan` Pipeline & Deterministic Self-Correction Loop

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

AI-generated and user-authored SQL/DDL proposals risk dialect hallucinations, missing object references, unintended downstream breakage across foreign keys/views/routines/scripts, sensitive-data exposure, and production lock outages when executed directly. Quesail already owns deterministic infrastructure—the SQL compiler (`quesail_sql`), `SemanticGraph` (ADR-0008), `assessAgentSqlWriteRisk`, and `CapabilityCatalog`—so change proposals can be verified deterministically before reaching any database connection.

## Decision

1. **Introduce `quesail::ChangePlan` (`include/quesail/change_plan.hpp`, `src/core/change_plan_pipeline.cpp`)**:
   - Lives in `quesail_core` (pure QtCore/C++, zero UI dependencies) so Desktop `ChangePlanCard` (M3-B), CLI, MCP Server, and Web share one verification gate.
2. **Four-Stage Deterministic Verification (`verifyChangePlan`)**:
   - **Stage 1 (Compiler & Linter)**: Splits statements via `sql::splitStatements`, compiles each with `sql::compiler::compile`, and runs `sql::optimizer::lintSql` when available.
   - **Stage 2 (SemanticGraph)**: Extracts referenced entities, checks optional existence against `SemanticGraph`, computes multi-hop downstream impact (`computeSemanticDropImpact`), flags `High`/`Critical` PII governance exposure, and detects large-table DDL lock risk (`StorageAspect`).
   - **Stage 3 (Risk & Policy Gate)**: Combines `assessAgentSqlWriteRisk` with `CapabilityCatalog::evaluatePolicy` (escalating DDL with downstream impact or large-table lock risk to `Destructive`) to produce `ChangePlanVerdict` (`Ready`, `NeedsApproval`, `Blocked`).
   - **Stage 4 (Rollback Skeleton)**: Generates deterministic rollback SQL for reversible DDL (`CREATE TABLE/INDEX/VIEW`, `ALTER TABLE ... ADD COLUMN`), transaction guidance for DML, and marks `DROP`/`TRUNCATE` as irreversible.
3. **Bounded Self-Correction Loop (`verifyAndRepairChangePlan`)**:
   - When Stage 1 or Stage 2 fails, feeds structured `ChangePlan` diagnostics to a caller-supplied repair callback (default 2 rounds, hard cap 3). Every repaired proposal is re-verified from scratch, and policy/approval gates are never bypassed.

## Consequences & Enforcement

- **Safety**: High-risk proposals produce machine-readable `toJson()` artifacts for approval UIs and immutable audit logs.
- **Testability**: Entire verification and self-correction loop runs deterministically without live database connections.
- **Compatibility**: Fully compatible with Qt 5.15 / C++17 (`QUESAIL_WIN7`).

# Architecture Decision Records (ADRs)

This directory documents durable engineering and architecture decisions for Quesail.

| ID | Title | Status |
|---|---|---|
| [0001](0001-sql-tooling-qt-independence.md) | Keep SQL Language Tooling Independent from Qt | Accepted |
| [0002](0002-worker-thread-driver-isolation.md) | Keep Database Drivers & Network I/O on Worker Threads | Accepted |
| [0003](0003-qt-native-child-window-and-iosurface-hygiene.md) | Qt Native Child Window & macOS `IOSurface` Hygiene | Accepted |
| [0004](0004-ratchet-based-quality-gates.md) | Ratchet-Based Quality Gates Over Big-Bang Rewrites | Accepted |
| [0005](0005-capability-driven-query-surface.md) | Capability-Driven `QueryPane` Surface for Multi-Engine & NoSQL Workloads | Accepted |
| [0006](0006-engine-registry-and-driver-traits.md) | Declarative `EngineRegistry` & Opt-In Driver Traits | Accepted |
| [0007](0007-command-registry-and-task-scope.md) | Unified `CommandRegistry` & `TaskScope` Structured Concurrency | Accepted |
| [0008](0008-unified-semantic-graph.md) | Unified Semantic Graph (`SemanticGraph` Layer 1–4) | Accepted |
| [0009](0009-verifiable-change-plan-pipeline.md) | Verifiable `ChangePlan` Pipeline & Deterministic Self-Correction Loop | Accepted |
| [0010](0010-schema-first-rpc-contracts.md) | Schema-First RPC Contracts & Legacy Monolith Ratchet | Accepted |
| [0011](0011-quesail-engine-dual-mode-control-plane.md) | `QuesailEngine` Dual-Mode Headless Control Plane | Accepted |
| [0012](0012-quesail-dba-modular-target.md) | Extract `quesail_dba` Standalone CMake Target | Accepted |
| [0013](0013-quesail-migration-modular-target.md) | Extract `quesail_migration` Standalone CMake Target | Accepted |

## Strategic Blueprint

- [Architecture Evolution Blueprint](../architecture-evolution-blueprint.md) — 全景架构审视、工程级改进模式、更高阶系统范式跃迁（Headless Control Plane、统一语义图谱、可验证变更流水线、AI-Native 确定性闭环、$O(M+N)$ 声明式引擎分层）与三阶段演进路线图。

## Template

- **Status**: Proposed / Accepted / Superseded
- **Context**: What problem or constraint forced a decision?
- **Decision**: What rule or architecture choice did we adopt?
- **Consequences**: Trade-offs, enforcement gates, and follow-up costs.

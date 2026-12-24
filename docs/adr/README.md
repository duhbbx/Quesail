# Architecture Decision Records (ADRs)

This directory documents durable engineering and architecture decisions for Quesail.

| ID | Title | Status |
|---|---|---|
| [0001](0001-sql-tooling-qt-independence.md) | Keep SQL Language Tooling Independent from Qt | Accepted |
| [0002](0002-worker-thread-driver-isolation.md) | Keep Database Drivers & Network I/O on Worker Threads | Accepted |
| [0003](0003-qt-native-child-window-and-iosurface-hygiene.md) | Qt Native Child Window & macOS `IOSurface` Hygiene | Accepted |
| [0004](0004-ratchet-based-quality-gates.md) | Ratchet-Based Quality Gates Over Big-Bang Rewrites | Accepted |
| [0005](0005-capability-driven-query-surface.md) | Capability-Driven `QueryPane` Surface for Multi-Engine & NoSQL Workloads | Accepted |

## Template

- **Status**: Proposed / Accepted / Superseded
- **Context**: What problem or constraint forced a decision?
- **Decision**: What rule or architecture choice did we adopt?
- **Consequences**: Trade-offs, enforcement gates, and follow-up costs.

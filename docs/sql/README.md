# Quesail SQL 编译器、语法与方言文档索引

本目录集中存放 Quesail 独立 SQL 内核（`src/sql/`、`include/quesail/sql/`，零 Qt 依赖、C++17 兼容）的架构评审、演进路线图、CST/LSP 横向评估与方言覆盖进度。

## 核心架构评审与对比

- **[sql-syntax-roadmap-v17.md](sql-syntax-roadmap-v17.md)** — v17 演进路线图（Track 3 整数 `SymbolId` Token 索引 + `Parser::failAt` 异常集中化；Track 4 多步 DDL 迁移安全证明 + 内置 LIA/LRA 差分逻辑与 3VL SMT 求解器）
- **[sql-syntax-roadmap-v16.md](sql-syntax-roadmap-v16.md)** — v16 演进路线图（3 波次 × 3 条深水正交轨道：64B SIMD 结构位图、SoA Token/Interner、Hash-Consing + CST Query、投机歧义分叉、Overlay Catalog、SQO + 反例生成器、三态注释锚定与语义 Lint）
- **[sql-syntax-roadmap-v15.md](sql-syntax-roadmap-v15.md)** — v15 语法层架构演进路线图（组合式 Clause Mixin、Event-Driven CST + 零拷贝 Typed AST 视图、Pratt 解析、有界 Packrat、Resilient LL / CPCT+、微语法 DSL 与 CST Fuzzing）
- **[sql-architecture-roadmap-v13.md](sql-architecture-roadmap-v13.md)** — v13 演进路线图（SWAR 预扫描、函数签名类型求值、Doc IR 打印器、常量引导等价验证、双向/流敏感类型、Braun 最小 SSA、`QSQL054`/`QSQL055`、Salsa Durability、冷区 `GreenArena` 压缩与 Schema 代码生成）
- **[sql-architecture-review-v12.md](sql-architecture-review-v12.md)** — 全链路架构深度审视（词法、语法、语义、格式化、过程脚本、转换、优化七维痛点与算法设计、5 个创新点及 P0/P1/P2 落地记录）
- **[sql-cst-lsp-architecture-comparison.md](sql-cst-lsp-architecture-comparison.md)** — Quesail CST/LSP 与 `rowan`、Biome、`cstree`、JetBrains PSI 的横向架构对比评估

## 方言覆盖进度

- **[sql-dialect-progress.md](sql-dialect-progress.md)** — 各数据库方言与兼容模式的语法覆盖、专项回归测试与接入进度

## 演进路线图（按版本）

- [sql-architecture-refactor-roadmap.md](sql-architecture-refactor-roadmap.md) — v1 架构重构基线与 Phase 0–5 目标终态
- [sql-architecture-roadmap-v2.md](sql-architecture-roadmap-v2.md) — v2 路线图（Phases 13–18：增量编译、错误恢复、方言扩展槽位与 `RexArena`）
- [sql-syntax-ide-roadmap-v3.md](sql-syntax-ide-roadmap-v3.md) — v3 路线图（Phases 19–22：IDE 编辑体验、AST 格式化与 Fuzz 鲁棒性）
- [sql-syntax-ide-roadmap-v4.md](sql-syntax-ide-roadmap-v4.md) — v4 路线图
- [sql-syntax-ide-roadmap-v5.md](sql-syntax-ide-roadmap-v5.md) — v5 路线图（CST / LSP / 40 条优化器联动 Lint 规则）
- [sql-syntax-ide-roadmap-v6.md](sql-syntax-ide-roadmap-v6.md) — v6 路线图
- [sql-syntax-ide-roadmap-v7.md](sql-syntax-ide-roadmap-v7.md) — v7 路线图
- [sql-syntax-ide-roadmap-v9.md](sql-syntax-ide-roadmap-v9.md) — v9 路线图
- [sql-syntax-ide-roadmap-v10.md](sql-syntax-ide-roadmap-v10.md) — v10 路线图（Phases 52–54）
- [sql-syntax-ide-roadmap-v11.md](sql-syntax-ide-roadmap-v11.md) — v11 路线图（Phases 55–58：`ScopeResolver`、`RefactoringEngine`、`Portable` 转换与拓扑迁移）

## 关联架构决策与对象文档

- [ADR-0001：SQL 工具链与 Qt UI 解耦](../adr/0001-sql-tooling-qt-independence.md)
- [数据库调试器设计](../design/database-debugger.md)
- [程序包](../package-objects.md) · [视图](../view-objects.md) · [序列](../sequence-objects.md) · [例程支持](../routine-object-support.md) · [查询片段](../query-snippets.md)

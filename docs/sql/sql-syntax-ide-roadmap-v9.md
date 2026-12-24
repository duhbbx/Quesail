# Quesail SQL 平台架构演进路线图 v9（Phase 48 – Phase 51）

> 分支：`feat/sql-platform-v9`（基于 `main` / Phase 47 合并基线 `6190ebc77`）  
> 目标：补齐与 JetBrains DataGrip、rust-analyzer（`rowan` + `salsa`）及 Biome 之间仅存的 4 项工程体验差距。

---

## 演进总览

| 阶段 | 主题 | 核心交付 | 验收指标 |
| :--- | :--- | :--- | :--- |
| **Phase 48** | 全文档无损 CST 格式化器 | `include/quesail/sql/cst/formatter.hpp`、`src/sql/compiler/cst_formatter.cpp`（Wadler-Lindig Doc IR + 100% 注释保留 + 局部错误语句原样保留）及桌面/LSP 接线 | 语句内外 `--` / `/* */` 注释 100% 保留、幂等、错词语句不破坏、`16/16` SQL 测试通过 |
| **Phase 49** | 过程体 & 多层 CTE 子块级增量与 Early Cutoff | `IncrementalCstSession` 独立闭合子块（`BeginEndBlock` / `CteDefinition` / 包体成员）绿树复用；CTE 签名摘要与过程成员级分析缓存 | 超长存储过程与多层 CTE 局部编辑毫秒级复用未修改分支 |
| **Phase 50** | Schema 安全重构与级联迁移 DDL 生成 | 基于 `CatalogSnapshot` + 持久化 `SqlWorkspaceStubIndex` 的对象依赖拓扑与分方言安全迁移脚本预览，接入 `SqlWorkspaceUsagesDialog` 与 LSP CodeAction | 表/列重命名与删列影响分析自动生成分方言 `ALTER` 与依赖视图重建草案 |
| **Phase 51** | 主 Parser CST 事件深化与高频 LSP 协议补齐 | `OVER` 窗口帧、DDL 约束、`CASE`/`CAST`/子查询事件流补全；`textDocument/documentHighlight`、`textDocument/linkedEditingRange`、`textDocument/codeLens` | 零 Qt LSP 补齐同文档符号高亮、别名联动编辑与引用计数 Lens |

# Quesail roadmap

[中文路线图](#中文路线图) · [Missing features & priority roadmap (中文)](docs/feature-roadmap.md) · [Workbench feature roadmap (中文)](docs/workbench-roadmap.md) · [Driver integration roadmap (中文)](docs/product-roadmap.md) · [SSH workspace roadmap (中文)](docs/ssh-roadmap.md)

## Next

- Expand real-server testing for the existing database adapters, including authentication, catalog browsing, server plans, and cancellation.
- Complete install, signed in-app auto-update, and upgrade verification for desktop packages, including UOS, Kylin, and HarmonyOS target systems.
- Extend SQL completion, diagnostics, AST-based code folding, and conversion for database-specific DDL, routines, and procedural scopes. Document unsupported constructs as they are encountered.
- Expand regression coverage for ER reverse engineering, schema diffs, large-model rendering, Chen-style ER notation, and full-canvas SVG export.
- Deliver core P0 workbench gaps: direct connection/schema diff & sync, PK/unique-key table data diff & sync, heterogeneous cross-database transfer, searchable local SQL execution history, streaming Excel (`.xlsx`) import/export with multi-format Copy-As, and RDBMS live session/lock-tree monitoring.
- Deliver desktop adoption & P1 productivity gaps: Dark Mode and multi-language UI (`i18n`), third-party connection import (Navicat, DBeaver, DataGrip, TablePlus), DB connection environment badges and PII masking, DuckDB drag-and-drop local file analytics, column-level SQL lineage, and package-manager distribution (`Homebrew`, `Scoop`, `Winget`, `Flatpak`, standalone CLI/MCP) with core package footprint reduction.

## Later

- Broaden supported database families once their drivers and core workflows can be tested, and complete native OLAP table designers and grid write coverage.
- Improve local plan analysis, side-by-side Explain Plan diffs, and query optimization advice, with benchmarks for representative workloads.
- Expand database comparison, visual query building, interactive BI dashboards, and desktop federated query workspaces with SQL previews and validation before applying changes.
- Add Docker self-hosted Web workbench mode and Kubernetes/LDAP infrastructure workspaces alongside existing S3 Object Storage and SSH Server Ops.
- Integrate cloud-native authentication (AWS IAM/SSO, Azure Entra ID, GCP OAuth2/ADC, broader Kerberos) and external secret managers (Vault, 1Password, Bitwarden), automation pipelines with a headless CLI runner, Git-backed non-sensitive team workspace sync, and an out-of-process signed plugin SDK & catalog.

# 中文路线图

[English roadmap](#quesail-roadmap) · [高价值功能缺失与优先级路线图](docs/feature-roadmap.md) · [工作台功能路线图](docs/workbench-roadmap.md) · [驱动接入路线图](docs/product-roadmap.md) · [SSH 工作区路线图](docs/ssh-roadmap.md)

## 近期

- 扩充现有适配器的真实数据库测试，覆盖认证、目录浏览、执行计划和取消查询。
- 验证桌面安装、应用内签名自动更新与升级流程，以及统信 UOS、麒麟和鸿蒙上的构建与运行。
- 扩展数据库特有 DDL、函数、存储过程和过程作用域的补全、诊断、基于 AST 的代码折叠与转换，并记录尚未覆盖的语法。
- 扩充 ER 逆向工程、结构差异、大模型绘制与导出的回归测试，并补齐 Chen 氏图表示法与完整画布矢量 SVG 导出。
- 交付核心工作台 P0 缺口：库/Schema 直接结构比对与同步、表数据级比对与同步、异构跨库迁移向导、可检索的本地 SQL 执行历史、流式 Excel (`.xlsx`) 导入导出与多格式 Copy-As，以及 RDBMS 实时会话与锁等待树监控。
- 交付桌面体验与 P1 效率缺口：深色模式与界面国际化（`i18n`）、Navicat/DBeaver/DataGrip/TablePlus 连接导入、数据库连接环境色标与 PII 结果脱敏、基于 DuckDB 的拖拽本地文件分析、字段级 SQL 血缘可视化，以及接入 `Homebrew`/`Scoop`/`Winget`/`Flatpak` 与独立 CLI/MCP 分发并治理核心安装包体积。

## 后续

- 在驱动和核心工作流可验证的基础上，逐步增加数据库类型，并补齐 OLAP 原生表设计与数据网格写入覆盖。
- 改善本地计划分析、执行计划并排对比（Explain Plan Diff）与 SQL 优化建议，并记录代表性场景的基准数据。
- 扩展数据库结构比对与迁移、可视化查询构建、交互式 BI 看板及桌面端跨库联邦查询工作区，支持在应用变更前预览和验证 SQL。
- 增加 Docker 自托管 Web 工作台模式，并在现有 S3 对象存储与 SSH 服务器运维之外补充 Kubernetes 资源浏览与 LDAP 目录工作区。
- 接入云原生认证（AWS IAM/SSO、Azure Entra ID、GCP OAuth2/ADC、全引擎 Kerberos）与外部密钥库（Vault / 1Password / Bitwarden）、自动化批处理编排与无头 CLI 流水线、Git 驱动的非敏感团队配置同步，以及独立进程签名插件 SDK 与扩展目录。

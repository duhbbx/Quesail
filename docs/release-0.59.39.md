# Quesail 0.59.39

Major multi-wave roadmap release delivering P0–P3 workbench, data engineering, governance, infrastructure, and ecosystem capabilities in native C++20 and Qt Widgets:

- **Schema & Data Workflows (P0-1, P0-2, P0-3)**: Direct connection/schema diff and FK-ordered sync (`SchemaComparePane`), bounded primary/unique-key row-level data diff and transactional sync (`DataComparePane`), and cross-database heterogeneous migration with dialect type mapping and row-count verification (`DataTransferPane`).
- **Execution History, Excel/Exports & Monitoring (P0-4, P0-5, P0-6)**: Automatic credential-free local SQL execution history (`QueryHistoryStore` & `QueryHistoryPane`), streaming native `.xlsx` codec + Markdown/HTML/NDJSON exports + Copy-As formats (`INSERT`/`IN (...)`/JSON/Markdown) + spreadsheet/CSV Import Wizard, and RDBMS live session monitor with blocking-tree inspection (`DbMonitorPane`).
- **Themes, i18n, Guardrails & Migration (P1-1, P1-2, P1-3)**: Semantic Light/Dark palette tokens (`Dark Mode` toggle), bilingual dictionary engine (`i18n.hpp`), one-click Navicat/DBeaver/DataGrip/TablePlus connection import, connection environment tags (`Prod`/`Staging`/`Test`/`Dev`), and configurable PII masking (`PiiMaskingDialog`, `QueryPane` masking preview, and AI text redaction).
- **Analytics, Visual Query & ER Enhancements (P1-4, P1-5, P1-6, P1-7)**: Drag-and-drop Visual Query Builder with FK join inference (`VisualQueryBuilderPane`), interactive result chart view (`ChartViewWidget`) and multi-card BI dashboards (`BiDashboardPane`), full-canvas Crow's-Foot and Chen-notation ER SVG export, Power Grid selection stats / quick-filter SQL / FK jump navigation / row-transpose & rich cell inspector (`CellInspectorDrawer`), zero-connection local file SQL analytics (`FileAnalyticsPane`), and column lineage + Explain Plan diff (`LineagePlanPane`).
- **Editor, Packaging & Enterprise Platform (P1-8, P1-9, P2-1..P2-7, P3-1..P3-3)**: Desktop cross-DB Federated Query workspace (`FederatedQueryPane`), lexical SQL code folding, Git SQL workspace (`GitWorkspacePane`), IDE keymap presets (`KeymapDialog`), Homebrew/Scoop/Winget/Flatpak/npm manifests + footprint audit (`scripts/audit-package-footprint.sh`), in-memory cloud auth & Vault/1Password/Bitwarden secret resolution (`CloudSecretDialog`), batch automation pipelines & headless CLI runner (`AutomationPane`, `quesail-cli pipeline`), SHA-256/signature update verifier (`UpdateDialog`), ClickHouse/Doris/StarRocks native table designer (`OlapDesignerDialog`), zero-credential Git-friendly team sync (`TeamSyncDialog`), self-hosted Docker web workbench (`WebWorkbenchServer`, `quesail-cli web`), Kubernetes & LDAP browser (`InfraBrowserPane`), out-of-process JSON-RPC plugin SDK & catalog (`PluginManagerDialog`), AI schema RAG / slow-SQL advisor / NL-to-chart, and schema-less Protobuf wire decoder & MQ/SSH P2 diagnostics (`MqSshToolsDialog`).

### SQL dialects

- MySQL recognizes column and table `CHECK` enforcement and the `ALTER CHECK` and `DROP CHECK` actions. The compiler checks their MySQL 8.0.16 version boundary.
- PostgreSQL recognizes `DROP INDEX CONCURRENTLY`, preserves the concurrency flag in the SQL model, and detects its use inside an explicit transaction. It also supports validating and renaming table constraints.
- Oracle and Dameng DM8 recognize standalone trigger enablement, disablement, and compilation. Oracle retains its PL/SQL compiler options, and DM8 retains `COMPILE DEBUG`.
- SQL Server recognizes single, multiple, and all-trigger enablement and disablement at relation, database, and server scope. Catalog-backed analysis can report a missing target relation.

## 简体中文

多波次并行推进里程碑版本，在纯原生 C++20 与 Qt Widgets 架构下集中交付 P0–P3 路线图核心工作台、数据工程、安全治理与基础设施能力：

- **结构比对、数据比对与异构迁移（P0-1 / P0-2 / P0-3）**：新增库/Schema 直接结构差异比对与外键拓扑排序同步（`SchemaComparePane`）、基于主键/唯一键的逐行有界数据比对同步（`DataComparePane`），以及支持跨方言类型映射与行数核验的跨库迁移工作区（`DataTransferPane`）。
- **执行历史、Excel 编解码与数据库监控（P0-4 / P0-5 / P0-6）**：在本地存储自动记录零凭据 SQL 执行历史（`QueryHistoryPane`）；交付原生流式 `.xlsx` 读写、Markdown/HTML/NDJSON 导出、多格式“复制为”（`INSERT` / `IN (...)` / JSON / Markdown）与导入向导；新增 RDBMS 实时会话、慢日志与阻塞锁树排查面板（`DbMonitorPane`）。
- **深色模式、国际化、三方导入与生产安全防线（P1-1 / P1-2 / P1-3）**：引入语义化深浅色主题色板、中英文词典切换引擎（`i18n`）、Navicat/DBeaver/DataGrip/TablePlus 连接配置导入、连接环境徽标（开发/测试/预发/生产），以及可配置 PII 敏感数据脱敏预览与 AI 上下文红线遮蔽（`PiiMaskingDialog`）。
- **可视化查询、BI 看板、ER 矢量图与网格效率（P1-4 / P1-5 / P1-6 / P1-7）**：新增带外键自动连线的可视化查询构建器（`VisualQueryBuilderPane`）、查询结果即时图表、多卡片 BI 看板（`BiDashboardPane`）、Crow's-Foot 与 Chen 氏 ER 全画布 SVG 导出、结果集框选实时统计 / 右键快速筛选 SQL / 外键跳转 / 行转列与富内容检视抽屉（`CellInspectorDrawer`）、本地文件直查（`FileAnalyticsPane`），以及字段血缘与执行计划并排对比（`LineagePlanPane`）。
- **工程体验、包分发与企业扩展能力（P1-8 / P1-9 / P2-1..P2-7 / P3-1..P3-3）**：上线桌面端联邦查询工作区（`FederatedQueryPane`）、SQL 代码折叠、Git SQL 工作区（`GitWorkspacePane`）、主流 IDE 快捷键预设（`KeymapDialog`）、Homebrew/Scoop/Winget/Flatpak/npm 分发清单与体积审计脚本、云原生认证及 Vault/1Password/Bitwarden 运行时取密（`CloudSecretDialog`）、自动化批处理流水线及无头 CLI（`AutomationPane` / `quesail-cli pipeline`）、应用内校验更新与回滚（`UpdateDialog`）、ClickHouse/Doris/StarRocks 表设计器（`OlapDesignerDialog`）、零凭据团队同步（`TeamSyncDialog`）、Docker 自托管 Web 工作台（`quesail-cli web`）、Kubernetes 与 LDAP 浏览（`InfraBrowserPane`）、独立进程插件 SDK 与目录（`PluginManagerDialog`）、千表 Schema RAG / 慢 SQL 建议 / NL-to-Chart，以及 Protobuf 解码与 MQ/SSH 排障工具（`MqSshToolsDialog`）。

### SQL 方言

- MySQL 支持列级和表级 `CHECK` 的强制执行选项，以及修改和删除检查约束。解析器检查 MySQL 8.0.16 的版本门槛。
- PostgreSQL 支持并发删除索引，保留并发选项，检查显式事务内误用，并支持校验和重命名表约束。
- Oracle 和达梦 DM8 支持启用、禁用和编译触发器。Oracle 保留 PL/SQL 编译选项，达梦保留 `COMPILE DEBUG`。
- SQL Server 支持在表或视图、数据库和服务实例作用域启用或禁用触发器。目录完整时，语义分析可报告不存在的目标表或视图。

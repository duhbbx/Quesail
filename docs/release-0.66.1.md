# Quesail 0.66.1

> **Stable Release / 正式版** · Released `2026-12-31` · Based on `v0.66.0`

## 重点更新 / Highlights

- **SemanticGraph 语义图谱与影响分析**：落地 Layer 1–4 语义图谱骨架、存储容量与 PII 治理元数据持久化、按需定义读取、热恢复与可视化检视弹窗，打通 SQL 悬浮增强、补全丰富、`DropImpactPanel` 级联影响分析与 Graph RAG，并同步暴露 RPC / Web / CLI / MCP 接口。
- **ChangePlan 四阶段变更校验**：新增确定性 `ChangePlan` 四阶段预检与自愈回路、可复用 `ChangePlanCard` 组件及 `AiAgent` 工具链集成，支持生产连接防护与语义图谱联动；修复 `quesail_execute_sql` 预检拦截误伤运行时回滚与缺少附近 SQL 上下文的问题。
- **控制面与架构模块化**：新增 `QuesailEngine` 双模控制面与事件总线、Schema-First RPC 契约 pilot 与三端代码生成（C++ / TypeScript / Go）及漂移棘轮、统一 `CapabilityCatalog` / `CommandRegistry` 与 `QuickJump` 集成、`TaskScope` 结构化并发、扩展至 59 种引擎的声明式 `EngineRegistry`，并拆分独立 `quesail_dba` 与 `quesail_migration` CMake 目标。
- **统一 BI 图表与 12 列仪表盘**：重构统一图表引擎（P0–P3）、主题原生 `chart_painter` 与 12 列 BI 仪表盘，支持仪表盘切库、卡片弹窗重设计、SpinBox 内边距修复，并修复 Qt 5.15 下 `QColor::getHslF` 参数类型兼容性。
- **跨库元数据、DDL 与会话可靠性**：支持 PG / openGauss / MariaDB `SELECT FROM sequence` 解析、扩展与 JDBC Catalog 元数据持久化、内联 `CASCADE` 删除体验与多库依赖检测、数据生成器多表外键拓扑排序及类型规则扩展、会话重连策略与保活控制，以及 `DataGenerator` / `BiDashboard` 标签页会话恢复。
- **桌面体验与工程门禁**：优化编辑器导航、状态详情去重并展示失败 SQL、修复 `openTriggerFunction` 与禁用对象徽章、优化 UpdateCenter 徽章对齐与主题样式表守护、DBA 工具箱表格自适应与 WDR 授权横幅；新增离线驱动目录、Qt 5.15 `QColor::get*F` 与多项棘轮检查。

## 新功能 / Features

- **sql**: support SELECT FROM sequence resolution for PG, openGauss, and MariaDB (`9c2f1d904`)
- **core**: collect and persist extended and JDBC catalog metadata extras (`9a8caf95a`)
- **desktop**: deduplicate status detail dialog and show failed SQL statement (`15b20ef90`)
- **bi**: support database switching, card dialog redesign, and SpinBox padding fix (`28efb35f1`)
- **core,drivers**: add session reconnect policy and keep-alive controls (`3f156cc1d`)
- **desktop**: complete SemanticGraph DropImpact, completion enrichment, warm restore, and inspector dialog (`a9b97e65f`)
- **semantic-graph**: persist Layer 3 storage/PII, add on-demand definitions, and expose RPC/Web/CLI/MCP (`e7130a116`)
- **desktop**: refine editor navigation, AI change plan, Select popups, status labels, and i18n (`edb734450`)
- **bi**: unify chart engine (P0-P3), theme-native painter, and 12-col BI dashboard (`f54458941`)
- **data-gen**: extract generation helpers and expand column type rules (`a56331a62`)
- **drop**: add inline CASCADE drop UX and multi-DB dependency detection (`980f6d3f5`)
- **sql,core**: enhance openGauss/PG DDL, routines, metadata, and sequences (`cd36ec19d`)
- **rpc,ai**: migrate sql safety RPC contracts and wire ChangePlan into AiAgent toolchain (`c87be5c4c`)
- **desktop**: wire ChangePlanCard into AiAssistant with SemanticGraph and production guard (`4bbaf3f45`)
- **core**: expand declarative EngineRegistry manifests to 59 engines and tighten switch ratchet (`95f5bf802`)
- **core**: add QuesailEngine dual-mode control plane facade and event bus (`465223f8b`)
- **rpc**: add Schema-First RPC contracts pilot, 3-target codegen, and drift ratchet (`90155f9d3`)
- **desktop**: add reusable ChangePlanCard widget with offscreen UI tests (`8270c7a55`)
- **core**: add verifiable ChangePlan 4-stage pipeline and self-correction loop (`04815af0d`)
- **core**: add unified CapabilityCatalog and CommandRegistry export bridge (`3c1d85953`)
- **desktop**: wire SemanticGraph feeders and SQL hover enrichment (`39cd35d69`)
- **core**: add SemanticGraph Layers 2-4, DDL impact queries, and Graph RAG (`5591fd56f`)
- **core**: add SemanticGraph Layer 1 skeleton with StorageAspect and impact subgraph (`c8e49b88e`)
- **core**: add Database::queryTrait(), Driver Traits, EngineRegistry PG manifest, and switch ratchet (`b0d0eaa1d`)
- **desktop**: add CommandRegistry, QuickJump integration, Wave2 pilot, and MainWindow freeze gate (`ddfdeafda`)
- **desktop**: add TaskScope structured concurrency and migrate pilot panes (`219c2301a`)

## 问题修复 / Bug Fixes

- **desktop,core,tests**: fix Qt 5.15 `QColor::getHslF`, editor metadata snapshot matching for uninitialized and MySQL empty-schema contexts, AI direct SQL preflight routing, and test fixtures
- **desktop**: fix UpdateCenter badge alignment and guard theme stylesheets (`d5d695682`)
- **triggers,nav**: fix openTriggerFunction, stop toggle flicker, and add disabled object badge (`2d430f7c4`)
- **dba,cluster**: auto-fit toolbox tables, filter container IPs, and add WDR grant banner (`70c9ce0e2`)
- **session**: restore DataGenerator and BiDashboard tabs and skip transient panes (`91afefcde`)
- **ai**: refine assistant database authorization checks and composer layout (`8be321b96`)
- **release**: register SqlCipher as non-Maven platform archive in bundle-offline-drivers.py (`c9bc83d19`)
- **sql**: resolve compiler warnings and add default member initializers across SQL headers and passes (`91c5a1e57`)

## 重构与性能优化 / Refactoring & Performance

- **build**: decouple and extract `quesail_migration` standalone CMake target (`c13936555`)
- **build**: extract `quesail_dba` standalone CMake target (36 leaf modules) (`406b272b5`)
- **core,desktop,dba**: replace 104 engine switches with data-driven spec tables and tighten ratchet (`632b9a43d`, `f0a7c9099`, `48be0b08b`)
- **sql**: add optimizer `regex_cache.hpp`, `static_lookup.hpp` constexpr binary search, and strict `number_parse.hpp` (`9518524ba`, `1b4c5b92d`, `7593dbdaf`)
- **sql**: split `frontends_other.hpp` into embedded/timeseries/warehouse headers and move inline methods out of headers (`d009898ad`, `421c2da45`)

## 工程门禁与 CI / Quality & CI

- **ci**: guard `QColor::get*F` `float*`/`qreal*` mismatch in `scripts/check-qt5-compat.py`
- **ci**: add release concurrency, persist macOS ccache, and skip duplicate ubuntu arm64 test builds (`3e3487a1e`)
- **ci**: validate `driver_packages.cpp` against `bundle-offline-drivers.py` in `check-crossplatform-hygiene.py` (`14d03488b`)
- **quality**: tighten file line-count, RPC monolith, and QueryPane ratchets (`2ec85ed3e`)
- **test**: add 4-layer connector verification pyramid, Vault redaction, and dump menu gating (`74b984ee1`)
- **docs**: add architecture evolution blueprint and ADRs 0006–0008 (`a79bc3461`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.66.0...v0.66.1

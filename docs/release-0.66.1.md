# Quesail 0.66.1

> **Stable Release / 正式版** · Released `2026-12-31` · Based on `v0.66.0`

## 重点更新 / Highlights

- **零仪式自治元数据同步与读会话池**：新增全自动元数据同步、三态导航与读会话连接池（活跃追踪 + 空闲会话超时回收及设置项）。
- **依赖感知批量编译与源码编辑增强**：新增依赖拓扑批量编译调度、全库范围编译、包头/包体拆分错误跳转、编译齿轮入口与源码搜索/状态栏/性能改进；支持达梦例程未声明基类与集合类型检测。
- **多表数据生成与唯一/冲突策略**：新增统一数据生成器入口、多表生成、每行规则独立保存、唯一性与冲突处理策略。
- **SemanticGraph 语义图谱与影响分析**：落地 Layer 1–4 语义图谱骨架、存储容量与 PII 治理元数据持久化、按需定义读取、热恢复与可视化检视弹窗，打通 SQL 悬浮增强、补全丰富、`DropImpactPanel` 级联影响分析与 Graph RAG，并同步暴露 RPC / Web / CLI / MCP 接口；修复窗口析构时的 `SemanticGraphWorkspaceIndexer` UAF 与 `searchNodes` 排序抖动。
- **ChangePlan 四阶段变更校验**：新增确定性 `ChangePlan` 四阶段预检与自愈回路、可复用 `ChangePlanCard` 组件及 `AiAgent` 工具链集成，支持生产连接防护与语义图谱联动；修复 `quesail_execute_sql` 预检拦截误伤运行时回滚与缺少附近 SQL 上下文的问题。
- **控制面与架构模块化**：新增 `QuesailEngine` 双模控制面与事件总线、Schema-First RPC 契约 pilot 与三端代码生成（C++ / TypeScript / Go）及漂移棘轮、统一 `CapabilityCatalog` / `CommandRegistry` 与 `QuickJump` 集成、`TaskScope` 结构化并发、扩展至 59 种引擎的声明式 `EngineRegistry`，并拆分独立 `quesail_dba` 与 `quesail_migration` CMake 目标。
- **统一 BI 图表与 12 列仪表盘**：重构统一图表引擎（P0–P3）、主题原生 `chart_painter` 与 12 列 BI 仪表盘，支持仪表盘切库、卡片弹窗重设计、SpinBox 内边距修复，并修复 Qt 5.15 下 `QColor::getHslF` 参数类型兼容性。
- **桌面体验、零遥测承诺与工程门禁**：优化脚本仓库树形渲染与 Git 状态补全、修复 macOS 弹窗鼠标残留拦截与动画、自绘顶部工具栏标签避免截断、README 明确零遥测与本地优先隐私承诺；新增离线驱动目录、Qt 5.15 `QColor::get*F`、C++17 `[=, this]`、叶子头文件 `<QStringList>` 等棘轮与 `--unit-tests` 快测模式。

## 新功能 / Features

- **desktop**: add zero-ceremony autonomous metadata sync, idle timeout UI, and 3-state navigation (`54ad852a9`)
- **core**: pool read sessions, track activity, and support idle session timeout (`c2f2ff58d`)
- **desktop**: improve batch compile summary, package split error jump, and source editor status and performance (`c87016b72`)
- **data-gen**: add multi-table generation, unique/conflict policies, and unified generator entry (`16519019f`)
- **desktop**: improve source search, batch compile UX, compile gear icon, and error line calibration (`afc2e0d12`)
- **sql**: detect undeclared Dameng routine base-class and collection types (`51060dcce`)
- **batch-compile**: add dependency-aware scheduling, full-database scope, error jump, and SQL Server module refresh (`3917b63d4`)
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

- **desktop**: custom-paint top utility toolbar button labels and tighten expanded spacing (`b3c1d25c1`, `c5eac8ed4`)
- **desktop**: prevent stale macOS popup mouse interception and disable popup animations (`22255985a`)
- **desktop**: detach `SemanticGraphWorkspaceIndexer` and guard async graph access on teardown (`938ed1e98`)
- **core**: include `QString` and `QStringList` in `operation_timing.hpp` (`ai_completion.hpp`, `script_document.hpp`) for Qt 5.15 Win7 builds (`4b7bf3d9e`)
- **desktop,core,tests**: fix Qt 5.15 `QColor::getHslF`, editor metadata snapshot matching for uninitialized and MySQL empty-schema contexts, AI direct SQL preflight routing, and test fixtures (`ce408f41f`)
- **desktop**: fix UpdateCenter badge alignment and guard theme stylesheets (`d5d695682`)
- **triggers,nav**: fix openTriggerFunction, stop toggle flicker, and add disabled object badge (`2d430f7c4`)
- **dba,cluster**: auto-fit toolbox tables, filter container IPs, and add WDR grant banner (`70c9ce0e2`)
- **session**: restore DataGenerator and BiDashboard tabs and skip transient panes (`91afefcde`)
- **ai**: refine assistant database authorization checks and composer layout (`8be321b96`)
- **release**: register SqlCipher as non-Maven platform archive in bundle-offline-drivers.py (`c9bc83d19`)
- **sql**: resolve compiler warnings and add default member initializers across SQL headers and passes (`91c5a1e57`)

## 重构与性能优化 / Refactoring & Performance

- **desktop**: remove redundant `routineOutline` dropdown from `SourcePane` (`72896d42d`)
- **desktop**: optimize script repository tree delegate and git status enrichment (`ff0f2e3d0`)
- **build**: decouple and extract `quesail_migration` standalone CMake target (`c13936555`)
- **build**: extract `quesail_dba` standalone CMake target (36 leaf modules) (`406b272b5`)
- **core,desktop,dba**: replace 104 engine switches with data-driven spec tables and tighten ratchet (`632b9a43d`, `f0a7c9099`, `48be0b08b`)
- **sql**: add optimizer `regex_cache.hpp`, `static_lookup.hpp` constexpr binary search, and strict `number_parse.hpp` (`9518524ba`, `1b4c5b92d`, `7593dbdaf`)
- **sql**: split `frontends_other.hpp` into embedded/timeseries/warehouse headers and move inline methods out of headers (`d009898ad`, `421c2da45`)

## 工程门禁与 CI / Quality & CI

- **ci,desktop**: guard missing `QStringList` in leaf headers and sort `SemanticGraphInspectorDialog` search hits (`2bef281a3`)
- **docs**: highlight zero telemetry and local-first privacy guarantee in README (`6fc034339`)
- **test**: cover autonomous metadata sync, idle session reaping, and 3-state navigation (`c20b7b1db`)
- **test**: add unit tests for `classifyEditorMetadataSnapshot` and `AiAgent` stale `SemanticGraph` dispatch (`0a95d93cd`)
- **ci**: guard `[=, this]` C++20 lambda captures, add `--unit-tests` smoke mode, and fix worker `SessionPoolKey` init (`4b67201c4`)
- **ci**: guard `QColor::get*F` `float*`/`qreal*` mismatch in `scripts/check-qt5-compat.py`
- **ci**: add release concurrency, persist macOS ccache, and skip duplicate ubuntu arm64 test builds (`3e3487a1e`)
- **ci**: validate `driver_packages.cpp` against `bundle-offline-drivers.py` in `check-crossplatform-hygiene.py` (`14d03488b`)
- **quality**: tighten file line-count, RPC monolith, and QueryPane ratchets (`2ec85ed3e`)
- **test**: add 4-layer connector verification pyramid, Vault redaction, and dump menu gating (`74b984ee1`)
- **docs**: add architecture evolution blueprint and ADRs 0006–0008 (`a79bc3461`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.66.0...v0.66.1

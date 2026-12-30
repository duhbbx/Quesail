# Quesail 0.66.0

> **Stable Release / 正式版** · Released `2026-12-30` · Based on `v0.65.0`

## 重点更新 / Highlights

- **230+ 连接类型与 13 大分类**：新增阿里云 Tair、Dragonfly、Garnet、SMB、WebDAV、SFTP、Prometheus/Loki/Jaeger、Kubernetes/Docker/OCI、Airflow/DolphinScheduler/Temporal、Supabase/Neon、Argo CD/APISIX/Kong、飞书多维表格/Notion/Airtable 等大批量连接器与专属工作台，配套官方矢量品牌图标；新增 HTTP 隧道 / 代理连通性测试与 SQLite SSH Worker 远程回退。
- **Git 脚本仓库与查询库**：右侧停靠 Git 版本控制侧边栏（支持本地无 Git 降级、SQL Diff、文件历史与编辑器 Gutter 标记）、SQL 脚本引用指令（`@file` / `\i` / `SOURCE`）、SQLite 索引的逻辑树形查询库与库/模式重绑；优化异步元数据扫描，切换零卡顿。
- **SQL Compiler v2 与 IDE 级编辑器**：落地 Egglog E-Graph、MLIR 风格渐进式 IR 升降级、RVSDG 过程式发射器、双向/细化类型分析、解析符号索引、DDL 迁移安全性证明与 60+ Lint 规则；新增 Vim 模式、多光标编辑、参数化 SQL 历史弹窗、外键悬浮穿透、彩虹括号配对与防抖动 DDL/高危语句边框（已修复亚像素裁切隐藏徽章）。
- **工作区安全与三大数据治理工作台**：新增主密码应用锁（支持系统/Touch ID 解锁、空闲/休眠/锁屏自动锁定、锁定期间暂停跨进程 MCP/AI 访问）；新增「参照完整 + 一致性脱敏」子集抽取、存储与冗余索引瘦身顾问、一键隐私合规残留扫描（同步接入 `quesail-cli` 与 MCP）。
- **OLAP / 国产库 / 网格编辑深化**：新增 ClickHouse/Doris/StarRocks 原生 ALTER 表设计器、GaussDB M 兼容模式、无主键表网格编辑、关系型分区表全链路管理、四级库/模式重命名、过期密码在线修改、全库/模式数据比对、列冻结/智能单元格解析/快速透视、数据集画像、交互式离线 HTML 数据字典导出与 MQ 深度排障。
- **极简扁平化 UI 与体验打磨**：全局切换 `0/2/3/4px` 扁平化圆角令牌、直角标签页与扁平分割面板，统一 `ContextSelect` 与 `Select` 下拉样式，精简导航栏快捷图标并保持搜索选项菜单展开，弱化括号与对齐参考线，重组顶部菜单栏，新增统一更新中心与银河麒麟 V10 SP1 / Linux glibc 2.31（arm64 & x64）构建。
- **集群运维、Vault 密钥与工程防护升级**：新增原生 HashiCorp Vault 客户端与动态数据库凭据租约、多数据库集群监控 / 漂移比对 / 广播执行、openGauss HA 路由与分区/WDR 支持、DBeaver 风格对象过滤器、Firebird 与跨库触发器管理、Access / H2 Legacy / SQLCipher 本地建库、服务器磁盘与内存占用分析、Db2 扩展与游标 LOAD 助手、冷启动提速，以及 ODR / Qt 5.15 / GCC 10 / 跨平台头文件与 `sentinel-red` 每日哨兵自动告警棘轮。

## 新功能 / Features

- **core**: add declarative NodeAction scope policy, sanitizer, and exhaustive driver menu invariants (`f9123d473`)
- **desktop**: add locate-in-navigation action to SQL editor hover card (`7c2f373d4`)
- **desktop**: open openGauss DBA toolkit, live monitor, and health report as workspace panes (`ef393079e`)
- **security**: add native HashiCorp Vault HTTP client, dynamic DB leases, and SSH/TLS secret reuse (`431df2743`)
- **desktop**: add cluster monitor, broadcast drift, seed probe, role bar and DBA dialog integration (`fac27b35a`)
- **cluster**: add multi-database cluster core, drift diff, seed probe, SSH telemetry and driver support (`8df61a949`)
- **triggers**: add Firebird and cross-DB structured trigger manager (`669b8dd66`)
- **sql**: add configurable auto table alias completion (`be4bb3d09`)
- **storage**: add database server disk and memory usage breakdown with proactive alerts (`693f77ccd`)
- **sql**: add Db2 register/frontend extensions and deep semantic lint rules (`76235822e`)
- **db2**: add cursor LOAD command helpers and translations (`ef5b6e750`)
- **desktop**: reorganize top menu bar into focused File, Connection, Table, Query, and Tools groups (`4c852b6bc`)
- **desktop**: promote DBA and cluster tools to dedicated context submenu and merge table SQL templates (`1fe72c7e8`)
- **desktop**: convert fulltext data search from dialog to workspace tab pane (`dd2d7e8c8`)
- **local-db**: add Access, H2 Legacy, and managed SQLCipher local database creation (`d2523856d`)
- **opengauss**: add HA routing controls, cluster monitor, SQL broadcast, and disk IOPS telemetry (`b8ee5c3e8`)
- **opengauss**: support cluster multi-host URLs, multi-db catalog, and direct pg_catalog table loading (`4c4a0d7dc`)
- **opengauss**: add native pg_partition DDL, metadata reader, and distribution key support (`8f7ab2b88`)
- **connectors**: add 5 batch-4 connectors and upgrade connector brand icons (`da764f0a6`)
- **catalog,desktop**: add DBeaver-style object filters with live preview and SQL pushdown (`ae30ce5dc`)

- **desktop**: unify ContextSelect dropdown popup style with Select (`db4f22c2b`)
- **desktop**: make nav header action buttons compact icon-only and keep search options menu open (`645f624a0`)
- **desktop**: adopt minimalist flat UI radius tokens, square tabs, and flat splitter panes (`3b9c62bbb`)
- **sql**: add parser symbol index, DDL migration safety prover, and SMT arithmetic solver (`f6b9ade39`)
- **connectors**: add 17 batch-3 connectors, 5 workbenches, and 17 vector brand icons (`251f610ac`)
- **core,desktop**: add HTTP tunnel and proxy connection tests (`4ba4ac17a`)
- **connectors**: add 18 batch-2 connectors, 7 workbenches, and 21 vector brand icons (`419daed45`)
- **sql,desktop,web,cli**: complete v16 Stages 1-4 hotpath, Wave 2 UI, live editor integration, and Pattern DSL/CLI/LSP governance (`34ff70764`)
- **desktop**: show query library as logical tree in script repo sidebar (`7d2ebd7b6`)
- **sql,desktop,web**: deliver v16 9-track SQL compiler/IDE engine, hot-path integration, and UI surfacing (`761b821c3`)
- **connectors**: add Dragonfly, Garnet, SMB and upgrade 5 connector workbenches (`a67064f56`)
- **desktop**: unify dirty-tab close prompts to three buttons and polish button themes (`e2c9a9954`)
- **core,desktop**: index query library in SQLite and support rebinding (`b84cc8376`)
- **desktop**: add query library tree view, adaptive layout, and non-blocking repo switch (`21c82e551`)
- **desktop**: improve script repo local mode, query library filtering, and tree polish (`1922805b7`)
- **sql,desktop**: support SQL script include directives and refine editor statement frame (`4250b2363`)
- **desktop**: move script repository to right dock and add expandable top-right utility toolbar (`51644f14b`)
- **editor,settings**: add editor behavior preferences and parameter/template enhancements (`56c6decb1`)
- **git,desktop**: add Git versioning sidebar, editor gutter, SQL diff view and file history (`eff95ec23`)
- **drivers,tair,editor**: add extended drivers, Aliyun Tair, object storage, local KV, modern/observability/Docker/API/RDP clients and editor bracket pairs (`47fa34bc5`)
- **web,worker**: add web workbench sync RPC, Go web-api handlers and web frontend enhancements (`aa8dabe15`)
- **security,desktop**: add master password app lock, system/biometric unlock, auto-lock and cross-process MCP/AI pause (`cbf64d6b9`)
- **governance,cli,mcp,data-edit**: add referential subset, storage waste advisor, PII scanner, CLI/MCP tools and no-PK grid editing (`b83237b31`)
- **olap,gaussdb,ssh,mq**: add OLAP ALTER designer, GaussDB M-mode, SQLite SSH fallback, MQ deep ops, Vim/ZMODEM and package manifest tests (`90ec4df4c`)
- **sql,desktop**: align CASE branches to CASE column and make WHEN indent and THEN break configurable (`9be7405a7`)
- **sql**: add MLIR-style progressive lowering and lifting in IR query conversion (`004eb2073`)
- **sql**: add procedural RVSDG engine, state audits, and 5-dialect structured emitter (`91c3f40d7`)
- **sql,desktop,cli**: add bidirectional/refinement type analysis and persistent DB/Git column lineage impact (`e3db77bca`)
- **sql,desktop,cli**: add Egglog lattice/DAG-CTE/64-color E-Graph and wire into optimizer, IR conversion, verifier, LSP, UI, and CLI (`a73b83785`)
- **sql,desktop**: complete P3-A..E SSOT dialects, zero-branch lexer, SmartSqlAdvisor, LSP-first editor, and compiler modularization (`fb6178877`)
- **dictionary**: add interactive offline HTML export with sidebar navigation and search (`1517ba261`)
- **sql,platform**: add Top-20 live tests, CI CLI/ER/PLSQL tools, and SQL P0-P2 upgrades (`f405f57c5`)
- **updater,desktop**: add unified Update Center with silent background downloads (`5fe05bd72`)
- **editor,metadata**: add rich SQL column hover tooltips with view tracing (`facdba11f`)
- **profile**: add generic dataset profiler, server exact stats, header mini-bars, and drift diff (`417d7fcb0`)
- **desktop,drivers**: add Elasticsearch index clear, visual mapping/settings config, and tree quick actions (`533d97489`)
- **core,desktop**: support online expired password change across database engines (`d4f3598ca`)
- **sql,desktop,web**: surface unused CTE/subquery columns with QSQL085 quick fix and fade-out (`4db1786f8`)
- **query,drivers**: capture and display server-side procedural output across all databases (`921ead409`)
- **namespace**: harden rename preflight, verification, diff plan, and workspace sync (`fe6519f5b`)
- **sql,desktop**: add 21 SQL lint hints (QSQL056-QSQL070, QSQL079-QSQL084) with quick fixes (`0f8ee1d2a`)
- **desktop,core,sql**: add batch TRUNCATE/DROP SQL, fix nav scope & Dameng STORAGE, and support Kyuubi HA JDBC URL & multi-dialect selection (`4853e5493`)
- **desktop**: show group (open/total) counts and add one-click single, group, and all connection close (`f2f947596`)
- **namespace**: add 4-tier relational database and schema rename (`3587674fd`)
- **editor**: add dialect-scoped SQL AutoReplace and upgraded Live Templates (`0b6a72248`)
- **tools**: add Schema payload codec, local SQL wire proxy, and local KV browser (`46f9aca45`)
- **desktop,core**: add parameterized SQL history dialog, FK hover peek, multi-cursor tools, and quick pivot (`68747328d`)
- **desktop,theme**: refine 4-theme tokens, modern tab/tree/grid styling, and snappy panel motion (`0eb9248b1`)
- **desktop**: upgrade compare/history SQL views and add report TOC with Word export (`9ddfe107d`)
- **desktop,core,cli**: add grid freeze/staging/smart decoders, split workspace, local history, live templates, full-text search, and CLI/core orchestration (`32e2b25e5`)
- **redis**: add clear database and clear all databases context menu actions with confirmation (`482279982`)
- **sql**: expand relational partitioning syntax across OceanBase, PG17, Oracle, SQL Server, and MariaDB (`0af6f9c59`)
- **sql**: expand Dameng DM8 partition, DDL, DML, and keyword syntax support (`f565cbb74`)
- **desktop**: scope copy connection info to database/schema and confirm password copy (`ea3c857fa`)
- **data-compare**: add full database and schema data comparison with FK-ordered sync (`7633fff96`)
- **schema-compare**: use editable database and schema dropdowns (`d0930e404`)
- **desktop**: add copy connection info submenu for URL, JDBC URL, host:port, and password (`923bcdddb`)
- **partition**: fix Dameng quoting and INTERVAL query, show inline meaning/comments, and upgrade SQL preview (`11ec898ad`)
- **packaging**: add Kylin V10 SP1 / Linux glibc 2.31 (arm64 & x64) builds (`48112414e`)
- **partition**: add end-to-end relational partitioned table support (`e4a506cec`)
- **desktop,core**: support SQL Server special-table dumps, filegroup action labels, FK scope capabilities, and inline-filter Select (`3d936dc02`)
- **ssh**: support inline temporary jump hops and fix Select clipping (`8ed324822`)
- **clone**: add Cassandra/ScyllaDB keyspace copy and multi-schema PostgreSQL database copy (`79f987fab`)
- **sql**: support PostgreSQL external C routines and full Cassandra CQL syntax (`14fff618a`)

## 问题修复 / Bug Fixes

- **core,drivers,desktop,cmake,sql,tests**: fix Qt 5.15, glibc 2.31, non-JDBC, and std-header build issues (`207e9891b`)
- **drivers**: extract mapDirectMutationReply to avoid GCC 10 Qt5 ICE (`d439d78fe`)
- **sql,core,desktop,ci**: fix ODR crash, >> token index split, rainbow rehighlight revision bump, and test regressions (`f6335377d`)
- **core,desktop**: filter system schemas in dependency graph, scope full graph to focus, and fix zoom-out icon (`1fb8b8fea`)
- **desktop**: assign key icon to Consul/Nacos actions and add navigation dispatch tests (`dc7636279`)
- **sql**: harden LSP/advisor exception handling and strict numeric parsing in plan_compare (`7768c9ee8`)
- **desktop**: avoid readOnly DDL sessions on JDBC drivers and clarify index tablespace menu (`055dd9dfd`)
- **cn_pg,opengauss**: avoid 2-arg current_setting on PG 9.2 engines and fix monitor/health/ACL compatibility (`2921ed1f1`, `3fc0160ae`)
- **gbase8s,duckdb,iotdb**: bind temporal columns via JdbcTypedParameter, harden transaction statements, and harden SQL export (`9da74d32f`, `0cef828c1`, `8b86edd20`)
- **desktop**: unify connection-level NewSchema menu and preserve multi-host cluster JDBC URL options (`26d785132`, `fc5a0da47`)
- **qt5,packaging**: fix QSslSocket::sslErrors overload, QVector<QVariant> rows, QStringList assigns, QScreen include, and Windows DLL allowlists (`c39ac5295`, `0e70828a0`, `a2a2d8b90`, `47615bc99`, `c57464ed4`, `812096769`, `31c73f2f2`)

- **desktop**: prevent subpixel frame snap from hiding statement risk badge (`b750619ff`)
- **desktop**: highlight matched brackets cleanly, fix adjacent rainbow brackets, and soften guides (`4db5f7e75`)
- **desktop**: stabilize SQL statement frame width across scrolling (`c8667250c`)
- **desktop**: hide multi-line placeholder text during IME preedit (`2b8f187ea`)
- **desktop**: remove update safety banner and global toolbar divider (`c42e03650`)
- **desktop,i18n**: keep native UI language autonyms untranslated (`07f39ebbb`)
- **desktop**: polish tab picker, toolbar dropdown, git gutter, and repo switch smoothness (`1c44c594d`)
- **desktop,git**: prevent script repo rescan loop, fix Pull/Push/folder icons, and tighten utility bar icon spacing (`e11cd0a98`)
- **desktop**: tighten top utility bar, align AI sidebar with tabs, and polish changelog rendering (`2f4161c3e`)
- **sql,desktop**: preserve :new bind spacing, improve trigger completion recovery, and tighten statement frame radius (`b1df7ab56`)
- **editor**: default statement frame to content-tight compact rect with uniform thin border (`a100fd5ab`)
- **sql**: fix nested CASE, subquery paren, and CTE boolean formatting in CST formatter (`374dc78fe`)
- **dameng,jdbc**: collect Dameng DM8 getPrintMsg and DBMS_OUTPUT block fallbacks (`ae458908c`)
- **sql**: align CASE branches in triggers and UPDATE assignments across formatter presets (`5c06049cc`)
- **gaussdb,jdbc,sql**: auto-resolve multi-variant GaussDB/openGauss JDBC drivers and support M compatibility mode (`718b4f3b3`)
- **rename,core**: fix rename dialog layout, error display, and unify QueryLimits bounds (`15fe0b86b`)
- **updater,desktop**: fix SHA-256 hex digest encoding, changelog fetch errors, and Update Center theme UI (`a99db71f3`)
- **ci,desktop**: fix Linux glibc231 apt quoting and Qt 5.15/GCC build errors (`20a1f03dc`)
- **postgres**: exclude implicit table row types from type catalog (`9d6af7ac4`)
- **desktop,core**: scope PG partitioned SQL generation, refresh nav partitions, mute column detail, and fix UpdateDialog clipping (`07bda8ad5`)
- **ddl**: emit COMMENT ON TABLE/COLUMN across Oscar and relational engines (`14741e59c`)
- **desktop**: harden scrollbar track repaint and selected toolbar hover styling (`001a60377`)
- **desktop**: restore tree expand chevrons on hovered and selected rows (`20ec706aa`)
- **ai-assistant**: bound ContextSelect popup width and keep open height stable (`9b84e85bd`)
- **ci,partition,desktop**: use Debian 11 archive mirror for glibc231 builds and fix partition test regressions (`c1c949103`)
- **packaging**: bundle Qt offscreen platform plugin in macOS app for startup smoke checks (`e24f4a33c`)
- **sql**: avoid treating SQL Server PARTITION FUNCTION DDL as compound routine (`f8d178971`)
- **core**: allow single-object folder batch SQL generation (`ed5da4b2a`)
- **desktop**: vertically align inline SSH/SSL test result labels and apply QSS result tones (`b828649cd`)
- **partition**: place SQL preview tab last, add semantic icons, and validate partition bounds (`385b144e6`)
- **dump**: allow standard PostgreSQL export and filter system catalog targets (`31a1a8106`)

## 性能优化 / Performance

- **desktop,core,packaging**: optimize cold startup with lazy ScriptRepoDock, externalized UI fonts, preloaded settings, and LocalStore cache (`0364af0aa`, `b705ec83f`, `640a79780`)

- **desktop,git**: eliminate script repo switch stutter with async metadata, lazy tree, and split pools (`51ef587e1`)
- **git,desktop**: make script repo switching tree-first with deferred Git and line counts (`fdacbabc3`)
- **query**: defer result source resolution asynchronously with session cache and preview flush (`d6641defc`)
- **batch**: prefetch catalog metadata in batches across engines and workflows (`20bf38331`)

## 其他改进 / Improvements

- **ci**: add ODR, cross-platform, Qt 5.15 / GCC 10 ICE, JDBC guard ratchets, qt5-docker smoke runner, and `sentinel-red` daily issue automation (`3100a0911`, `5d8b01a3d`, `4e07ff583`)
- **sql,test**: split oversized compiler units, narrow umbrella includes, unify reserved keyword table, and expand multi-layer coverage tests (`7930ec56b`, `7a31c73ef`, `872b9547f`, `6ce228aab`)

- update README and README.zh-CN for 230+ connectors and desktop capabilities (`32a84934d`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.65.0...v0.66.0

# Quesail 0.66.0

> **Stable Release / 正式版** · Released `2026-12-28` · Based on `v0.65.0`

## 重点更新 / Highlights

- **日常网格与数据浏览飞跃**：新增普通网格列冻结、状态栏数值汇总、多结果集固定与对比、TablePlus 式变更 SQL 审核栏、单元格智能解析（时间戳 / JWT / Base64 / GeoJSON 矢量预览）、结果集一键透视聚合与图表联动，以及 `DataPane` / `QueryPane` 通用的外键悬浮穿透卡片（`Cmd/Ctrl+Click` 与 15s LRU 缓存）。
- **SQL 编辑器与 IDE 质变**：新增跨方言参数化 SQL 执行弹窗（`:id` / `{{date}}` / `${tenant}` 智能类型推断、非敏感参数历史记忆与实时 SQL 预览）、多光标全套补全（`Alt+Click`、`Cmd/Ctrl+Shift+L`、纵向加光标、引号括号批量包裹与光标计数提示）、工作区任意分屏与拆窗、Local History 时光机、Live Templates / Postfix 补全与全库数据全文检索。
- **4 主题视觉精致度与轻快手感升级**：精调 `light` / `dark`（中性炭黑）/ `light-green` / `light-yellow` 四套主题 Token 与发丝线边框，升级现代底部指示标签栏与连接树呼吸感，引入 `115ms OutQuint` 平滑抽屉与折叠条动效。
- **分区表、全库比对与国产/多引擎深化**：全面扩展达梦 DM8、OceanBase、PG17、Oracle、SQL Server、MariaDB 分区语法与可视化管理；新增全库/模式级数据比对与外键顺序同步、比对报告目录与 Word 导出、数据库/模式级复制连接 URL、Redis 清空库、Cassandra/PG 克隆与 SSH 内联临时跳板。
- **轻装分发、CLI 编排与跨平台交付**：新增 Core 轻装包与独立 `quesail-cli`、自动化任务链编排与 GitHub Actions YAML 导出、Homebrew/Scoop/Winget 清单自动同步，以及银河麒麟 V10 SP1 / Linux glibc 2.31（arm64 & x64）构建与启动冒烟校验。

## 新功能 / Features

- **desktop,core**: add parameterized SQL history dialog, FK hover peek, multi-cursor tools, and quick pivot (`68747328`)
- **desktop,theme**: refine 4-theme tokens, modern tab/tree/grid styling, and snappy panel motion (`0eb9248b`)
- **desktop**: upgrade compare/history SQL views and add report TOC with Word export (`9ddfe107`)
- **desktop,core,cli**: add grid freeze/staging/smart decoders, split workspace, local history, live templates, full-text search, and CLI/core orchestration (`32e2b25e`)
- **redis**: add clear database and clear all databases context menu actions with confirmation (`48227998`)
- **sql**: expand relational partitioning syntax across OceanBase, PG17, Oracle, SQL Server, and MariaDB (`0af6f9c5`)
- **sql**: expand Dameng DM8 partition, DDL, DML, and keyword syntax support (`f565cbb7`)
- **desktop**: scope copy connection info to database/schema and confirm password copy (`ea3c857f`)
- **data-compare**: add full database and schema data comparison with FK-ordered sync (`7633fff9`)
- **schema-compare**: use editable database and schema dropdowns (`d0930e40`)
- **desktop**: add copy connection info submenu for URL, JDBC URL, host:port, and password (`923bcddd`)
- **partition**: fix Dameng quoting and INTERVAL query, show inline meaning/comments, and upgrade SQL preview (`11ec898a`)
- **packaging**: add Kylin V10 SP1 / Linux glibc 2.31 (arm64 & x64) builds (`48112414`)
- **partition**: add end-to-end relational partitioned table support (`e4a506ce`)
- **desktop,core**: support SQL Server special-table dumps, filegroup action labels, FK scope capabilities, and inline-filter Select (`3d936dc0`)
- **ssh**: support inline temporary jump hops and fix Select clipping (`8ed32482`)
- **clone**: add Cassandra/ScyllaDB keyspace copy and multi-schema PostgreSQL database copy (`79f987fa`)
- **sql**: support PostgreSQL external C routines and full Cassandra CQL syntax (`14fff618`)

## 问题修复 / Bug Fixes

- **ai-assistant**: bound ContextSelect popup width and keep open height stable (`9b84e85b`)
- **ci,partition,desktop**: use Debian 11 archive mirror for glibc231 builds and fix partition test regressions (`c1c94910`)
- **packaging**: bundle Qt offscreen platform plugin in macOS app for startup smoke checks (`e24f4a33`)
- **sql**: avoid treating SQL Server PARTITION FUNCTION DDL as compound routine (`f8d17897`)
- **core**: allow single-object folder batch SQL generation (`ed5da4b2`)
- **desktop**: vertically align inline SSH/SSL test result labels and apply QSS result tones (`b828649c`)
- **partition**: place SQL preview tab last, add semantic icons, and validate partition bounds (`385b144e`)
- **dump**: allow standard PostgreSQL export and filter system catalog targets (`31a1a810`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.65.0...v0.66.0

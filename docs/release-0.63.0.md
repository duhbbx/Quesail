# Quesail 0.63.0

> **Stable Release / 正式版** · Released `2026-12-22` · Based on `v0.62.0`

## 重点更新 / Highlights

- **SQL 编译器 Waves 1–49 与递归 CST 格式化引擎**: 全面扩展 MySQL、MariaDB、达梦、SQL Server、PostgreSQL、Oracle 等 12 方言原生语法覆盖与纯 AST 适配；上线递归 CST 格式化引擎、畸形 SQL 容错布局、语义陷阱 Lint/QuickFix、过程体空行配置与 `ScriptContext` 未解析关系追踪（`df7c5fd21`, `7db16702f`, `f9ce7c67b`, `fc8f7d989`, `e9dd82354`）。
- **异构迁移引擎深度增强**: 支持元数据驱动的过程化代码降级（控制流/游标/SQL-PSM）、目标方言语法二次校验、无原生 Sequence 目标库的序列转表模拟、`CONNECT BY` 视图改写、大小写不敏感外键消歧及 PL/SQL Package 拆解（`b0705e18a`, `a34e4b1d9`, `61b13be5a`, `b62e644a0`）。
- **桌面端工作台与运维能力升级**: 新增关系型 Server Dashboard（含达梦 8 与低权限 SQL Server 适配）、后台任务 SQLite 持久化与悬浮气泡、批量对象重命名（含冲突/循环处理）、表子对象批量操作、高级结果导出弹窗、多语句遇错继续开关、主题化连接重命名弹窗、惰性恢复标签页及 MySQL 事件编辑器优化（`df4137b90`, `682aaab76`, `6bbe9b09a`, `66987740d`, `82bf35b33`, `027ef2205`, `6c57cc58a`）。
- **Web 工作台 P0/P1/P2 全栈能力对齐**: 打通全局与单 Tab 遇错继续、SQL 重构预览与应用、支持二进制 `.xlsx`（表头注释/Sheet 名）的高级结果导出弹窗、异构迁移序列转表模拟、声明式改写规则 DSL 与动态方言清单工作台、表子对象批量 DDL/删除，以及问题面板多选全复制、Outline 折叠控制、Hover 表格对齐与新建空白查询（`8bd3d1f91`, `7292a3d67`, `bf82a8fc4`）。
- **Release Tag 自动同步推送 Docker Hub**: 更新 `publish-docker.yml`，推送正式 Release Tag 时自动并行构建并发布 `linux/amd64` + `linux/arm64` 双架构镜像至 GHCR 与 Docker Hub（`72e22dd61`）。

## 新功能 / Features

- **desktop**: replace connection rename prompt with themed RenameConnectionDialog (`027ef2205`)
- **core,desktop**: add relational Server Dashboard workspace tab and desktop widget tests (`df4137b90`)
- **core,desktop**: add batch object rename with conflict/cycle handling and free table rename (`6bbe9b09a`)
- **desktop**: improve MySQL event editor comment UI, SQL copy/format, and initial focus (`f2d84d05f`)
- **core,desktop**: persist background tasks in SQLite with hover popup and long-running task tracking (`682aaab76`)
- **web**: sync P2 editor UX (problems multi-copy, outline fold controls, hover table alignment, blank new query) (`bf82a8fc4`)
- **worker,web,sql**: sync P1 capabilities (Rewrite DSL, Dialect Manifest, table-child batch DDL/drop) (`7292a3d67`)
- **worker,web**: sync P0 capabilities (continue-on-error, SQL refactor UI, advanced XLSX export, sequence emulation) (`8bd3d1f91`)
- **sql**: add Waves 48-49 native syntax coverage across MySQL, MariaDB, Dameng, SQL Server, PostgreSQL, and Oracle (`df7c5fd21`)
- **sql**: add Waves 44-47 native syntax coverage across MySQL, MariaDB, Dameng, SQL Server, PostgreSQL, and Oracle (`7db16702f`)
- **core,desktop**: add table-child batch operations, result export dialog, search highlights refactor, and i18n updates (`66987740d`)
- **sql**: add Wave 43 native syntax coverage for MySQL, MariaDB, Dameng, SQL Server, PostgreSQL, and Oracle (`99879a5cb`)
- **sql**: slim BasicDdl/routines/tests, format view queries on new line, suggest terminators, and allow MySQL Offset identifier (`357fa8525`)
- **sql,desktop**: add Wave 42 dialect coverage and MySQL procedure temp-table jump/hover (`13c019185`)
- **core,desktop**: upgrade system metadata cache, harden EXPLAIN viewer, and polish desktop editor UX (`f6c39c0b8`)
- **sql**: add Waves 38-41 native syntax coverage for MariaDB, MySQL, SQL Server, Dameng, and PostgreSQL (`41ec0aeda`)
- **core,desktop**: add global and per-pane continue-on-error option for SQL execution (`82bf35b33`)
- **desktop**: start new queries blank and auto-open scoped query after creating namespace (`f36b5a4c2`)
- **sql**: add Wave 36-37 multi-dialect syntax/semantic adaptation and ScriptContext unparsed relation tracking (`e9dd82354`)
- **migration**: disambiguate case-insensitive FKs, rewrite CONNECT BY views, and harden SQL-PSM lowering (`b0705e18a`)
- **sql**: add Wave 35 dialect adaptation and complete MySQL SHOW grammar (`55cdab62b`)
- **migration**: add sequence-table emulation, control-flow/cursor lowering, and package decomposition (`a34e4b1d9`)
- **sql**: add Wave 30-34 multi-dialect pure-AST syntax and semantic adaptation (`cb6c0fb97`)
- **migration**: add metadata-driven semantic procedural lowering and target grammar validation (`61b13be5a`)
- **sql**: add Wave 23-29 multi-dialect pure-AST syntax adaptation (`0aa35e880`)
- **migration**: add M+N dialect capabilities and polish DataTransferPane workflow (`b62e644a0`)
- **sql**: add Wave 20-22 multi-dialect pure-AST syntax adaptation (`c7dc06f57`)
- **sql**: add Wave 16-19 multi-dialect pure-AST syntax adaptation (`d6cdcf12e`)
- **desktop,sql**: move OLAP table designer to nav tabs, add outline fold buttons, and fix hover table alignment & UTF-8 outline (`fd61be9ca`)
- **sql**: add Wave 15 multi-dialect pure-AST syntax adaptation (`372b568aa`)
- **sql**: replace OpaqueDialectCommand with typed dialect ASTs and add Wave 13-14 syntax adaptation (`5fe5bc229`)
- **editor,core**: enhance object hover table preview, CST breadcrumb highlight, and Dameng IDENTITY copy (`8ac9004f6`)
- **core,desktop**: show detailed blocker reasons when catalog table copy fails (`829b7e35d`)
- **desktop**: show database icon before connection name in tab hover card (`228375f2e`)
- **desktop**: unify table definition viewer into read-only DDL tab (`7ddce5a5c`)
- **sql**: fix Oracle INSERT WHEN SIGSEGV and adapt sql-lab waves 8-9 across 12 dialects (`7c9fca850`)
- **sql**: adapt parser grammar for sql-lab waves 1-7 across 12 dialects (`d2f60be0e`)
- **sql,desktop,web**: recursive CST formatter engine, semantic trap lints/fixes, monolith splits, and cross-end sync (`f9ce7c67b`)
- **desktop**: support copy-all and multi-select copy in SQL problems pane (`bf6efa37a`)
- **sql**: add routine blank-line option and fix formatting, lint spans, Early Cutoff remap, and Oracle RAISE (`6c28e03d3`)
- **sql,desktop**: expand formatter styles, resilient malformed SQL layout, .editorconfig & editor quick actions (`fc8f7d989`)

## 问题修复 / Bug Fixes

- **core,desktop**: adapt Dameng 8 and low-privilege SQL Server dashboard, fix chart Y-axis clipping, add gauge icon, and dock task button bottom-right (`f6d733f2f`)
- **desktop**: add preference tooltips, apply feedback, and prevent SQL format toolbar elision (`5558faefb`)
- **desktop**: track script context in broken-script diagnostics, center cursor jumps, and polish code/message views (`b722ca510`)
- **sql**: preserve @-joined tokens in CST formatter (`421fd11ed`)
- **desktop,release**: support dev/prerelease update checks, safe collapsible release notes, and themed status bar with Tasks menu (`46e376b86`)
- **migration,core**: generalize system-generated constraints, scoped target sessions, body reference rewriting, and case-collision identity (`0417b1435`)
- **core,desktop**: stop scraping trigger script comments, preserve leading comments before CREATE, and fix migration stepper contrast (`0107cd4ec`)
- **sql,desktop,ci**: fix MinGW Win7 filesystem build, CST formatter bugs, diagnostic isolation, and arch graph (`5d98c424c`)
- **ci**: always run builds on tag refs and trigger quality/codeql on release tags, PRs, and weekly schedule (`6664a4359`)
- **sql,desktop**: isolate malformed SQL formatting/diagnostics and improve Dameng/Navicat layout (`f51c2ef1c`)
- **sql**: prioritize PL/SQL layout engine before best-effort recovery and polish Dameng/Oracle formatting (`9e872d4f5`)

## 性能优化 / Performance

- **desktop**: eliminate settings/MCP/dialog UI stutters and lazy-restore inactive workspace tabs (`6c57cc58a`)

## 其他改进 / Improvements

- **i18n**: update translations for background tasks, preferences, event editor, batch rename, and server dashboard (`3e346ceb7`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.62.0...v0.63.0

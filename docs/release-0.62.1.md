# Quesail 0.62.1

> **Hotfix / 紧急修复版** · Released `2026-12-20` · Based on `v0.62.0`

## 重点更新 / Highlights

- **纯递归 CST → Doc SQL 格式化引擎与灵活风格配置**: 引入纯递归 CST 到 Wadler-Lindig `Doc` 布局引擎与多档格式化预设，默认语句间保留 1 个空行并支持配置过程体最大空行数、`.editorconfig`、`Alt+Shift+F` 格式化当前语句及保存时自动格式化，相关选项已同步至 C ABI、CLI、Go Web API 与 Web 工作台（`1bec9dfc2`, `8008f41d6`, `5a5886504`）。
- **达梦 / Oracle 过程体与异常 SQL 韧性格式化与诊断隔离**: 优先使用过程体布局引擎，隔离单条病态 SQL 使之不再阻塞整篇文档的格式化与诊断；修复 `RAISE` 定位、嵌套 `CASE`、`INSERT` 多行值及 `TYPE ... INDEX BY` 排版与问题位置映射（`5ddf6a781`, `5a5886504`, `4aab08177`）。
- **语义陷阱静态检查与一键修复（`QSQL050`–`QSQL053`）**: 新增 `LEFT JOIN` 右表过滤退化、`WHERE` 非法聚合函数、`CROSS JOIN` 误用 `ON` 及全角标点混入检测与对应 Quick-Fix 自动修复，并补齐 8 种语言国际化词条（`1bec9dfc2`）。
- **SQL 问题面板体验升级与工程质量加固**: 问题面板支持多选与全部复制，完成编辑器 / 格式化 / 查询面板等核心大文件模块化拆分，并新增 80 用例格式化黄金语料回归测试集（`98aaa8488`, `1bec9dfc2`）。

## 新功能 / Features

- **sql,desktop,web**: recursive CST formatter engine, semantic trap lints/fixes, monolith splits, and cross-end sync (`1bec9dfc2`)
- **desktop**: support copy-all and multi-select copy in SQL problems pane (`98aaa8488`)
- **sql**: add routine blank-line option and fix formatting, lint spans, Early Cutoff remap, and Oracle RAISE (`5a5886504`)
- **sql,desktop**: expand formatter styles, resilient malformed SQL layout, .editorconfig & editor quick actions (`8008f41d6`)

## 问题修复 / Bug Fixes

- **sql,desktop**: isolate malformed SQL formatting/diagnostics and improve Dameng/Navicat layout (`4aab08177`)
- **sql**: prioritize PL/SQL layout engine before best-effort recovery and polish Dameng/Oracle formatting (`5ddf6a781`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.62.0...v0.62.1

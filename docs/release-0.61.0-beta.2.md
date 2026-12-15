# Quesail 0.61.0-beta.2

> **Beta Preview / 每周预览版** · Released `2026-12-15` · Based on `v0.61.0-beta.1`

## 重点更新 / Highlights

- **OSS 开源全驱动离线包与 Full-OSS 免安装版（JRE 保持独立按需下载）**: 发布页面自动随附跨平台 `Quesail-0.61.0-Drivers-Offline-OSS.tar.gz`、Windows 10/11 `Win11-x64-Full-OSS-Portable.zip` 与通用 Linux `Linux-x86_64-Full-OSS-Portable.tar.gz`；各包均**不内置 JRE**，JRE 与驱动一样通过独立 `JRE-<platform>.tar.gz` 在「工具 → 驱动与运行时」按需下载或使用系统 Java 17+。内网用户亦可通过 `scripts/bundle-offline-drivers.py`（支持 `--include-proprietary` 与 `--mirror`）一键拉齐全部 16 个受管 JDBC 驱动（`50e4c6d37`）。
- **Elasticsearch 全功能工作台与 DSL/REST 智能补全**: 新增文档 CRUD、别名管理、索引模板、REST 控制台、上下文感知 DSL/REST 代码补全及 JSON 诊断（`4a3222a95`, `5a1a6d524`, `77ba647a2`）。
- **多引擎测试数据生成器**: 新增主工具栏入口、面向多数据库与文档型引擎的结构化测试数据规则生成及 ES 列表右键菜单（`089880a75`）。
- **Windows 7 / 8（Qt 5.15）兼容修复**: 修复 `document_data_generation` 在 Qt 5.15 / C++17 下 `QString` 赋空列表重载二义性，确保全量 14 平台稳定构建（`de8d69e23`）。

## 新功能 / Features

- **generator**: add multi-engine data generator toolbar entry and ES list context menus (`089880a75`)
- **es**: add context-aware Elasticsearch DSL/REST code completion and JSON diagnostics (`5a1a6d524`)
- **es**: add comprehensive Elasticsearch workbench, document CRUD, aliases, templates, and REST console (`4a3222a95`)
- **release**: add OSS offline driver pack, Full-OSS Portable assembly, and offline driver script (`50e4c6d37`)

## 问题修复 / Bug Fixes

- **core**: clear QString parameter explicitly for Qt 5.15 compatibility (`de8d69e23`)
- **es**: open search workbench when activating httpServiceInfo and search nodes (`77ba647a2`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.61.0-beta.1...v0.61.0-beta.2

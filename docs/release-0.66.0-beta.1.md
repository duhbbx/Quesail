# Quesail 0.66.0-beta.1

> **Beta Preview / 每周预览版** · Released `2026-12-28` · Based on `v0.65.0`

## 重点更新 / Highlights

- **关系型分区表全链路支持**：新增导航树分区/子分区节点与含义展示、表设计分区编辑与边界冲突校验、分区运维管理（含 SQL 高亮/格式化/复制）、达梦 DM8 引号与 `INTERVAL` 查询兼容、MySQL/PostgreSQL 分区注释，以及转储、克隆、迁移、结构对比、ER 图、数据字典与数据生成适配。
- **国产化打包**：新增麒麟 Kylin V10 SP1 / Linux glibc 2.31（arm64 & x64）构建与打包支持。
- **库拷贝与方言增强**：支持 Cassandra/ScyllaDB Keyspace 拷贝、PostgreSQL 多 Schema 拷贝，补全 CQL 语法与 PostgreSQL 外部 C 例程支持。
- **SSH 与工具增强**：支持 SSH 临时跳板机（inline jump hops），增强 SQL Server 特殊表转储、文件组动作文案与外键作用域能力，优化 SSH/SSL 内联测试结果对齐与配色。
- **问题修复**：修复 PostgreSQL 标准转储、系统目录过滤以及单对象表目录批量生成/导出 SQL 报错问题。

## 新功能 / Features

- **partition**: fix Dameng quoting and INTERVAL query, show inline meaning/comments, and upgrade SQL preview (`11ec898a`)
- **packaging**: add Kylin V10 SP1 / Linux glibc 2.31 (arm64 & x64) builds (`48112414`)
- **partition**: add end-to-end relational partitioned table support (`e4a506ce`)
- **desktop,core**: support SQL Server special-table dumps, filegroup action labels, FK scope capabilities, and inline-filter Select (`3d936dc0`)
- **ssh**: support inline temporary jump hops and fix Select clipping (`8ed32482`)
- **clone**: add Cassandra/ScyllaDB keyspace copy and multi-schema PostgreSQL database copy (`79f987fa`)
- **sql**: support PostgreSQL external C routines and full Cassandra CQL syntax (`14fff618`)

## 问题修复 / Bug Fixes

- **core**: allow single-object folder batch SQL generation (`ed5da4b2`)
- **desktop**: vertically align inline SSH/SSL test result labels and apply QSS result tones (`b828649c`)
- **partition**: place SQL preview tab last, add semantic icons, and validate partition bounds (`385b144e`)
- **dump**: allow standard PostgreSQL export and filter system catalog targets (`31a1a810`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.65.0...v0.66.0-beta.1

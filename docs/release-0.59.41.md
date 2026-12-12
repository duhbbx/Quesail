# Quesail 0.59.41

Enhances heterogeneous database migration with identifier case-folding controls, cross-schema DDL rewriting, live per-object execution tracking, and a unified all-objects result overview:

- **Identifier Case Policies & Case-Collision Pre-Check**: Adds configurable `IdentifierCasePolicy` (`TargetDefault`, `Preserve`, `LowerCase`, `UpperCase`) and case-sensitive matching controls across planning, DDL generation, and execution, along with a 10th pre-check (`case_collision`) that flags case-folding name collisions before migration starts.
- **Cross-Schema / Database Reference Rewriting**: Rewrites source schema and database qualifiers (including backticked, double-quoted, bracketed, unquoted, and `REFERENCES` clauses, or stripping source qualifiers for SQLite `main`) across dialects while preserving string literals and SQL comments.
- **Live All-Object Progress Monitor**: Emits per-object `MigrationProgressUpdate` events (`running`, `success`, `warning`, `failed`, `skipped`) across all migrated objects and surfaces a live all-objects status table (`transferLiveObjectTable`) on Tab 0 of the execution bottom tabs (`transferExecBottomTabs`).
- **Default All-Objects Result Overview Tab**: Moves the all-objects processing summary (`全部对象处理情况` / `transferReportTable`) to Tab 0 of the result view (`transferResultSubTabs`) alongside the pending error queue and post-migration verification tabs.

### SQL dialects

- PostgreSQL supports `CLUSTER` for a relation or all previously clustered relations. The IR retains the selected index and verbosity, and script analysis checks transaction restrictions.
- SQL Server preserves constraint enforcement and existing-row validation independently for `CHECK CONSTRAINT`, `NOCHECK CONSTRAINT`, and explicit validation on `ALTER TABLE … ADD`.
- Oracle and Dameng DM8 support named constraint enablement and disablement, including their different placement of the validation option.
- MySQL supports `ALTER TABLE … ENABLE KEYS` and `DISABLE KEYS` for MyISAM index maintenance.

## 简体中文

进一步完善异构数据库迁移工作台的标识符大小写策略、跨 Schema 引用改写、全对象实时进度监控与结果总览体验：

- **标识符大小写策略与大小写冲突预检**：新增可配置的 `IdentifierCasePolicy`（目标库默认、保持原样、全小写、全大写）与大小写敏感匹配选项，并扩展第 10 项迁前预检（`case_collision`），在迁移前提前识别大小写折叠导致的命名冲突。
- **跨 Schema / 数据库引用自动改写**：在目标 DDL 与拆分外键语句中自动将源 Schema/库前缀（兼容反引号、双引号、方括号、无引号及 `REFERENCES` 引用，或面向 SQLite `main` 剥离源前缀）改写为目标库/Schema，同时完整保留单引号字符串字面量与 SQL 注释。
- **实时全对象迁移进度视图**：执行阶段针对全部对象持续推送包含中间 `running` 与最终状态的 `MigrationProgressUpdate` 更新，并在执行监控页底部标签页（`transferExecBottomTabs`）第 0 页展示实时全对象状态表（`transferLiveObjectTable`）。
- **默认展示全部对象处理结果总览**：将“全部对象处理情况”（`transferReportTable`）置为迁移结果区（`transferResultSubTabs`）默认第 0 个标签页，与待处理错误队列及迁移后核验协同呈现完整迁移结果。

### SQL 方言

- PostgreSQL 支持单表及数据库级 `CLUSTER`，IR 保留索引和详细输出选项，脚本分析检查事务限制。
- SQL Server 的约束状态和历史数据校验分别进入 IR，并支持在 `ALTER TABLE … ADD` 时显式选择是否校验。
- Oracle 和达梦 DM8 支持按名称启用或禁用约束，并保留各自的校验选项位置。
- MySQL 支持 MyISAM 的 `ENABLE KEYS` 和 `DISABLE KEYS` 语法。

# Quesail 0.59.42

- PostgreSQL supports setting or clearing the clustering index with `ALTER TABLE` and guarded constraint drops. Completion offers indexes from the selected table.
- SQL Server supports dropping multiple constraints and columns in one statement with independent `IF EXISTS` guards on SQL Server 2016 and later. Script analysis updates the remaining column bindings.
- Oracle supports dropping primary and unique keys, including unique keys specified by column list. Oracle and Dameng DM8 retain the applicable constraint cascade and index disposition clauses in the IR.
- MySQL preserves named `DROP FOREIGN KEY` actions in the AST and IR, including when combined with other alterations.

## 简体中文

- PostgreSQL 支持通过 `ALTER TABLE` 设置或清除聚簇索引，补全限定在当前表的索引，也支持条件删除约束。
- SQL Server 支持在同一条语句中删除多个约束和列。SQL Server 2016 起每项可独立指定 `IF EXISTS`，脚本分析会更新剩余字段的绑定。
- Oracle 支持删除主键和按字段列表删除唯一约束。Oracle 和达梦 DM8 的级联与索引处置子句保留在 IR 中。
- MySQL 的 AST 和 IR 保留具名外键删除操作，支持与其他表修改合用。

# Quesail 0.59.50

- PostgreSQL supports `CREATE TABLE ... INHERITS` with multiple parents. The outline and IR retain each parent and its source range.
- Script analysis merges inherited columns in PostgreSQL order and checks known type conflicts, duplicate parents, and dependencies that prevent a restricted drop.
- Completion suggests parent tables and inherited columns. Parent column changes invalidate stale descendant metadata, and rolling back restores the earlier shape.

## 简体中文

- PostgreSQL 支持 `CREATE TABLE ... INHERITS` 多表继承。SQL 导航与 IR 保留父表和对应的源码范围。
- 脚本分析按 PostgreSQL 的顺序合并继承列，并检查已知的类型冲突、重复父表和阻止 `DROP RESTRICT` 的依赖。
- 补全可提示父表和继承列。父表的列变更会使子表的旧元数据失效，事务回滚后恢复原结构。

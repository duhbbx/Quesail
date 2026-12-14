# Quesail 0.59.80

## 跨库迁移外键约束与二级索引强制延后执行

- **第 2 阶段表 DDL 去耦合**：表对象的 `convertedDdl`、重命名回退渲染、Page 3 目标 DDL 预览及 Page 5 异常对象修复面板统一仅输出第 2 阶段基础表结构与主键（`composeStage2TableDdl` / `displayTargetDdlForObject`），不再将内联 `FOREIGN KEY` 或二级 `CREATE INDEX` 混入建表脚本。
- **第 4 阶段（S6）强制在全量数据导入后独立执行**：修复先前在表 DDL 经人工编辑/AI 修复（`manuallyEdited`）或关闭拆分开关时第 2 阶段抢先建外键/索引、第 4 阶段误跳过子对象的问题；改为仅当人工编辑的表 DDL 本身显式内嵌同名索引/约束/外键（`manualTableDdlContainsSubObject`）时才按已合并处理，避免破坏循环外键依赖并提升大表批量写入吞吐。
- **回归测试**：在 `tests/migration_v2_test.cpp`（`quesail-migration-v2-tests`）新增 `tableDdlExcludesForeignKeysAndSecondaryIndexesUntilAfterDataLoad` 用例，覆盖跨库 DDL 拆分、人工改表 DDL 后二级索引延后至数据迁移后创建、以及手工合并重复建索引保护。

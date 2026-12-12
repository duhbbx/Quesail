# Quesail 0.59.44

- Migration converts sequences, types, procedure signatures, triggers, views, and column defaults through intermediate representations. The target renderer owns dialect-specific DDL.
- SQL Server to Dameng migrations preserve UTC defaults and statement-level triggers. Nested table types submit the element type and the collection type as separate statements.
- Saved automatic DDL is regenerated when a cross-database task runs. Explicit edits remain active. Definitions that need manual conversion are identified before execution.
- Dameng data loading keeps explicit identity values and reports errors from the IDENTITY_INSERT setting with the affected table.

### SQL dialects

- SQL Server supports creating, altering and dropping partition functions and schemes. The IR retains boundary expressions and filegroup placement, and script analysis tracks partition counts and dependencies.
- MySQL distinguishes changing a table's default character set from converting existing columns. It also supports explicit table rebuilds with `FORCE` and checks incompatible instant rebuild requests.

## 简体中文

- 跨库迁移通过中间表示转换序列、类型、存储过程签名、触发器、视图和列默认值，再由目标方言生成 DDL。
- SQL Server 到达梦的迁移保留 UTC 默认值和语句级触发语义。表值类型生成的元素类型与集合类型分别执行。
- 执行跨库任务时刷新保存的自动生成 DDL，保留用户编辑。需要人工转换的对象会在执行前标明。
- 向达梦写入数据时保留自增列原值，并报告受影响表的 IDENTITY_INSERT 设置错误。

### SQL 方言

- SQL Server 支持创建、修改和删除分区函数与分区方案。IR 保留边界表达式及文件组配置，脚本分析跟踪分区数量和依赖。
- MySQL 区分修改表的默认字符集与转换已有字符列，支持 `FORCE` 重建表，并诊断要求即时执行的重建请求。

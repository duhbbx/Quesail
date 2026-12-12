# Quesail 0.59.45

- SQL Server table definitions retain filegroup and partition scheme placement. The script catalog checks the partition column, known parameter types, and tables that still reference a scheme.
- SQL Server partition switching detects a missing partition number when the script establishes the table's partition scheme.
- `$PARTITION` expressions preserve database qualification, bind the input expression, infer a 32-bit integer result, and complete known partition function names.

## 简体中文

- SQL Server 建表保留文件组与分区方案，脚本目录校验分区字段、已知的参数类型和仍在使用方案的表。
- 已知表使用分区方案时，SQL Server 的 `SWITCH` 会检查对应分区编号是否缺失。
- `$PARTITION` 表达式支持数据库限定名、输入表达式绑定和 32 位整数结果类型，并补全已知的分区函数名称。

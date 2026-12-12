# Quesail 0.59.44

- SQL Server supports creating, altering and dropping partition functions and schemes. The IR retains boundary expressions and filegroup placement, and script analysis tracks partition counts and dependencies.
- MySQL distinguishes changing a table's default character set from converting existing columns. It also supports explicit table rebuilds with `FORCE` and checks incompatible instant rebuild requests.

## 简体中文

- SQL Server 支持创建、修改和删除分区函数与分区方案。IR 保留边界表达式及文件组配置，脚本分析跟踪分区数量和依赖。
- MySQL 区分修改表的默认字符集与转换已有字符列，支持 `FORCE` 重建表，并诊断要求即时执行的重建请求。

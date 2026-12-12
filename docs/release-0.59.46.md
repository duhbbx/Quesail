# Quesail 0.59.46

- Oracle supports altering constraint state by name, by primary key, or by unique key columns. The SQL model retains the initial timing, query-rewrite reliance, enforcement, and validation flags.
- Script analysis checks known constraint deferrability and carries that information through constraint and column renames.
- Dameng supports replacing an existing constraint definition and enabling or disabling it with native validation and dependency options. The compiler validates the replacement expression and referenced local columns.

## 简体中文

- Oracle 支持按名称、主键或唯一键列修改约束状态，SQL 模型保留初始检查时机、查询改写依赖、启用状态及校验选项。
- 脚本检查已知约束能否延迟校验，并在约束和字段重命名后保留这项信息。
- 达梦支持替换约束定义，以及使用原生的校验和依赖选项启用或禁用约束。编译器检查替换定义中的表达式和本地字段。

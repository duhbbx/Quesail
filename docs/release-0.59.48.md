# Quesail 0.59.48

- SQL Server TOP preserves percentage limits in SELECT, INSERT, UPDATE, DELETE, and MERGE. TOP expressions can use scalar functions and independent subqueries.
- OFFSET and FETCH accept integer expressions and scalar subqueries while respecting query scope. The compiler reports known invalid types, nulls, and out-of-range values.
- Native SQL generation preserves the percentage and tie behavior. SQL Server 2022 verified representative statements and negative cases.

## 简体中文

- SQL Server 的 SELECT、INSERT、UPDATE、DELETE 和 MERGE 支持 TOP 百分比。TOP 可使用标量函数与独立子查询。
- OFFSET 和 FETCH 支持整型表达式及标量子查询，并按查询作用域绑定列。编译器提示已知的错误类型、空值和越界值。
- 同方言 SQL 生成保留百分比及并列行行为。代表性语句和错误用例已在 SQL Server 2022 验证。

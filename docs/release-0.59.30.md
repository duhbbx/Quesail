# Quesail 0.59.30

PostgreSQL and HighGo formatting keeps empty parameter lists and calls on one line, spaces parenthesized expressions away from clause keywords such as FROM, ON and WHEN, and preserves BEGIN/END block indentation when only a routine body is selected. A dollar-quoted routine body that is followed by another statement without a trailing semicolon now starts that statement on a new line.

HighGo PL/pgSQL bodies accept REFRESH MATERIALIZED VIEW, and CREATE MATERIALIZED VIEW parses and regenerates the native USING access method, WITH storage parameters and TABLESPACE clause.

## 简体中文

PostgreSQL 和瀚高的 SQL 格式化不再把空参数列表和空调用拆成两行，在 FROM、ON、WHEN 等子句关键字后的括号前保留空格，并且只格式化例程主体时也能保持 BEGIN/END 的块缩进。美元引号例程体后未写分号而直接跟下一条语句时，新语句会另起一行。

瀚高 PL/pgSQL 主体可以识别 REFRESH MATERIALIZED VIEW；CREATE MATERIALIZED VIEW 可以解析并重新生成原生 USING 访问方法、WITH 存储参数和 TABLESPACE 子句。

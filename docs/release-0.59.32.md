# Quesail 0.59.32

Renaming database objects now covers tables, views, materialized views, functions, procedures, triggers and sequences from the navigation tree. The rename dialog shows the read-only original name next to the editable new name, so materialized views and tables follow the same interaction.

MySQL-compatible servers without a native rename statement rename routines and triggers by creating the new name first, reading it back, moving routine grants to the new name, and only then removing the original object. OceanBase MySQL sequences are renamed the same verified way, continuing from the original cache boundary. Renaming a field opens the table designer with that field's name cell already editable and focused.

OceanBase also gains native Oracle-mode trigger renames and allows MySQL materialized-view renames from 4.3.5 BP3 or 4.4.0. Dropping an OceanBase MySQL table that a materialized view depends on is now rejected with the dependent view names instead of silently leaving the view broken.

## 简体中文

导航树的对象重命名覆盖表、视图、物化视图、函数、存储过程、触发器和序列。重命名窗口会显示只读的原名和可编辑的新名称，物化视图与表的交互保持一致。

没有原生重命名语句的 MySQL 兼容服务器会先按新名称创建例程或触发器，从目录核对新对象，迁移例程授权后再删除原对象。OceanBase MySQL 序列使用同样的核对流程重建，并从原序列的缓存边界继续。重命名字段会打开表设计器，并把该字段的名称单元格设为可编辑并聚焦。

OceanBase 同时支持 Oracle 模式触发器的原生重命名，以及 4.3.5 BP3 或 4.4.0 起的 MySQL 模式物化视图重命名。删除被物化视图引用的 OceanBase MySQL 表时，会列出依赖的物化视图并拒绝删除，避免物化视图在无提示的情况下失效。

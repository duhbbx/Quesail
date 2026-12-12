# Quesail 0.59.49

- MySQL parses InnoDB general and undo tablespace DDL, with data files, size units, encryption options, and undo activation state.
- Table creation and changes retain tablespace placement. Script analysis follows native `USE` and tracks tablespace dependencies across database switches, renames, and table moves.
- SQL completion can use tablespace names established earlier in the script. Diagnostics cover known in-use tablespaces, active undo spaces, and unsupported options.

## 简体中文

- MySQL 支持 InnoDB 普通表空间与 undo 表空间 DDL，保留数据文件、容量单位、加密选项和 undo 启用状态。
- 建表及修改表保留表空间归属，脚本分析识别原生 `USE`，并在切库、重命名和迁移后跟踪表空间依赖。
- 补全可使用前面语句声明的表空间。诊断覆盖已知占用、活动 undo 表空间和不适用的选项。

# Quesail 0.59.72

- 全面回归纯开源架构，移除所有商业版授权限制、水印与配额门禁。
- 将 SQL 编译器、优化器、跨库迁移 IR（`src/sql/compiler`、`src/sql/optimizer`、`src/core/migration_ir.cpp`）、SQL CLI（`apps/sql`）、SQL 测试集（`tests/sql`）与语法工具脚本（`scripts/`）整合回统一开源源码树。
- 迁前评估报告与迁移总结报告内置无页数限制、无水印的 PDF（`QPdfWriter`）与 Word（`.docx`）原生导出，不再依赖动态 Pro 模块。
- 移除数据迁移 100 表 / 500 MB 额度限制、团队协作授权校验，以及「许可证与商业版激活」弹窗与 `.qlic` 文件关联。
- 为后台迁移与分析工作线程统一启用 8 MB 栈空间，避免深层递归 SQL 解析触发栈溢出，并新增 `0.59.72` 构建清理修复。

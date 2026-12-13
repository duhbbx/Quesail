# Quesail 0.59.64

## 修复后台 SQL 编译与跨库迁移工作线程栈溢出崩溃 (`EXC_BAD_ACCESS / SIGBUS`)

- **根因定位**：macOS 后台 `QThread` 默认线程栈仅为 512 KB，跨库迁移对象扫描（`planMigrationTask()`）及嵌套视图/表达式转换进入 `quesail::sql::compiler::Parser::primary()` 时会因单帧占用较大在递归下降解析期触发 `Thread stack size exceeded` 崩溃。
- **修复内容**：
  - 为 [data_transfer_pane.cpp](../apps/desktop/data_transfer_pane.cpp) 中的全部后台工作线程统一通过 `startSizedWorkerThread()` 设置 `quesail::sql::compiler::workerStackBytes`（8 MB 栈）。
  - 同步为 [migration_engine.cpp](../src/core/migration_engine.cpp)、[database_job.hpp](../apps/desktop/database_job.hpp)、[schema_compare_pane.cpp](../apps/desktop/schema_compare_pane.cpp)、[data_compare_pane.cpp](../apps/desktop/data_compare_pane.cpp)、[federated_query_pane.cpp](../apps/desktop/federated_query_pane.cpp)、[er_pane.cpp](../apps/desktop/er_pane.cpp) 与 [ai_agent.cpp](../src/core/ai_agent.cpp) 的 `QThread` 工作线程设置 8 MB 栈。
- **回归测试**：在 [migration_v2_test.cpp](../tests/migration_v2_test.cpp) 新增 `nestedViewConversionOnSizedWorkerThread`，验证 8 MB 工作线程上执行嵌套视图 SQL Server → 达梦转换稳定无崩溃。

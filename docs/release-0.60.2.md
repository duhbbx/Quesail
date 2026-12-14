# Quesail 0.60.2

## 跨平台 CI 构建兼容性修复

- **Linux（Debian / Debian 12 / Fedora / Arch）MariaDB C 连接器类型兼容**：在 [database.cpp](../src/core/database.cpp) 的 `MySqlDatabase::executeBound` 中改用 `std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>` 替代硬编码 `bool[]`，同时兼容 MySQL（`bool*`）与 MariaDB（`my_bool*` / `char*`）。
- **Linux（Ubuntu 24.04）`libssh2 1.11.0` 版本阈值修正**：[ssh_tunnel.cpp](../src/core/ssh_tunnel.cpp) 将 `libssh2_session_callback_set2` 与 `libssh2_cb_generic` 的宏判断修正为 `LIBSSH2_VERSION_NUM >= 0x010b01`（`1.11.1+`），在 Ubuntu 24.04 自带的 `1.11.0` 下回退使用 `libssh2_session_callback_set`。
- **Windows 10 / 11（MSVC）Lambda `constexpr` 捕获兼容**：将 [dameng_temporal.cpp](../src/sql/compiler/dameng_temporal.cpp) 中的局部常量声明为 `static constexpr`，避免 MSVC 报错 `C3493`。
- **Windows 7 / 8（Qt 5.15 / MinGW 8.1）兼容性修复**：
  - [local_file_analytics.cpp](../src/core/local_file_analytics.cpp) 与 [document_commands.cpp](../src/core/document_commands.cpp) 移除 Qt 6 新增的 `QStringList(count, value)` 构造方式，改用循环追加。
  - [migration_agent.cpp](../src/core/migration_agent.cpp) 显式构造 `QStringList{mk}`，消除 Qt 5.15 重载二义性。
  - [navigation_pane.cpp](../apps/desktop/navigation_pane.cpp) 为 `QRegularExpression::fromWildcard` 添加 Qt 5.15 `wildcardToRegularExpression` 分支。
- **macOS Universal 交叉链接隔离**：在 [CMakeLists.txt](../CMakeLists.txt) 新增 `QUESAIL_WITH_SSH` 选项，并在 [.github/workflows/build.yml](../.github/workflows/build.yml) 的 `Universal` 构建任务中传入 `-DQUESAIL_WITH_SSH=OFF`，避免单架构 Homebrew `libssh2` 导致 `x86_64` 链接失败。
- **全平台桌面构建参数类型修复**：将 [data_pane.cpp](../apps/desktop/data_pane.cpp) 中 `row(..., const QString& fieldLabel)` 的参数类型由 `const char*` 调整为 `const QString&`，修复 `0.60.0` 传入 `quesail::trText(...)` 导致的编译失败。

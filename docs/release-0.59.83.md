# Quesail 0.59.83 Release Notes

## Highlights

- **Built-in `mysql_native_password` Client Authentication Plugin for MySQL 9.x**:
  - Added an in-process OpenSSL SHA-1 `mysql_native_password` client authentication plugin registered via `mysql_client_register_plugin()` (`<mysql/client_plugin.h>`) in `MySqlDatabase` (`src/core/mysql_native_auth.hpp`, `src/core/database.cpp`).
  - Fixes `Authentication plugin 'mysql_native_password' cannot be loaded: dlopen(.../lib/plugin/mysql_native_password.so): no such file` when Quesail links against MySQL 9.x `libmysqlclient` and connects to servers using `mysql_native_password` (directly or via `AuthSwitchRequest`), including MySQL 5.7/8.0, MariaDB, TiDB, OceanBase, Doris, StarRocks, and PolarDB, without relying on external `.so` plugins or Homebrew paths in packaged `.app` bundles.
  - Added CMake capability detection (`QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API`) and offline mock-handshake regression tests (`tests/mysql_native_auth_test.cpp`).

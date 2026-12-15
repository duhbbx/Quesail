# Quesail 0.60.32

- Oracle 与 SQL Server 新增免客户端 JDBC Thin 组合驱动方案，与本地 OCI / ODBC 模式无缝切换：
  - Oracle 默认启用免客户端 `JDBC Thin (ojdbc11)`，在新建连接弹窗与高级设置中可一键切换 **免客户端模式 (JDBC Thin)** 或 **本地客户端模式 (OCI / Instant Client)**，兼容旧版连接配置自动识别；
  - SQL Server 支持 **自动（优先免客户端 JDBC / 已装 ODBC）**、**免客户端模式 (JDBC Thin)** 与 **本地 ODBC 模式 (`msodbcsql`)**，macOS / Linux / Windows 无系统 ODBC 驱动时也可直接通过 `mssql-jdbc` 连接；
  - 在 **驱动与运行时** 管理面板纳入 Oracle (`ojdbc11 23.26.4.0.0`) 与 SQL Server (`mssql-jdbc 13.6.3.jre11`) 托管包下载与 SHA-256 校验，并支持应用包内置 `components/` 离线兜底目录；
  - 为 JDBC Bridge 补全 Oracle / SQL Server 空参数绑定兼容与 TNS Admin / Oracle Wallet / Entra ID / TLS 主机验证透传。

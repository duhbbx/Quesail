# Quesail 0.59.54

## 基础设施与运维工具连接化重构

- **对象存储独立连接类型**：将原工具栏“对象存储管理”拆分为 **阿里云 OSS**、**腾讯云 COS**、**Amazon S3** 与 **七牛云 Kodo** 四个独立连接类型，归类于连接向导“对象存储”分组，支持测试连通性、侧边栏展开存储桶（Bucket），以及点击直接打开绑定对应连接的 `ObjectStoragePane`。
- **SSH 服务器运维子节点与高级转发**：
  - 将“服务器管理与集群”作为 SSH 连接的侧边栏子节点（终端 SSH、SFTP 文件、端口转发、系统监控与进程、Systemd 服务、Nginx 配置、Docker 容器、FRP 内网穿透）直接管理。
  - 修复多跳 SSH 跳板机（Jump Host）的传递展开、循环依赖校验、`hopProfileId` 主机密钥信任，以及数据库 over SSH 的跳板机解析与 `Tunnel` 出站事件阻塞修复。
  - 新增 **SSH X11 图形转发**（支持本地 `DISPLAY` / XQuartz Unix Socket / TCP）与完整的 **SSH 端口转发（-L 本地 / -R 远程 / -D SOCKS5 动态代理）** 配置、持久化与独立工作区 `SshPortForwardPane`。
- **通信协议与基础设施连接类型**：
  - 将“通信工具”拆分为 **Telnet**、**串口通信（SerialPort）** 与 **TCP Socket（客户端/服务端）** 三个独立连接类型，支持在新建向导中独立配置、测试及双击打开绑定工作区。
  - 新增 **Kubernetes**（Kubeconfig 解析 Context、Namespace 与资源类型展开浏览）与 **LDAP**（LDAPS / StartTLS、`0600` 临时口令文件安全检索、DIT 目录浏览）作为基础设施独立连接类型。
- **工具栏精简**：从“工具”菜单移除原对象存储管理、服务器管理与集群、通信工具及 Kubernetes 与 LDAP 浏览 4 项入口，统一纳入左侧连接导航管理。

## SQL 自动化回归测试

- 增加源自上游真实查询的自动化回归，覆盖多表关联、分组、排序、行数限制和未知字段诊断。
- 增加常量过滤的上游改写对照，验证 `TRUE`、`FALSE` 和 `NULL` 条件下的计划化简和行数估算。

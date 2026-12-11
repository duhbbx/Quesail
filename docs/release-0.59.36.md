# Quesail 0.59.36

Quesail 0.59.36 delivers an end-to-end upgrade spanning **Object Storage Management** (OSS/Amazon S3/MinIO/Qiniu Kodo), **Communication Tools** (TCP client/server, Telnet, Serial port), **Server & Cluster Operations** over SSH/SFTP, complete **MySQL/PostgreSQL/TiDB base-engine lineage & connection options**, and a broad wave of **SQL editor, NoSQL/Elasticsearch, Redis, Kylin Linux, and UI reliability improvements**.

- **SQL Completion, Editing & Packages**: Shows object comments alongside candidate details and ranks schema objects with fuzzy subsequence matching (`abc` → `axxxbxxxc`) ahead of keywords/functions; supports direct inline editing on updatable query result grids, auto-focuses trigger names when authoring definitions, and validates matching package specification/body names in split editing.
- **Elasticsearch, Redis & Navigation**: Adds full JSON syntax highlighting, document-oriented query actions (`格式化 JSON`), and automatic left-tree index/alias count refresh for Elasticsearch; fixes the Redis CLI `"表格"` tab state; eliminates `DatabaseSearchPane` layout flicker; populates PostgreSQL tablespace owners from live roles; adds icons to user/privilege panes; and adds read-only `ViewConnection` (`查看连接`) inspection.
- **Kylin Linux & Driver Readiness**: Improves selection contrast, multi-size desktop/WMClass app icons, Qt platform input context bundling (for Chinese IME), and explicit MySQL/MariaDB & `libssh2` capability reporting.
- **Base-Engine Lineage, TiDB & `extraOptions`**: Documents base-engine lineage across MySQL/PostgreSQL/Oracle variants (MariaDB, PolarDB MySQL/X/X Standard/PostgreSQL, GreatSQL, Dolt, TDSQL, GoldenDB, YashanDB, openGauss, MogDB, GaussDB, KingbaseES, UXDB, HighGo, Vastbase, OpenTenBase, Cloudberry, GBase 8c, DoltgreSQL), adds TiDB placement policies and resource groups (`SHOW CREATE`), and adds validated `extraOptions` connection parameters (never persisted secrets).
- **Object Storage, Comm & Server Ops Tools**: Adds dedicated workspaces for S3-compatible object storage (`SigV4`, bucket/object listing/upload/download), TCP/Telnet (RFC 854 IAC)/Serial (`termios`) testing off the GUI thread, and SSH/SFTP Server & Cluster Operations (process inspection, systemd unit management, Nginx/FRP syntax validation & remote reload, Docker container logs, DNS/firewall/Python checks, file search, and multi-host broadcast commands). Also fixes legacy v1 metadata cache upgrades and navigation drag/drop digest sync.

## 简体中文

Quesail 0.59.36 新增 **对象存储管理**、**通信调试工具**（TCP/Telnet/串口）与 **服务器/集群运维** 工作区，完善 MySQL/PostgreSQL/TiDB 系谱说明、TiDB 对象支持与扩展连接选项，并集中修复了 SQL 补全、Elasticsearch/Redis 体验、麒麟桌面端适配与元数据/拖拽稳定性问题。

- **SQL 补全、直接编辑与包校验**：补全弹窗显示对象注释并优先排序匹配对象（支持 `abc` 匹配 `axxxbxxxc` 模糊子序列）；可编辑结果集支持直接内联编辑；从定义新建触发器自动聚焦名称；并排编辑包头/包体时保存自动校验同名。
- **Elasticsearch、Redis 与导航树体验**：为 Elasticsearch 提供 JSON 语法高亮、简化查询工具栏与“格式化 JSON”及新建索引后左侧计数联动更新；修复 Redis 命令行“表格”页签不可点开问题；消除连接对象搜索闪烁；PostgreSQL 表空间所有者支持从实时角色选择或输入；优化用户与权限页面图标，并新增只读 `查看连接` 菜单。
- **麒麟 Linux 适配**：增强高亮选中对比度、多尺寸窗口图标与 `StartupWMClass=quesail`，打包补充 `platforminputcontexts`（中文输入法），并显式检查 MySQL/MariaDB 与 `libssh2` 能力。
- **数据库底层系谱、TiDB 与扩展连接选项**：明确 PolarDB、GreatSQL、Dolt、TDSQL、GoldenDB、MariaDB、YashanDB 与各类 PostgreSQL 衍生库的底层引擎系谱，支持搜索按底层引擎过滤；新增 TiDB 放置策略（Placement Policy）与资源组（Resource Group）目录与 DDL 生成；新增经安全校验的 `extraOptions` 会话/驱动扩展参数。
- **对象存储、通信工具与服务器运维**：新增 OSS/Amazon S3/MinIO/七牛云/自定义 S3 管理（SigV4 签名与对象操作）、TCP 服务端/客户端、Telnet（RFC 854）与串口调试（独立工作线程），以及基于 SSH/SFTP 的进程、Systemd 单元、Nginx/FRP 在线语法校验与重载、Docker 容器、DNS/防火墙/Python 检查、服务器文件搜索和多主机集群批量广播命令；同时修复旧版 v1 元数据缓存缺表升级与拖拽后布局摘要同步问题。

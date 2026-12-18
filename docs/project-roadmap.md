# Quesail 全项目演进路线图（Whole-Project Roadmap）

> 本文站在**整个 Quesail 项目全局**（Qt 原生桌面 IDE、Web 团队工作台与 Go 控制面、C++ `quesail-worker` / JDBC 驱动内核、SQL 编译器/CST/LSP、AI 智能助手、企业堡垒机与云原生底座），系统梳理当前能力基线与后续六大方向的可做能力及分期优先级。

## 一、与其他专题文档的关系

| 文档 | 定位 |
| --- | --- |
| [产品优先级与 Navicat 对标路线图](product-roadmap.md) | 桌面端核心工作流、Navicat 对标特性与近期产品交付优先级 |
| [企业级自托管 Web 平台 PRD（v2）](platform-and-workbench-prd.md) | 现有 Web 工作台、RBAC、工单审批、审计、巡检、SSH 运维需求基线 |
| [远期平台与企业级堡垒机演进规划](future-platform-roadmap.md) | Phase 2+ 协议代理、Edge Agent 内网穿透、PAM、GitOps 与高可用架构 |
| [工程架构与质量改进路线图](engineering-improvement-roadmap.md) | 仓库收敛、模块解耦、构建加速、桌面响应性与巨石文件治理 |
| [Phase B–D 后续演进清单](future-phases-backlog.md) | Phase B～D 中长期演进需求拆解、技术边界与验收标准清单 |
| **本文（全项目演进路线图）** | 从整个项目视角汇总“下一步还可以做什么”与分期执行建议 |

---

## 二、当前项目基线全景

```mermaid
flowchart LR
  Core["C++ 核心与 66+ 驱动引擎<br/>(quesail-worker / JDBC / Native)"] --> Desktop["Qt 6 桌面端 IDE<br/>(SQL/表设计/ER/迁移/调试)"]
  Core --> WebAPI["Go 企业控制面<br/>(RBAC / SSE / 工单 / WireProxy / Edge)"]
  WebAPI --> WebUI["React Web 多模态工作台<br/>(SQL / Mongo / Redis / ES / MQ / 图 / 时序)"]
  SQL["独立 SQL 编译器与 LSP<br/>(CST / 诊断 / 语义分析 / QuickFix)"] --> Desktop
  SQL --> WebAPI
```

| 领域 | 当前已具备能力 |
| --- | --- |
| **桌面端 IDE（C++ / Qt）** | 66+ 数据源连接管理（含 SSH/TLS/跳板）、查询编辑器、表设计、ER 图、结构/数据同步、数据生成、备份恢复、导出、多语言（8 套包）与多主题体系 |
| **Web 工作台（React + Go）** | 按库/Schema 隔离授权与权限申请、SQL / MongoDB / Redis / ES / MQ / 图 / 时序多模态工作台、在线无锁 DDL、数据归档/发布单/漂移巡检、个人首选项配置 |
| **工单审批与变更对比** | `ddl_change` / `dml_change` / `data_export` / `perm_grant` 工单、可视化流程模板、影响行数预估、关系型对象新旧对比与语义分析、严格拉取校验、SSE 红点待办与驳回未读提醒 |
| **SQL 编译器与 LSP** | 词法/语法诊断、语义分析、代码补全与悬浮定义跳转、方言转换、QuickFix 与格式化 |
| **安全与代理雏形** | Vault 加密存储、生产环境按 Tab 级水印与红标签、MySQL/PG/Redis WireProxy 雏形、Edge Agent 框架、SSH 运维与 asciinema 录屏、行/列级访问控制与脱敏规则 |

---

## 三、全项目六大演进方向（可做清单）

### 方向 1：工单审批、消息通知与变更治理深化

1. **被驳回工单「一键修改重提」与修订链**
   - 在被驳回工单详情抽屉中提供「修改并重新提交」，自动带入原资产、库/Schema、SQL、标题与变更说明，保留上次驳回意见并关联父工单形成修订历史链。
2. **发起人主动「撤回 / 取消工单」**
   - 补全 `cancelled` 状态的后端接口与前端按钮，允许发起人在 `pending` 或 `approved`（未执行）阶段主动撤回，并实时刷新审批人待办红点。
3. **统一站内消息通知中心**
   - 从单一工单红点扩展为全平台消息中心，覆盖**待我审批、审批通过可执行、审批驳回、执行成功/失败、预约执行窗口提醒、库权限分配结果、工单评论 `@` 提及**，支持按类型过滤与一键全部已读。
4. **工单内评论沟通、转交审批与职责分离（SoD）**
   - 开放 `comment`（工单追问/补充材料）与 `transfer`（切换当前节点审批人并触发新审批人通知）；支持按环境（如 `prod`）启用**禁止自审**（发起人不可批准自己的工单）及审批人休假代理规则。
5. **执行前对象漂移二次校验 & 基于原定义的精确回滚**
   - 点击「执行」前自动二次拉取当前线上对象定义，与提交时快照比对；若审批期间线上对象被他人改过，强制阻断或高亮差异确认。
   - 视图、函数、存储过程、触发器、程序包变更执行后，可直接利用保存的 `BeforeDDL` 一键生成「精确还原」回滚工单。
6. **审批 SLA 催办、有效期、批量审批与 NoSQL/Redis 变更对比**
   - 支持待审批超时提醒/自动升级、已批工单超期失效（防止陈旧 DDL 误执行）、列表多选批量审批、快捷驳回原因标签；将旧/新定义对比从关系型 DDL 扩展至 **MongoDB 索引/文档、Redis Key、ES Mapping**。
   - 增加**变更后自动验收（Post-Check）**与**审批审计台账导出**（CSV/JSON、审批耗时/驳回率统计）。

---

### 方向 2：多模态 Web 工作台与数据协作

1. **可视化查询构建器（Visual Query Builder）与外键钻取**
   - 拖拽表与自动识别外键连线，勾选投影列、聚合函数与过滤条件自动生成目标方言 SQL；数据网格支持按外键一键下钻/反查关联表记录，并保留完整结果与 SQL 绑定历史。
2. **可视化执行计划树（Visual EXPLAIN）**
   - 将 MySQL / PostgreSQL / 达梦 / Oracle 等执行计划从文本表格升级为交互式树形耗时图，自动标红全表扫描、隐式类型转换、临时表与高代价 Join 节点。
3. **参数化轻报表与个人工作区云端恢复**
   - 支持把查询结果一键固定为团队轻量数据看板（折线/柱状/饼图 + `{{param}}` 参数过滤器），并支持把个人打开的 Query Tabs 与草稿跨设备云端快照恢复。
4. **流式大文件导入导出与下载隐写水印**
   - 将 CSV/Excel/JSON/SQL 导出升级为后端流式任务（支持断点下载与进度推送），并对团队内导出文件嵌入隐写水印与审计追踪；增强 MongoDB / ES / Redis / MQ 工作台的批量导入导出与对比工具。
5. **Web 端例程/脚本调试与事务交互控制**
   - 在权限允许的开发环境提供存储过程/函数单步或输出调试（`DBMS_OUTPUT` / `RAISE NOTICE` 实时捕获），支持显式开启会话事务、预览未提交改动后 `COMMIT` / `ROLLBACK`。

---

### 方向 3：Quesail 原生桌面端 IDE（C++ / Qt）

1. **大结果集与超宽表体验深化**
   - 延续表头自适应与零拷贝单元格方案，进一步增强 100+ 列超宽表冻结列/列分组、百 MB 级游标流式加载、独立 LOB（JSON/XML/HEX/Markdown/GeoJSON 地图预览）侧栏面板与无闪烁原位编辑。
2. **离线 ER 建模（`.qmodel`）与双向 DDL 工程化**
   - 支持将 ER 模型保存为本地工程文件并与线上库持续做结构 Diff、批量导出迁移脚本，以及跨方言（如 Oracle/达梦 -> PostgreSQL/MySQL）模型自动翻译。
3. **桌面端「零密码」连接企业 Web 平台**
   - 支持直接在 Quesail 桌面端登录企业自托管 Web 平台，拉取受权连接清单与生产水印策略，经 WireProxy/Edge Agent 零密码建立连接，并将写好的 DDL/DML 一键提交到企业审批流。
4. **生产力扩展与桌面 CLI**
   - 提供 Navicat / DataGrip / DBeaver 快捷键预设包与引导迁移、自定义脚本/导出插件机制，以及无头自动化工具 `quesail-cli`（用于 CI 结构校验、结构对比与定时导出）。
5. **核心巨石文件重构与包体瘦身**
   - 按照 [工程架构与质量改进路线图](engineering-improvement-roadmap.md) 持续拆分超大源码文件、剥离驱动策略，压缩安装包体积与内置运行时启动耗时。

---

### 方向 4：SQL 编译器、CST、LSP 与 AI 智能引擎

1. **增量 CST v7–v8 与全方言深度覆盖**
   - 按 `feat/sql-platform-v7` 既定路线推进增量 CST 解析、跨 Tab 重构安全与批量方言 lint，并补充达梦、人大金仓、OceanBase、GaussDB/OpenGauss 等国产方言的过程体与系统函数语义校验。
2. **存量 SQL 批量兼容性评估与一键改写报告**
   - 在异构数据库迁移（如 Oracle/达梦 -> PG/MySQL/TiDB）中，对采集到的慢 SQL/应用 SQL 清单做批量方言 AST 扫描，输出「可直接运行 / 自动改写 / 人工改造」分级评估报告。
3. **私有化 AI SQL 助手 & 上下文精准生成**
   - 支持企业内网接入 **Ollama / vLLM / 通义/DeepSeek/OpenAI-compatible** 私有模型，结合当前受权库表的 Schema/外键与 `EXPLAIN` 计划做 Text-to-SQL、索引优化与错误修复（只传元数据与 SQL，不回传敏感业务行数据，所有 AI 变更必须先预检或转工单）。
4. **AIOps 智能巡检与故障自动归因**
   - 巡检/慢 SQL 告警触发后自动关联锁等待链（Blocking Tree）、连接池与近期已执行 DDL 工单，输出疑似根因与只读止血建议（如高危会话 Kill 草案）。

---

### 方向 5：数据源驱动矩阵与 Worker 高并发内核

1. **Go ↔ `quesail-worker` 长连接多路复用与流式通道**
   - 将短生命周期 RPC 升级为 Unix Domain Socket（UDS）长连接多路复用，支持超大查询结果流式分块传输、前端多标签页 `BroadcastChannel` 共享单 SSE/WS 连接、单用户/单资产并发配额与熔断保护。
2. **重点驱动与独立组件深化**
   - 按 [产品优先级路线图](product-roadmap.md) 继续补齐与真机验收国产库（达梦、人大金仓、南大通用、神通、GaussDB、OceanBase）、云数仓/湖仓（Snowflake、BigQuery、Databricks、Trino、Databend、Iceberg/Paimon）及多模态（Kafka/RocketMQ/RabbitMQ 消息预览与重投、Neo4j/NebulaGraph 图谱交互、TDengine/IoTDB 时序降采样图表）。
3. **JDBC 与独立 Worker 进程隔离和签名分发**
   - 针对高危或内存消耗型 JDBC/独立驱动提供租户或资产级内存上限、`cgroup`/子进程沙箱回收与签名验证更新。

---

### 方向 6：企业安全、堡垒机、可观测性与云原生高可用

1. **企业统一认证（SSO）与多因素认证（MFA）**
   - 对接 **OIDC / SAML 2.0 / LDAP / AD** 与企业微信/飞书/钉钉扫码登录，自动映射组织架构与 RBAC 角色；关键操作（生产建连、审批通过、导出审批）支持 TOTP / WebAuthn 二次认证。
2. **PAM 特权账号托管、自动改密与外部 KMS 对接**
   - 纳管数据库 `root`/`SYSDBA` 与主机 `root` 凭据并支持按 Cron 自动轮换改密，对接 HashiCorp Vault 或云 KMS，并完善基于工单的 **JIT（Just-In-Time）限时提权**（到期自动断连回收）。
3. **完整堡垒机运维能力（SSH 协同 + RDP/VNC）**
   - 在现有 Web SSH + asciinema 录屏基础上增加管理员实时旁观、协同排障与一键强断；引入 `guacd` 支持浏览器内免客户端访问 **RDP / VNC**（带画面水印与操作录像）。
4. **敏感数据自动发现、防篡改审计与 SIEM 对接**
   - 定时抽样扫描新库表自动标注 PII 敏感列（手机号、身份证、银行卡等）并自动绑定脱敏策略；审计日志加入哈希链防篡改校验，并支持推送至 Syslog / ELK / Splunk / Prometheus / OpenTelemetry。
5. **外部 IM / ITSM 审批打通与 GitOps 发布**
   - 飞书/钉钉/企业微信交互式审批卡片直接同意/驳回工单；支持 Git 仓库 SQL 变更目录 PR 自动触发 Quesail 预检、对象 Diff 评论与合并后自动建单发布。
6. **定期备份自动恢复演练与 Helm 多副本高可用**
   - 定时在沙箱容器自动还原最近备份并跑校验 SQL 验证“备份可恢复性”。
   - 交付生产级 **Kubernetes Helm Chart**：控制面无状态水平扩容，会话/SSE 状态外置 **Redis**，录屏与大文件归档写入 **S3 / OSS / MinIO**，并补全 **OpenAPI + Terraform Provider**。

---

## 四、推荐分期推进优先级（全局视角）

```mermaid
flowchart LR
  PA["Phase A · 近期闭环与高频体验<br/>驳回一键重提 / 撤回工单 / 消息中心<br/>执行前漂移校验 / Visual EXPLAIN / 评论转交"] --> PB["Phase B · 协同、安全与内核提效<br/>桌面连平台零密码 / SSO+MFA<br/>UDS 长连接多路复用 / 审计台账导出"]
  PB --> PC["Phase C · AI、SQL 编译器与驱动护城河<br/>私有化 AI Text-to-SQL / 增量 CST v7-v8<br/>国产与数仓驱动深化 / 精确对象回滚"]
  PC --> PD["Phase D · 堡垒机与云原生规模化<br/>Edge Agent 内网穿透 / PAM 改密<br/>GitOps+IM 卡片 / Helm HA (Redis+S3)"]
```

| 阶段 | 状态 | 核心目标 | 建议优先落地的模块 |
| --- | --- | --- | --- |
| **Phase A（近期闭环）** | **已交付** | 把“提交 -> 审批 -> 驳回/修改 -> 安全执行 -> 复盘”彻底闭环，并提升常用 SQL 调优效率 | 驳回一键修改重提、撤回工单、统一消息中心、执行前漂移校验、禁止自审 & 转交/评论、Visual EXPLAIN、审计导出 |
| **变更治理最后一公里（B-4/B-5/B-6/C-4）** | **已交付** | 覆盖执行后自动验收、精确对象还原、企业协同效率与多模态 Diff | 基于 `BeforeDDL` 一键精准对象回滚、变更后自动 Post-Check、审批休假代理、超时 SLA 与自动失效、列表多选批量审批、快捷驳回标签、Redis/MongoDB/ES NoSQL Diff |
| **D-Phase 1（安全与可观测闭环）** | **已交付** | 企业级审计完整性保障、实时旁观协同堡垒机与统一观测接口 | 审计 SHA-256 防篡改哈希链与验签、SIEM (Syslog/Webhook) 推送、PII 定时自动发现巡检、SSH WS 实时旁观/协同、敏感操作 Step-Up MFA、OpenAPI 3.0.3 与增强 `/metrics` |
| **D-Phase 2（云原生 HA 与 GitOps/PAM）** | **已交付** | 多副本无状态水平扩展、Git 代码库变更流水线与特权账号自动化托管 | 纯 Go RESP2 Redis 跨副本 SSE 事件总线、纯 Go SigV4 S3/MinIO 录制与归档存储、生产级 K8s Helm HA Chart (`deploy/helm/quesail-web`) + Compose HA、GitOps PR 检查与合并自动建单、PAM 自动改密轮换与新密验活 |
| **研发提效套件（ER/Diff/Mini BI/隐写导出）** | **已交付** | 提升团队数据建模、跨库对比、自助报表与防泄密溯源效率 | ER 图 PII 徽标与 Markdown/HTML 数据字典导出、跨库/Schema 结构与索引比对（勾选生成同步工单）、`{{param}}` 参数化轻报表看板与共享、零宽 Unicode 隐写水印流式导出与审计解码溯源 |
| **D-Phase 3（图形堡垒机、容灾演练与 Vault/IaC）** | **已交付** | 浏览器免客户端图形堡垒、可验证容灾恢复与基础设施即代码 | `guacd` WebSocket RDP/VNC 浏览器图形堡垒（含水印与强断）、沙箱定期备份恢复演练与 RTO 证明、外部 HashiCorp Vault KV v2 双向同步与 PAM 双写、零明文密钥 Terraform HCL 导出与 Provider SDK |
| **Phase B（剩余规划）** | 已拆分至 [Phase B–D 清单](future-phases-backlog.md#phase-b--协同打通身份安全与高并发内核12-个月) | 打通个人桌面与团队平台、夯实身份安全与高并发稳定性 | SAML 2.0/IM 扫码 SSO、桌面端零密码连 Web 平台（UDS 长连接多路复用已提前交付，B-4~B-6 已交付） |
| **Phase C（AI 与驱动护城河）** | 已拆分至 [Phase B–D 清单](future-phases-backlog.md#phase-c--aisql-编译器与多模态驱动护城河23-个月) | 拉开产品技术护城河 | SQL Platform v7–v8 增量 CST & 跨方言评估、私有化 AI 助手（AIOps 归因）、国产/云数仓/图/时序/MQ 驱动深化（C-4 与 C-5 核心套件已提前交付） |
| **Phase D（后续扩展）** | 已拆分至 [Phase B–D 清单](future-phases-backlog.md#phase-d--堡垒机全面深化与云原生高可用底座中长期) | 面向超大规模集群的可观测深化 | OpenTelemetry Tracing 集成与更细粒度 JIT 权限自动化编排 |

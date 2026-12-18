# Quesail Phase B–D 后续演进清单（Backlog）

> 本文由 [全项目演进路线图](project-roadmap.md) 拆分独立维护，记录 **Phase A（近期闭环）** 之外的中长期规划（Phase B ～ Phase D），便于按里程碑逐步拆解立项与排期。

---

## Phase B · 协同打通、身份安全与高并发内核（1～2 个月）

| 编号 | 模块 | 范围与核心交付物 | 技术要点与验收标准 |
| --- | --- | --- | --- |
| B-1 | **企业统一认证（SSO）与多因素认证（MFA）** | 对接 OIDC / SAML 2.0 / LDAP / AD 与飞书/钉钉/企业微信扫码登录；关键操作（生产建连、审批通过、导出审批）启用 TOTP / WebAuthn 二次认证 | 组织架构与 RBAC 角色自动映射；支持关闭本地密码或混合登录；审计日志记录 `authSource` 与 MFA 核验结果 |
| B-2 | **桌面端「零密码」连接企业 Web 平台** | Quesail Qt 桌面端新增“登录团队工作台”，同步受权连接清单与生产水印，经 WireProxy/Edge Agent 免密建连 | 桌面端本地不落盘生产库真实密码/私钥；桌面端编写好的 SQL 可直接提交企业变更工单 |
| B-3 | **Go ↔ `quesail-worker` UDS 长连接与流量配额** | 将单次请求响应升级为 Unix Domain Socket 长连接多路复用 + 结果流式分块 + 单租户/单资产并发配额与熔断；前端多标签页 `BroadcastChannel` 共享单 SSE/WS 连接 | 压测高并发下不出现 Worker 端口耗尽；多标签页打开只维持一条事件长连接 |
| B-4 | **基于 `BeforeDDL` 的一键精确对象回滚** | **已交付**（`CreateRollbackTicketWithMode` + Web 工作台一键「精准对象回滚」）：视图、函数、存储过程、触发器、程序包变更执行成功后，基于工单保存的变更前原定义一键生成可审批的精确还原工单 | 还原工单同样进入前置策略预检与漂移校验，覆盖 DDL 逆向短板 |
| B-5 | **变更后自动验收（Post-Check）** | **已交付**（`RunPostCheck` + `POST /tickets/{id}/post-check`）：工单执行完毕自动执行只读校验（确认视图/例程可访问、行数偏差与外键/视图依赖完整度检查） | 自动将验收结果写入工单详情与执行报告，支持手动重新验收 |
| B-6 | **审批人休假代理、超时 SLA 与批量审批** | **已交付**（`approver_delegations` + `ticket_governance_policy` SLA 巡检 + `batch-approve`）：配置休假自动代审、超时催办/到期自动关闭、列表多选批量审批与快捷驳回标签 | 超期未执行的已批工单自动标为失效并通知发起人，杜绝陈旧 SQL 误执行 |

---

## Phase C · AI、SQL 编译器与多模态驱动护城河（2～3 个月）

| 编号 | 模块 | 范围与核心交付物 | 技术要点与验收标准 |
| --- | --- | --- | --- |
| C-1 | **增量 CST v7–v8 与国产方言深化** | 深化增量 CST 解析、跨 Tab 符号重命名安全、批量方言 Lint，以及达梦/人大金仓/OceanBase/GaussDB 过程体与系统函数语义校验 | 语义重命名不跨库误改；国产过程体支持诊断与跳转 |
| C-2 | **存量 SQL 批量兼容性评估与改写报告** | 针对异构迁移（Oracle/达梦 -> PG/MySQL/TiDB）批量导入慢 SQL/应用 SQL，按 AST 规则输出「可直接运行 / 自动改写 / 人工改造」报告 | 支持导出可执行的批量改写对照清单与工单草案 |
| C-3 | **私有化 AI 助手 & AIOps 故障自动归因** | 支持接入内网 Ollama / vLLM / DeepSeek / OpenAI-compatible 私有模型；结合受权 Schema 与 `EXPLAIN` 做 Text-to-SQL、索引优化，以及锁链/慢 SQL 自动归因 | **硬边界**：只向模型发送元数据与脱敏 SQL，绝不外泄业务行数据；AI 生成的变更必须走预检或工单 |
| C-4 | **NoSQL / Redis / ES 变更前后对比** | **已交付**（`AnalyzeNoSQLObjectDiffs`）：将关系型对象 Diff 扩展至 MongoDB 索引/文档操作、Redis Key 旧值/类型/TTL 探测、ES Mapping 与索引策略分析 | 提交变更前及工单详情中直观查看旧值 vs 新值与风险分析 |
| C-5 | **多模态工作台与可视化构建器** | **轻报表看板 (`bi_report` / `{{param}}`)、流式导出 + 隐写溯源水印（零宽 Unicode / SQL Tag / JSON）与 ER 数据字典（Markdown/HTML + PII 叠加 + 跨库索引对比）已交付**；可视化查询构建器、Web 例程调试与显式事务控制待后续 | 导出包携带可溯源隐写水印并支持解码反查；流式导出不阻塞工作台 |
| C-6 | **重点驱动真机验收与离线建模** | 深化国产库（达梦/人大金仓/南大通用/神通/GaussDB/OceanBase）、云数仓（Snowflake/BigQuery/Databricks/Trino/Databend）与 Kafka/RocketMQ/Neo4j/TDengine 能力；桌面端 `.qmodel` 离线 ER 建模与 `quesail-cli` | 驱动与 Worker 内存隔离，核心场景通过真机或容器矩阵回归 |

---

## Phase D · 堡垒机全面深化与云原生高可用底座（中长期）

| 编号 | 模块 | 范围与核心交付物 | 技术要点与验收标准 |
| --- | --- | --- | --- |
| D-1 | **Edge Agent 跨 VPC 穿透与多级跳板机网域** | 纯 Go 静态单二进制 `quesail-edge` 反向 mTLS 隧道接入无公网 IP 机房；平台级网域与多级链式跳板拓扑（支持故障切换） | 防火墙无需开入站端口；按网域路由 SQL、SSH 与巡检 |
| D-2 | **PAM 特权账号自动改密与 JIT 限时提权** | **PAM 自动改密轮换已交付（D-Phase 2），外部 HashiCorp Vault KV v2 KMS 对接与双向同步已交付（D-Phase 3）**；更细粒度 JIT 续期强化待后续 | 改密先验活再写入托管库并支持自动双写同步至 Vault，失败保留原密文且绝不落盘明文 |
| D-3 | **SSH 实时协同/强断与 RDP/VNC 图形堡垒** | SSH WS 实时旁观/协同（含 `sshguard` 策略保护与一键强断）**已交付（D-Phase 1）**；**集成 `guacd` 在浏览器访问 RDP/VNC 图形桌面堡垒机（含防泄密水印与强断）已交付（D-Phase 3）** | 全部桌面图形与终端操作纳入统一审计 |
| D-4 | **PII 自动发现、防篡改哈希审计与 SIEM 对接** | PII 定时自动发现巡检、SHA-256 防篡改哈希链验签、Syslog (RFC5424/CEF)/Webhook SIEM 与增强 Prometheus `/metrics` **已交付（D-Phase 1）**；OpenTelemetry trace 待后续 | 敏感列未授权直接被拦截或动态脱敏；审计链篡改可检出 |
| D-5 | **外部 IM 审批卡片与 GitOps 变更流水线** | **IM 审批卡片已交付（D-Phase 1），GitOps PR 变更流水线已交付（D-Phase 2）**（GitHub/GitLab 签名 Webhook、PR SQL 预检/Diff 评论与合并自动建单） | 卡片与 Git Webhook 均具备签名校验与幂等执行 |
| D-6 | **定期备份自动恢复演练与 K8s Helm HA** | OpenAPI 3.0.3 **已交付（D-Phase 1）**；Redis/S3/Helm HA **已交付（D-Phase 2）**；**沙箱定期备份自动恢复演练、RTO 验收证明、Terraform HCL 导出与 Provider SDK (`deploy/terraform/terraform-provider-quesail`) 已交付（D-Phase 3）** | 多副本无本地盘分裂；备份恢复演练产出可执行性与 RTO 证明 |
